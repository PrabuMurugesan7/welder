"""End-to-end checks of lights and 3D exchange (R11) through a real Blender. Skipped without one.

    WELDER_BIN=build/welder python3 -m unittest discover -s tests -p test_geo_exchange.py
    (STRATA_BLENDER=/path/to/blender when it isn't in the usual places)

- WriteGeo exports an animated, textured scene with lights, a camera and an axis to .abc, .usda,
  .fbx and .blend; Blender opens each and finds what was sent, moving as it moved.
- ReadGeo reads the .abc, the .usda and the .fbx back: rendered through the same camera with ScanlineRender,
  it matches the original scene.
- BlenderRender lights a white card the way Welder's light units say: a point light of intensity
  4 at 2 units, and a directional light of intensity 0.5, both light it to their value.
"""
import glob
import json
import os
import shutil
import struct
import subprocess
import sys
import tempfile
import unittest

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)
sys.path.insert(0, os.path.join(ROOT, "tools"))
import nk_compare  # noqa: E402  (find_welder)

WELDER = os.environ.get("WELDER_BIN") or nk_compare.find_welder(None)


def find_blender():
    if os.environ.get("STRATA_BLENDER"):
        return os.environ["STRATA_BLENDER"]
    found = sorted(glob.glob(r"C:\Program Files\Blender Foundation\Blender*\blender.exe"))
    found += [p for p in ("/Applications/Blender.app/Contents/MacOS/Blender", "/usr/bin/blender", "/snap/bin/blender")
              if os.path.isfile(p)]
    return found[-1] if found else shutil.which("blender")


BLENDER = find_blender()

# What Blender finds in an exported file (Welder's Y-up axes), as JSON.
INSPECT = r'''
import bpy, sys, json, os
src, dst = sys.argv[sys.argv.index("--") + 1:]
ext = os.path.splitext(src)[1].lower()
if ext == ".blend":
    bpy.ops.wm.open_mainfile(filepath=src)
else:
    bpy.ops.wm.read_factory_settings(use_empty=True)
    if ext == ".abc":
        bpy.ops.wm.alembic_import(filepath=src, as_background_job=False, set_frame_range=True)
    elif ext.startswith(".usd"):
        bpy.ops.wm.usd_import(filepath=src, set_frame_range=True)
    elif ext == ".fbx":
        importer = bpy.ops.wm.fbx_import if "fbx_import" in dir(bpy.ops.wm) else bpy.ops.import_scene.fbx
        importer(filepath=src, anim_offset=0)  # FBX time t is frame t x fps (the importer's default shifts it by 1)
sc = bpy.context.scene
def where(name, f):
    o = next((o for o in sc.objects if o.name.startswith(name)), None)
    if o is None:
        return None
    sc.frame_set(f)
    t = o.matrix_world.to_translation()
    return [t[0], t[2], -t[1]]
out = {"types": {}, "frame_start": sc.frame_start, "frame_end": sc.frame_end,
       "card": [where("Card1", 1), where("Card1", 5)], "names": sorted(o.name for o in sc.objects),
       "energy": {o.name: o.data.energy for o in sc.objects if o.type == "LIGHT"},
       "textured": any(n.type == "TEX_IMAGE" and n.image for m in bpy.data.materials if m.node_tree for n in m.node_tree.nodes)}
for o in sc.objects:
    out["types"][o.type] = out["types"].get(o.type, 0) + 1
json.dump(out, open(dst, "w"))
'''


