# Welder's ReadGeo reads Alembic, USD, FBX and glTF files through Blender:
#
#   blender -b --factory-startup --python-exit-code 1 -P strata_geo_import.py -- <file> <out folder>
#
# For every frame of the file's animation (one frame when nothing moves) every mesh in the
# file is evaluated, put in world space and joined into one set of triangles, written as
#   mesh_<hash>.bin: uint32 n, then per corner xyz (n*9 floats), uv (n*6), normal (n*9)
# in Welder's axes (+Y up). A frame that looks like the one before shares its file.
# The cameras and lights come along, sampled at every frame. index.json lists it all:
#   {"fps", "first", "last", "frames": {"<frame>": "mesh_<hash>.bin", ...},
#    "triangles", "objects",
#    "cameras": [{"name", "near", "far", "frames": [{"frame", "t", "R", "focal", "haperture", "vaperture"}]}],
#    "lights": [{"name", "type", "cone", "penumbra", "radius", "angle", "size", "disk", "shadows",
#                "frames": [{"frame", "t", "R", "color", "energy"}]}]}
# ("R": world-from-object, row by row; Blender's light energy and colour, as Blender has them.)
import hashlib
import json
import math
import os
import shutil
import subprocess
import tempfile
import struct
import sys
import traceback

import bpy
import numpy as np

argv = sys.argv[sys.argv.index("--") + 1:]
src, outdir = argv[0], argv[1]
MAX_FRAMES = 20000


def call_op(op, **kw):
    have = set(op.get_rna_type().properties.keys())
    return op(**{k: v for k, v in kw.items() if k in have})


def yup(v):  # Blender Z up -> Welder Y up
    return [v[0], v[2], -v[1]]


def rotation(o):
    m = o.matrix_world.to_3x3().normalized()
    cols = [yup([m[0][k], m[1][k], m[2][k]]) for k in range(3)]
    return [cols[k][i] for i in range(3) for k in range(3)]


def load():
    bpy.ops.wm.read_factory_settings(use_empty=True)
    ext = os.path.splitext(src)[1].lower()
    if ext == ".abc":
        with open(src, "rb") as stream:
            legacy = stream.read(8) == b"\x89HDF\r\n\x1a\n"
        converter = argv[2] if len(argv) > 2 and os.path.isfile(argv[2]) else shutil.which("abcconvert")
        archive = src
        if legacy and converter:
            # Blender samples the archive again as frames change. Keep it with this import cache.
            archive = os.path.join(outdir, "legacy-ogawa.abc")
            with tempfile.TemporaryDirectory(dir=outdir) as tmp:
                converted = os.path.join(tmp, "converted.abc")
                subprocess.run([converter, "-toOgawa", src, converted], check=True)
                os.replace(converted, archive)
        result = call_op(bpy.ops.wm.alembic_import, filepath=archive, as_background_job=False, set_frame_range=True)
        if "FINISHED" not in result or (legacy and not converter and not bpy.context.scene.objects):
            raise RuntimeError("Could not import Alembic archive " + src +
                               (" (HDF5 requires an HDF5-enabled abcconvert or Blender)" if legacy else ""))
    elif ext in (".usd", ".usda", ".usdc", ".usdz"):
        call_op(bpy.ops.wm.usd_import, filepath=src, set_frame_range=True, import_cameras=True, import_lights=True,
                import_meshes=True, import_materials=False, import_curves=True)
    elif ext == ".fbx":  # FBX time t is frame t x fps (the importer's default shifts animation a frame later)
        # Blender 5.2's legacy add-on can fail on lights with cast_shadow.
        importer = bpy.ops.wm.fbx_import if "fbx_import" in dir(bpy.ops.wm) else bpy.ops.import_scene.fbx
        call_op(importer, filepath=src, anim_offset=0)
    elif ext in (".glb", ".gltf"):
        bpy.ops.import_scene.gltf(filepath=src)
    else:
        raise RuntimeError("ReadGeo reads .obj, .abc, .usd, .usda, .usdc, .usdz, .fbx, .glb and .gltf files, not " + src)
    sc = bpy.context.scene
    if ext in (".fbx", ".glb", ".gltf") and bpy.data.actions:  # these importers leave the frame range alone
        r = [a.frame_range for a in bpy.data.actions]
        sc.frame_start = int(math.floor(min(x[0] for x in r)))
        sc.frame_end = int(math.ceil(max(x[1] for x in r)))
    return sc


