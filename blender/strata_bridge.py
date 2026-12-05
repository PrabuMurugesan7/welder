# Welder -> Blender bridge. Welder's BlenderRender node runs
#
#   blender -b [scene.blend] --python-exit-code 1 -P strata_bridge.py -- job.json
#
# The job (written by Welder) holds the render settings, the Welder camera,
# geometry, lights, other cameras and axes per frame (already in Blender's Z-up
# world), the passes to enable and the frames to render. Each frame is written
# as a multilayer EXR to a temporary name and renamed when complete, so Welder
# never reads a half-written file. Works with Blender 4.2 and later (EEVEE Next
# and Cycles).
#
# WriteGeo runs the same script with a job whose "mode" is "export": the scene
# is built the same way over the job's frame range and saved as Alembic, USD,
# FBX or a .blend (the "out" file's extension). Exporting works from Blender 4.1.
import json
import math
import os
import struct
import sys
import traceback

import bpy
from mathutils import Matrix


def log(*a):
    print("STRATA:", *a, flush=True)


def load_job():
    argv = sys.argv
    args = argv[argv.index("--") + 1:] if "--" in argv else []
    if not args:
        raise SystemExit("usage: blender -b [file.blend] -P strata_bridge.py -- job.json")
    with open(args[0], "r", encoding="utf-8") as f:
        return json.load(f)


def set_engine(scene, job):
    eng = job.get("engine", "file")
    names = {"cycles": "CYCLES", "eevee": "BLENDER_EEVEE_NEXT", "workbench": "BLENDER_WORKBENCH"}
    if eng in names:
        want = names[eng]
        try:
            scene.render.engine = want
        except TypeError:
            if want == "BLENDER_EEVEE_NEXT":  # Blender 5 renamed it back
                scene.render.engine = "BLENDER_EEVEE"
            else:
                raise
    log("engine", scene.render.engine)
    samples = int(job.get("samples", 0))
    if scene.render.engine == "CYCLES":
        cy = scene.cycles
        if samples > 0:
            cy.samples = samples
        cy.use_denoising = bool(job.get("denoise", True))
        dev = job.get("device", "auto")
        cy.device = "CPU"
        if dev in ("auto", "gpu"):
            try:
                prefs = bpy.context.preferences.addons["cycles"].preferences
                for kind in ("OPTIX", "CUDA", "HIP", "METAL", "ONEAPI"):
                    try:
                        prefs.compute_device_type = kind
                    except TypeError:
                        continue
                    prefs.get_devices()
                    gpus = [d for d in prefs.devices if d.type == kind]
                    if gpus:
                        for d in prefs.devices:
                            d.use = d.type == kind
                        cy.device = "GPU"
                        log("device", kind, ", ".join(d.name for d in gpus))
                        break
            except Exception as e:  # no GPU support in this build
                log("no GPU:", e)
            if cy.device == "CPU":
                log("device CPU")
    elif samples > 0 and scene.render.engine.startswith("BLENDER_EEVEE"):
        scene.eevee.taa_render_samples = samples


def set_output(scene, job):
    r = scene.render
    r.resolution_x = int(job["width"])
    r.resolution_y = int(job["height"])
    r.resolution_percentage = 100
    pa = float(job.get("pixel_aspect", 1.0))
    r.pixel_aspect_x, r.pixel_aspect_y = (pa, 1.0) if pa >= 1 else (1.0, 1.0 / pa)
    r.film_transparent = bool(job.get("transparent", True))
    r.use_file_extension = False
    r.use_compositing = False  # the raw passes, not the .blend's compositor output
    r.use_sequencer = False
    s = r.image_settings
    # Blender 5 separates the output medium from the still-image codec.
    # Keep the legacy setting for Blender versions without media_type.
    if hasattr(s, "media_type"):
        s.media_type = "MULTI_LAYER_IMAGE"
        if hasattr(s, "use_exr_interleave"):
            s.use_exr_interleave = True
    s.file_format = "OPEN_EXR_MULTILAYER"
    s.color_depth = "32"
    s.exr_codec = "ZIP"
    if job.get("motion_blur") is not None:
        r.use_motion_blur = bool(job["motion_blur"])