def scene_comp(out):
    """An animated, textured scene with two lights, a camera and an axis; a WriteGeo per format."""
    nodes = [
        {"name": "Tex", "type": "Ramp"},
        {"name": "Card1", "type": "Card", "inputs": ["Tex"],
         "params": {"translate": [{"keys": [[1, -1], [5, 1]], "interp": "linear"}, 0, 0]}},
        {"name": "Ball", "type": "Sphere", "inputs": ["Tex"], "params": {"translate": [0, 0, -2], "radius": 0.6}},
        {"name": "Key", "type": "Light", "params": {"light_type": "point", "intensity": 3, "translate": [0, 2, 2]}},
        {"name": "SunL", "type": "Light", "params": {"light_type": "directional", "rotate": [-45, 30, 0]}},
        {"name": "Cam", "type": "Camera", "params": {"translate": [0, 0.5, 6], "focal": 40}},
        {"name": "Ax", "type": "Axis", "params": {"translate": [2, 0, 0]}},
        {"name": "Sc", "type": "Scene", "inputs": ["Card1", "Ball", "Key", "SunL", "Cam", "Ax"]},
        {"name": "Bg", "type": "Constant", "params": {"color": [0, 0, 0, 0]}},
        {"name": "Render", "type": "ScanlineRender", "inputs": ["Bg", "Sc", "Cam"], "params": {"antialiasing": "high"}},
        {"name": "W_ref", "type": "Write", "inputs": ["Render"],
         "params": {"file": out + "/ref.####.exr", "file_type": "exr"}},
    ]
    for ext in ("abc", "usda", "fbx", "blend"):
        nodes.append({"name": "W_" + ext, "type": "WriteGeo", "inputs": ["Sc"], "params": {"file": out + "/scene." + ext}})
    for ext in ("abc", "usda", "fbx"):  # read back and rendered the same way
        nodes += [
            {"name": "Read_" + ext, "type": "ReadGeo", "inputs": ["Tex"], "params": {"file": out + "/scene." + ext}},
            {"name": "Render_" + ext, "type": "ScanlineRender", "inputs": ["Bg", "Read_" + ext, "Cam"], "params": {"antialiasing": "high"}},
            {"name": "W_back_" + ext, "type": "Write", "inputs": ["Render_" + ext],
             "params": {"file": out + "/back_" + ext + ".####.exr", "file_type": "exr"}},
        ]
    return {"format": {"width": 320, "height": 180}, "frame_range": [1, 5], "fps": 24, "nodes": nodes}


def light_comp(out, light):
    """A white card facing +Z at the origin, lit by `light`, through a camera straight on; the middle of the
    render and of a white Constant, cropped the same, written for `welder compare`."""
    crop = {"box": [150, 80, 170, 100]}
    py = ("for m in bpy.data.materials:\n"
          "    b = m.node_tree.nodes.get('Principled BSDF') if m.node_tree else None\n"
          "    if b:\n"
          "        b.inputs['Specular IOR Level' if 'Specular IOR Level' in b.inputs else 'Specular'].default_value = 0\n")
    return {"format": {"width": 320, "height": 180}, "frame_range": [1, 1], "fps": 24, "nodes": [
        {"name": "White", "type": "Constant", "params": {"color": [1, 1, 1, 1]}},
        {"name": "Card1", "type": "Card", "inputs": ["White"], "params": {"uniform_scale": 4}},
        {"name": "L", "type": "Light", "params": light},
        {"name": "Sc", "type": "Scene", "inputs": ["Card1", "L"]},
        {"name": "Cam", "type": "Camera", "params": {"translate": [0, 0, 6]}},
        {"name": "BR", "type": "BlenderRender", "inputs": ["Cam", "Sc"],
         "params": {"samples": 128, "device": "cpu", "transparent": False, "python": py}},
        {"name": "C1", "type": "Crop", "inputs": ["BR"], "params": crop},
        {"name": "C2", "type": "Crop", "inputs": ["White"], "params": crop},
        {"name": "W_lit", "type": "Write", "inputs": ["C1"], "params": {"file": out + "/lit.exr", "file_type": "exr"}},
        {"name": "W_white", "type": "Write", "inputs": ["C2"], "params": {"file": out + "/white.exr", "file_type": "exr"}},
    ]}


def run(args, **kw):
    return subprocess.run(args, capture_output=True, text=True, **kw)