def mesh_at(sc, objs):
    dg = bpy.context.evaluated_depsgraph_get()
    Ps, UVs, Ns = [], [], []
    for o in objs:
        ev = o.evaluated_get(dg)
        if ev.hide_render:
            continue
        try:
            me = ev.to_mesh()
        except RuntimeError:
            continue
        if me is None:
            continue
        try:
            me.calc_loop_triangles()
            nt = len(me.loop_triangles)
            if nt == 0:
                continue
            loops = np.empty(nt * 3, np.int32)
            verts = np.empty(nt * 3, np.int32)
            me.loop_triangles.foreach_get("loops", loops)
            me.loop_triangles.foreach_get("vertices", verts)
            co = np.empty(len(me.vertices) * 3, np.float32)
            me.vertices.foreach_get("co", co)
            M = np.array(ev.matrix_world, dtype=np.float64)
            p = co.reshape(-1, 3)[verts].astype(np.float64) @ M[:3, :3].T + M[:3, 3]
            cn = np.empty(len(me.loops) * 3, np.float32)
            if hasattr(me, "corner_normals"):  # Blender 4.1
                me.corner_normals.foreach_get("vector", cn)
            else:
                me.calc_normals_split()
                me.loops.foreach_get("normal", cn)
            try:
                nm = np.linalg.inv(M[:3, :3]).T
            except np.linalg.LinAlgError:
                # A zero scale may hide an object for just this frame. Keep flat
                # geometry when two axes survive, using its world-space face normals.
                tri = p.reshape(-1, 3, 3)
                face = np.cross(tri[:, 1] - tri[:, 0], tri[:, 2] - tri[:, 0])
                if not np.any(face):
                    continue
                n = np.repeat(face, 3, axis=0)
            else:
                n = cn.reshape(-1, 3)[loops].astype(np.float64) @ nm.T
            n /= np.maximum(np.linalg.norm(n, axis=1, keepdims=True), 1e-12)
            if me.uv_layers.active is not None:
                uv = np.empty(len(me.loops) * 2, np.float32)
                me.uv_layers.active.data.foreach_get("uv", uv)
                uv = uv.reshape(-1, 2)[loops]
            else:  # no UVs: the texture's middle
                uv = np.full((nt * 3, 2), 0.5, np.float32)
            Ps.append(p)
            Ns.append(n)
            UVs.append(uv)
        finally:
            ev.to_mesh_clear()
    if not Ps:
        return 0, b""
    P, N, UV = np.concatenate(Ps), np.concatenate(Ns), np.concatenate(UVs)
    P = np.stack([P[:, 0], P[:, 2], -P[:, 1]], axis=1)
    N = np.stack([N[:, 0], N[:, 2], -N[:, 1]], axis=1)
    ntri = len(P) // 3
    blob = struct.pack("<I", ntri) + P.astype("<f4").tobytes() + UV.astype("<f4").tobytes() + N.astype("<f4").tobytes()
    return ntri, blob


def camera_sample(sc, o, f):
    d = o.data
    sw, sh = d.sensor_width, d.sensor_height
    if d.sensor_fit == "VERTICAL":
        sw = sh * sc.render.resolution_x / max(1, sc.render.resolution_y)
    elif d.sensor_fit == "AUTO" or sh <= 0:
        sh = sw * sc.render.resolution_y / max(1, sc.render.resolution_x)
    return {"frame": f, "t": yup(o.matrix_world.to_translation()), "R": rotation(o), "focal": d.lens,
            "haperture": sw, "vaperture": sh}


def light_sample(o, f):
    d = o.data
    return {"frame": f, "t": yup(o.matrix_world.to_translation()), "R": rotation(o), "color": list(d.color),
            "energy": d.energy}


def light_props(o):
    d = o.data
    kind = {"POINT": "point", "SPOT": "spot", "SUN": "directional", "AREA": "area"}.get(d.type, "point")
    shadows = getattr(d, "use_shadow", True)
    cyc = getattr(d, "cycles", None)
    if cyc is not None and hasattr(cyc, "cast_shadow"):
        shadows = shadows and cyc.cast_shadow
    p = {"name": o.name, "type": kind, "shadows": bool(shadows), "frames": []}
    if kind == "spot":
        p["cone"] = math.degrees(d.spot_size)
        p["penumbra"] = d.spot_blend
    if kind in ("point", "spot"):
        p["radius"] = d.shadow_soft_size
    if kind == "directional":
        p["angle"] = math.degrees(d.angle)
    if kind == "area":
        square = d.shape in ("SQUARE", "DISK")
        p["size"] = [d.size, d.size if square else d.size_y]
        p["disk"] = d.shape in ("DISK", "ELLIPSE")
    return p


def main():
    res = {}
    try:
        sc = load()
        f0, f1 = int(sc.frame_start), int(sc.frame_end)
        if f1 < f0:
            f1 = f0
        f1 = min(f1, f0 + MAX_FRAMES - 1)
        animated = bool(bpy.data.actions) or bool(getattr(bpy.data, "cache_files", []))
        frames = list(range(f0, f1 + 1)) if animated else [f0]
        geo = [o for o in sc.objects if o.type in ("MESH", "CURVE", "SURFACE", "META", "FONT")]
        cams = [o for o in sc.objects if o.type == "CAMERA"]
        lights = [o for o in sc.objects if o.type == "LIGHT"]
        cam_out = [{"name": o.name, "near": o.data.clip_start, "far": o.data.clip_end, "frames": []} for o in cams]
        light_out = [light_props(o) for o in lights]
        mesh_frames = {}
        last, ntri = None, 0
        for f in frames:
            sc.frame_set(f)
            n, blob = mesh_at(sc, geo)
            h = hashlib.sha1(blob).hexdigest()[:16] if n else ""
            if h != last:
                if n:
                    name = "mesh_%s.bin" % h
                    path = os.path.join(outdir, name)
                    if not os.path.exists(path):
                        with open(path + ".part", "wb") as fh:
                            fh.write(blob)
                        os.replace(path + ".part", path)
                    mesh_frames[str(f)] = name
                else:
                    mesh_frames[str(f)] = ""
                last = h
            ntri = max(ntri, n)
            for c, o in zip(cam_out, cams):
                c["frames"].append(camera_sample(sc, o, f))
            for l, o in zip(light_out, lights):
                l["frames"].append(light_sample(o, f))
        res = {"fps": sc.render.fps / sc.render.fps_base, "first": f0, "last": frames[-1], "frames": mesh_frames,
               "triangles": ntri, "objects": len(geo), "cameras": cam_out, "lights": light_out}
    except Exception as e:
        traceback.print_exc()
        res = {"error": str(e)}
    tmp = os.path.join(outdir, "index.json.part")
    with open(tmp, "w") as fh:
        json.dump(res, fh)
    os.replace(tmp, os.path.join(outdir, "index.json"))


main()