def set_passes(scene, job):
    vl = bpy.context.view_layer
    want = set(job.get("passes", []))
    table = {
        "depth": ["use_pass_z"],
        "normal": ["use_pass_normal"],
        "vector": ["use_pass_vector"],
        "position": ["use_pass_position"],
        "mist": ["use_pass_mist"],
        "diffuse": ["use_pass_diffuse_direct", "use_pass_diffuse_indirect", "use_pass_diffuse_color"],
        "glossy": ["use_pass_glossy_direct", "use_pass_glossy_indirect", "use_pass_glossy_color"],
        "transmission": ["use_pass_transmission_direct", "use_pass_transmission_indirect", "use_pass_transmission_color"],
        "emission": ["use_pass_emit"],
        "environment": ["use_pass_environment"],
        "ao": ["use_pass_ambient_occlusion"],
        "shadow": ["use_pass_shadow_catcher"],
        "cryptomatte": ["use_pass_cryptomatte_object", "use_pass_cryptomatte_material"],
    }
    for name, props in table.items():
        on = name in want
        for p in props:
            for owner in (vl, getattr(vl, "cycles", None), getattr(vl, "eevee", None)):
                if owner is not None and hasattr(owner, p):
                    try:
                        setattr(owner, p, on)
                    except Exception:
                        pass
    if "vector" in want:
        # Cycles only writes vectors without motion blur
        scene.render.use_motion_blur = False


def key_matrix(obj, frames, bframe_of):
    obj.rotation_mode = "QUATERNION"
    prev = None
    for f, m in sorted(((int(k), v) for k, v in frames.items())):
        obj.matrix_world = Matrix(m)
        q = obj.rotation_quaternion.copy()
        if prev is not None:
            q.make_compatible(prev)
            obj.rotation_quaternion = q
        prev = q
        bf = bframe_of(f)
        obj.keyframe_insert("location", frame=bf)
        obj.keyframe_insert("rotation_quaternion", frame=bf)
        obj.keyframe_insert("scale", frame=bf)


def make_camera(scene, name, frames, bframe_of):
    data = bpy.data.cameras.new(name)
    obj = bpy.data.objects.new(name, data)
    scene.collection.objects.link(obj)
    data.sensor_fit = "HORIZONTAL"
    key_matrix(obj, {k: v["matrix"] for k, v in frames.items()}, bframe_of)
    for k, v in sorted(frames.items(), key=lambda kv: int(kv[0])):
        bf = bframe_of(int(k))
        data.lens = v["focal"]
        data.sensor_width = v["haperture"]
        data.sensor_height = v["vaperture"]
        data.clip_start = max(1e-4, v.get("near", 0.1))
        data.clip_end = max(data.clip_start * 10, v.get("far", 100000.0))
        data.keyframe_insert("lens", frame=bf)
        data.keyframe_insert("sensor_width", frame=bf)
        data.keyframe_insert("sensor_height", frame=bf)
    return obj


def build_camera(scene, job, bframe_of):
    cam = job.get("camera")
    if not cam:
        if scene.camera is None:
            raise SystemExit("the .blend has no active camera and no camera is connected to the BlenderRender node")
        return
    scene.camera = make_camera(scene, cam.get("name", "StrataCamera"), cam["frames"], bframe_of)
    log("camera: %d keys" % len(cam["frames"]))


def build_cameras(scene, job, bframe_of):
    # the cameras in the Welder scene (the scn input): the first is the active one when nothing else is
    for c in job.get("cameras", []):
        obj = make_camera(scene, c["name"], c["frames"], bframe_of)
        if scene.camera is None:
            scene.camera = obj
    if job.get("cameras"):
        log("cameras: %d" % len(job["cameras"]))


LIGHT_TYPES = {"point": "POINT", "spot": "SPOT", "directional": "SUN", "area": "AREA"}