@unittest.skipUnless(BLENDER and os.path.isfile(BLENDER), "no Blender (set STRATA_BLENDER)")
class ReadGeoScale(unittest.TestCase):
    def test_zero_scale_preserves_other_objects(self):
        mesh = """        int[] faceVertexCounts = [3]
        int[] faceVertexIndices = [0,1,2]
        point3f[] points = [(0,0,0),(1,0,0),(0,1,0)]"""
        with tempfile.TemporaryDirectory() as out:
            src = os.path.join(out, "scale.usda")
            with open(src, "w") as f:
                f.write("""#usda 1.0
(
    defaultPrim = "World"
    upAxis = "Z"
    metersPerUnit = 1
    startTimeCode = 1
    endTimeCode = 3
    timeCodesPerSecond = 24
)
def Xform "World"
{
    def Mesh "Flat"
    {
%s
        float3 xformOp:scale = (1,1,0)
        uniform token[] xformOpOrder = ["xformOp:scale"]
    }
    def Mesh "Hidden"
    {
%s
        float3 xformOp:scale.timeSamples = {
            1: (1,1,1),
            2: (0,0,0),
            3: (1,1,1),
        }
        uniform token[] xformOpOrder = ["xformOp:scale"]
    }
}
""" % (mesh, mesh))
            script = os.path.join(ROOT, "blender", "strata_geo_import.py")
            r = run([BLENDER, "-b", "--factory-startup", "-noaudio", "--python-exit-code", "1",
                     "-P", script, "--", src, out], timeout=120)
            self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
            with open(os.path.join(out, "index.json")) as f:
                index = json.load(f)
            self.assertNotIn("error", index)
            for frame, count in [("1", 2), ("2", 1), ("3", 2)]:
                with open(os.path.join(out, index["frames"][frame]), "rb") as f:
                    self.assertEqual(struct.unpack("<I", f.read(4))[0], count)