def build_lights(scene, job, bframe_of):
    # Welder lights: colour and energy (Blender's watts, or a sun's strength) keyed per frame
    for l in job.get("lights", []):
        kind = l.get("type", "point")
        data = bpy.data.lights.new(l["name"], LIGHT_TYPES.get(kind, "POINT"))
        obj = bpy.data.objects.new(l["name"], data)
        scene.collection.objects.link(obj)
        if kind == "spot":
            data.spot_size = math.radians(float(l.get("cone", 30)))
            data.spot_blend = float(l.get("penumbra", 0.15))
        if kind in ("point", "spot"):
            data.shadow_soft_size = float(l.get("radius", 0.05))
        if kind == "directional":
            data.angle = math.radians(float(l.get("angle", 0.5)))
        if kind == "area":
            data.shape = "ELLIPSE" if l.get("disk") else "RECTANGLE"
            size = l.get("size", [1, 1])
            data.size = float(size[0])
            data.size_y = float(size[1])
        shadows = bool(l.get("shadows", True))
        for owner, attr in ((data, "use_shadow"), (getattr(data, "cycles", None), "cast_shadow")):
            if owner is not None and hasattr(owner, attr):
                setattr(owner, attr, shadows)
        frames = l["frames"]
        key_matrix(obj, {k: v["matrix"] for k, v in frames.items()}, bframe_of)
        for k, v in sorted(frames.items(), key=lambda kv: int(kv[0])):
            bf = bframe_of(int(k))
            data.color = v["color"]
            data.energy = float(v["energy"])
            data.keyframe_insert("color", frame=bf)
            data.keyframe_insert("energy", frame=bf)
    if job.get("lights"):
        log("lights: %d" % len(job["lights"]))


def build_empties(scene, job, bframe_of):
    for a in job.get("empties", []):
        obj = bpy.data.objects.new(a["name"], None)
        obj.empty_display_type = "ARROWS"
        scene.collection.objects.link(obj)
        key_matrix(obj, a["frames"], bframe_of)
    if job.get("empties"):
        log("axes: %d" % len(job["empties"]))


def read_mesh(path):
    # triangles: count, then xyz per corner, uv per corner, and (when written) a normal per corner
    with open(path, "rb") as f:
        n = struct.unpack("<I", f.read(4))[0]
        P = struct.unpack("<%df" % (n * 9), f.read(n * 36))
        UV = struct.unpack("<%df" % (n * 6), f.read(n * 24))
        rest = f.read(n * 36)
        N = struct.unpack("<%df" % (n * 9), rest) if n and len(rest) == n * 36 else None
    return n, P, UV, N


def material_for(o, idx):
    mode = o.get("mode", "visible")
    mat = bpy.data.materials.new("Strata_%d" % idx)
    mat.use_nodes = True
    nt = mat.node_tree
    nt.nodes.clear()
    out = nt.nodes.new("ShaderNodeOutputMaterial")
    if o.get("shader") == "emission":
        sh = nt.nodes.new("ShaderNodeEmission")
        col_in = sh.inputs["Color"]
    else:
        sh = nt.nodes.new("ShaderNodeBsdfPrincipled")
        col_in = sh.inputs["Base Color"]
    nt.links.new(sh.outputs[0], out.inputs["Surface"])
    tex = o.get("texture")
    if tex:
        img = bpy.data.images.load(tex["path"], check_existing=True)
        for cs in ("Linear Rec.709", "Linear"):  # Welder writes textures as linear Rec.709 EXRs
            try:
                img.colorspace_settings.name = cs
                break
            except TypeError:
                pass
        img.alpha_mode = "PREMUL"  # Welder's images are premultiplied
        tn = nt.nodes.new("ShaderNodeTexImage")
        tn.image = img
        proj = o.get("projection")
        if proj:
            # a camera projection (Project3D): texture coordinates from the projector
            # camera, per shading point, so it stays perspective-correct
            m = Matrix(proj["matrix"])
            C = m.translation
            g = nt.nodes.new("ShaderNodeNewGeometry")
            rel = nt.nodes.new("ShaderNodeVectorMath")
            rel.operation = "SUBTRACT"
            rel.inputs[1].default_value = C
            nt.links.new(g.outputs["Position"], rel.inputs[0])
            axis = []
            for j in range(3):
                d = nt.nodes.new("ShaderNodeVectorMath")
                d.operation = "DOT_PRODUCT"
                d.inputs[1].default_value = (m[0][j], m[1][j], m[2][j])
                nt.links.new(rel.outputs["Vector"], d.inputs[0])
                axis.append(d.outputs["Value"])

            def math(op, a, b):
                n = nt.nodes.new("ShaderNodeMath")
                n.operation = op
                for k, v in enumerate((a, b)):
                    if isinstance(v, (int, float)):
                        n.inputs[k].default_value = v
                    else:
                        nt.links.new(v, n.inputs[k])
                return n.outputs["Value"]

            u = math("ADD", math("MULTIPLY", math("DIVIDE", axis[0], axis[2]), -proj["fx"]), 0.5)
            v = math("ADD", math("MULTIPLY", math("DIVIDE", axis[1], axis[2]), -proj["fy"]), 0.5)
            comb = nt.nodes.new("ShaderNodeCombineXYZ")
            nt.links.new(u, comb.inputs[0])
            nt.links.new(v, comb.inputs[1])
            nt.links.new(comb.outputs["Vector"], tn.inputs["Vector"])
            tn.extension = "CLIP"
        if tex.get("sequence"):
            img.source = "SEQUENCE"
            tn.image_user.frame_duration = int(tex["count"])
            tn.image_user.frame_start = int(tex["start"])
            tn.image_user.frame_offset = int(tex["offset"])
            tn.image_user.use_auto_refresh = True
        nt.links.new(tn.outputs["Color"], col_in)
        if "Alpha" in sh.inputs:
            nt.links.new(tn.outputs["Alpha"], sh.inputs["Alpha"])
    return mat


def build_objects(scene, job, bframe_of):
    for i, o in enumerate(job.get("objects", [])):
        n, P, UV, N = read_mesh(o["mesh"])
        me = bpy.data.meshes.new(o.get("name", "strata"))
        me.vertices.add(n * 3)
        me.vertices.foreach_set("co", P)
        me.loops.add(n * 3)
        me.loops.foreach_set("vertex_index", list(range(n * 3)))
        me.polygons.add(n)
        me.polygons.foreach_set("loop_start", list(range(0, n * 3, 3)))
        try:  # Blender < 4.0 needs the sizes too; later versions derive them
            me.polygons.foreach_set("loop_total", [3] * n)
        except Exception:
            pass
        me.update(calc_edges=True)
        uv = me.uv_layers.new(name="UVMap")
        uv.data.foreach_set("uv", UV)
        me.validate()
        if N is not None and len(me.loops) == n * 3:  # Welder's normals: smooth where the mesh is
            try:
                me.polygons.foreach_set("use_smooth", [True] * n)
                if hasattr(me, "use_auto_smooth"):  # Blender < 4.1
                    me.use_auto_smooth = True
                me.normals_split_custom_set([N[i * 3:i * 3 + 3] for i in range(n * 3)])
            except Exception as e:
                log("normals not set:", e)
        obj = bpy.data.objects.new(o.get("name", "strata"), me)
        scene.collection.objects.link(obj)
        obj.data.materials.append(material_for(o, i))
        mode = o.get("mode", "visible")
        if mode == "shadow catcher":
            obj.is_shadow_catcher = True
        elif mode == "holdout":
            obj.is_holdout = True
        key_matrix(obj, o["frames"], bframe_of)
        vis = o.get("visible")
        if vis:  # a mesh that changes shape: one object per shape, shown on its frames
            for f, on in sorted((int(k), bool(v)) for k, v in vis.items()):
                bf = bframe_of(f)
                obj.hide_render = not on
                obj.hide_viewport = not on
                obj.keyframe_insert("hide_render", frame=bf)
                obj.keyframe_insert("hide_viewport", frame=bf)
    if job.get("objects"):
        log("objects: %d" % len(job["objects"]))


def call_op(op, **kw):
    # only the options this Blender's operator has (they change between versions)
    have = set(op.get_rna_type().properties.keys())
    return op(**{k: v for k, v in kw.items() if k in have})