@unittest.skipUnless(BLENDER and os.path.isfile(BLENDER), "no Blender (set STRATA_BLENDER)")
@unittest.skipUnless(os.path.isfile(WELDER), "the welder program isn't built (set WELDER_BIN)")
class GeoExchange(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.tmp = tempfile.mkdtemp(prefix="geo_exchange_")
        cls.env = dict(os.environ, STRATA_BLENDER=BLENDER, STRATA_CACHE_DIR=os.path.join(cls.tmp, "cache"))
        out = os.path.join(cls.tmp, "out").replace("\\", "/")
        os.makedirs(out)
        cls.out = out
        cls.weld = os.path.join(cls.tmp, "scene.weld")
        with open(cls.weld, "w") as f:
            json.dump(scene_comp(out), f)
        # the exports and the reference render first, then the files read back
        r = run([WELDER, "render", cls.weld, "-f", "1-5", "-w", "W_ref,W_abc,W_usda,W_fbx,W_blend"], env=cls.env, timeout=1200)
        cls.export_log = r.stdout + r.stderr
        cls.export_code = r.returncode

    def inspect(self, path):
        script = os.path.join(self.tmp, "inspect.py")
        with open(script, "w") as f:
            f.write(INSPECT)
        dst = path + ".json"
        r = run([BLENDER, "-b", "--factory-startup", "-noaudio", "--python-exit-code", "1", "-P", script, "--", path, dst], timeout=600)
        self.assertEqual(r.returncode, 0, r.stdout[-2000:] + r.stderr[-2000:])
        with open(dst) as f:
            return json.load(f)

    def test_export(self):
        self.assertEqual(self.export_code, 0, self.export_log)
        for ext in ("abc", "usda", "fbx", "blend"):
            with self.subTest(ext=ext):
                path = os.path.join(self.out, "scene." + ext)
                self.assertTrue(os.path.isfile(path), self.export_log)
                got = self.inspect(path)
                self.assertGreaterEqual(got["types"].get("MESH", 0), 2, got)
                self.assertGreaterEqual(got["types"].get("CAMERA", 0), 1, got)
                if ext != "abc":  # Alembic holds no lights
                    self.assertEqual(got["types"].get("LIGHT", 0), 2, got)
                start, end = got["card"]
                self.assertIsNotNone(start, got["names"])
                self.assertAlmostEqual(start[0], -1, delta=0.01)  # the card slides from x -1 to 1
                self.assertAlmostEqual(end[0], 1, delta=0.01)
                if ext == "blend":
                    self.assertTrue(got["textured"])
                    self.assertGreaterEqual(got["types"].get("EMPTY", 0), 1, got)
                    energy = next(v for k, v in got["energy"].items() if k.startswith("Key"))
                    self.assertAlmostEqual(energy, 3 * 4 * 3.141592653589793 ** 2, delta=0.01)

    def test_legacy_hdf5(self):
        converter = os.path.join(os.path.dirname(WELDER), "alembic-tools", "abcconvert.exe")
        if not os.path.isfile(converter):
            self.skipTest("HDF5-enabled abcconvert was not staged")
        source = os.path.join(self.out, "scene.abc")
        legacy = os.path.join(self.out, "legacy.abc")
        subprocess.run([converter, "-toHDF", source, legacy], check=True)
        with open(legacy, "rb") as archive:
            self.assertEqual(archive.read(4), b"\x89HDF")
        scene = scene_comp(self.out)
        read = next(node for node in scene["nodes"] if node["name"] == "Read_abc")
        read["params"]["file"] = legacy
        script = os.path.join(self.tmp, "legacy.weld")
        with open(script, "w") as stream:
            json.dump(scene, stream)
        cache = os.path.join(self.tmp, "legacy-cache")
        result = run([WELDER, "node", script, "Render_abc", "-o", legacy + ".exr"],
                     env=dict(self.env, STRATA_CACHE_DIR=cache), timeout=180)
        self.assertEqual(result.returncode, 0, result.stderr)
        indices = glob.glob(os.path.join(cache, "geo-import", "*", "index.json"))
        self.assertEqual(len(indices), 1)
        with open(indices[0]) as stream:
            index = json.load(stream)
        self.assertGreater(index["triangles"], 0)
        self.assertTrue(index["cameras"])

    def test_read_back(self):
        self.assertEqual(self.export_code, 0, self.export_log)
        r = run([WELDER, "render", self.weld, "-f", "1-5", "-w", "W_back_abc,W_back_usda,W_back_fbx"], env=self.env, timeout=1200)
        self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
        for ext in ("abc", "usda", "fbx"):
            with self.subTest(ext=ext):
                c = run([WELDER, "compare", self.out + "/back_" + ext + ".####.exr", self.out + "/ref.####.exr", "-f", "1-5",
                         "--tolerance", "0.02", "--fail-percent", "0.5", "--channels", "R,G,B,A"])
                self.assertEqual(c.returncode, 0, c.stdout + c.stderr)

    def lit(self, light, name):
        out = os.path.join(self.tmp, name).replace("\\", "/")
        os.makedirs(out)
        weld = os.path.join(self.tmp, name + ".weld")
        with open(weld, "w") as f:
            json.dump(light_comp(out, light), f)
        r = run([WELDER, "render", weld, "-f", "1"], env=self.env, timeout=1200)
        self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
        # within 1% on average and 8% anywhere (the render is denoised Cycles noise)
        report = out + "/compare.json"
        c = run([WELDER, "compare", out + "/lit.exr", out + "/white.exr", "--channels", "R,G,B", "--json", report])
        self.assertIn(c.returncode, (0, 1), c.stdout + c.stderr)
        with open(report) as f:
            frame = json.load(f)["frames"][0]
        self.assertLess(frame["max_error"], 0.08, c.stdout)
        for ch in ("R", "G", "B"):
            self.assertLess(frame["channels"][ch]["mean"], 0.01, c.stdout)

    def test_point_light_units(self):
        self.lit({"light_type": "point", "intensity": 4, "radius": 0, "translate": [0, 0, 2]}, "point")

    def test_directional_light_units(self):
        self.lit({"light_type": "directional", "intensity": 1, "angle": 0}, "sun")


if __name__ == "__main__":
    unittest.main()