def export(job):
    bpy.ops.wm.read_factory_settings(use_empty=True)
    scene = bpy.context.scene
    offset = int(job.get("frame_offset", 0))

    def bframe_of(f):
        return f + offset

    r = scene.render
    r.resolution_x = int(job.get("width", 1920))
    r.resolution_y = int(job.get("height", 1080))
    fps = float(job.get("fps", 24.0))
    r.fps = max(1, int(round(fps)))
    r.fps_base = r.fps / fps if fps > 0 else 1.0
    first, last = int(job["first"]), int(job["last"])
    scene.frame_start = bframe_of(first)
    scene.frame_end = bframe_of(last)
    build_cameras(scene, job, bframe_of)
    build_objects(scene, job, bframe_of)
    build_lights(scene, job, bframe_of)
    build_empties(scene, job, bframe_of)
    scene.frame_set(scene.frame_start)
    out = job["out"]
    ext = os.path.splitext(out)[1].lower()
    tmp = out[: len(out) - len(ext)] + ".part" + ext
    s, e = scene.frame_start, scene.frame_end
    log("exporting frames %d-%d to %s" % (s, e, out))
    if ext == ".abc":
        call_op(bpy.ops.wm.alembic_export, filepath=tmp, start=s, end=e, selected=False, visible_objects_only=False,
                uvs=True, normals=True, face_sets=False, apply_subdiv=False, export_hair=False, export_particles=False,
                flatten=False, as_background_job=False, init_scene_frame_range=False, evaluation_mode="RENDER")
    elif ext in (".usd", ".usda", ".usdc", ".usdz"):
        call_op(bpy.ops.wm.usd_export, filepath=tmp, selected_objects_only=False, visible_objects_only=False,
                export_animation=True, export_uvmaps=True, export_normals=True, export_materials=True,
                generate_preview_surface=True, export_textures=True, overwrite_textures=True, relative_paths=True,
                export_lights=True, export_cameras=True, export_meshes=True, evaluation_mode="RENDER")
    elif ext == ".fbx":
        call_op(bpy.ops.export_scene.fbx, filepath=tmp, use_selection=False, object_types={"MESH", "CAMERA", "LIGHT", "EMPTY"},
                bake_anim=True, bake_anim_use_all_actions=False, bake_anim_use_nla_strips=False,
                bake_anim_force_startend_keying=True, add_leaf_bones=False, path_mode="RELATIVE")
    elif ext == ".blend":
        bpy.ops.wm.save_as_mainfile(filepath=tmp, copy=True)
    else:
        raise SystemExit("WriteGeo writes .abc, .usd, .usda, .usdc, .usdz, .fbx and .blend files, not " + (ext or out))
    if not os.path.exists(tmp):
        raise SystemExit("Blender wrote nothing to " + tmp)
    os.replace(tmp, out)
    log("wrote", out)


def main():
    job = load_job()
    if job.get("mode") == "export":
        export(job)
        return
    if job.get("blend"):
        log("scene", job["blend"])
    else:
        bpy.ops.wm.read_factory_settings(use_empty=True)
        scene = bpy.context.scene
        world = bpy.data.worlds.new("World")
        scene.world = world
        world.color = (0.05, 0.05, 0.05)
        if world.node_tree is None:
            world.use_nodes = True
    scene = bpy.context.scene
    offset = int(job.get("frame_offset", 0))

    def bframe_of(f):
        return f + offset

    set_engine(scene, job)
    set_output(scene, job)
    set_passes(scene, job)
    build_cameras(scene, job, bframe_of)
    build_camera(scene, job, bframe_of)
    build_objects(scene, job, bframe_of)
    build_lights(scene, job, bframe_of)
    if job.get("python"):
        log("running the node's python")
        exec(compile(job["python"], "BlenderRender python", "exec"), {"bpy": bpy, "scene": scene, "job": job})
    for item in job["frames"]:
        out = item["out"]
        tmp = out + ".part.exr"
        scene.frame_set(bframe_of(int(item["frame"])))
        scene.render.filepath = tmp
        log("rendering frame %d (Blender frame %d)" % (item["frame"], scene.frame_current))
        bpy.ops.render.render(write_still=True)
        if not os.path.exists(tmp):
            raise SystemExit("Blender wrote no image for frame %d" % item["frame"])
        os.replace(tmp, out)
        log("done frame %d" % item["frame"])


try:
    main()
except SystemExit:
    raise
except Exception:
    traceback.print_exc()
    sys.stdout.flush()
    sys.exit(1)
