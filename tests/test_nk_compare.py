"""Tests for `welder compare` and tools/nk_compare.py (F3: .nk imports checked against reference renders).

    WELDER_BIN=build/welder python3 -m unittest tests/test_nk_compare.py

The references here are Welder's own renders (the real ones come from Nuke): a shot whose
reference was rendered from the same script must match, one rendered from a changed script
must not, and the report must say which.
"""
import json
import os
import subprocess
import sys
import tempfile
import unittest

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)
sys.path.insert(0, os.path.join(ROOT, "tools"))
import nk2strata  # noqa: E402
import nk_compare  # noqa: E402

WELDER = os.environ.get("WELDER_BIN") or nk_compare.find_welder(None)

NK = """Root {
 inputs 0
 first_frame 1
 last_frame 3
 format "64 32 0 0 64 32 1 tiny"
}
Ramp {
 inputs 0
 p0 {0 0}
 p1 {64 0}
 name Ramp1
}
Grade {
 multiply %s
 name Grade1
}
Write {
 file out/comp.####.exr
 file_type exr
 datatype "32 bit float"
 name Write1
}
"""


def render_reference(nk_text, ref_dir, tmp):
    """The reference frames: the script rendered by Welder (stands in for Nuke's render)."""
    nk = os.path.join(tmp, "ref_source.nk")
    with open(nk, "w") as f:
        f.write(nk_text)
    comp, _ = nk2strata.convert(nk)
    for n in comp["nodes"]:
        if n["type"] == "Write":
            n["params"]["file"] = os.path.join(ref_dir, "comp.####.exr").replace("\\", "/")
    weld = os.path.join(tmp, "ref_source.weld")
    with open(weld, "w") as f:
        json.dump(comp, f)
    os.makedirs(ref_dir, exist_ok=True)
    subprocess.run([WELDER, "render", weld, "-f", "1-3"], check=True, stdout=subprocess.DEVNULL)


@unittest.skipUnless(os.path.isfile(WELDER), "the welder program isn't built (set WELDER_BIN)")
class NkCompare(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.mkdtemp(prefix="nk_compare_")

    def shot(self, name, script_multiply, reference_multiply, settings=None):
        folder = os.path.join(self.tmp, "shots", name)
        os.makedirs(folder)
        with open(os.path.join(folder, name + ".nk"), "w") as f:
            f.write(NK % script_multiply)
        scratch = os.path.join(self.tmp, "scratch", name)  # not in the shot folder: one .nk per shot
        os.makedirs(scratch)
        render_reference(NK % reference_multiply, os.path.join(folder, "ref"), scratch)
        if settings:
            with open(os.path.join(folder, "shot.json"), "w") as f:
                json.dump(settings, f)
        return folder

    def test_compare_command(self):
        folder = self.shot("cmd", 1, 1)
        ref = os.path.join(folder, "ref", "comp.####.exr")
        same = subprocess.run([WELDER, "compare", ref, ref, "-f", "1-3", "-q"], capture_output=True, text=True)
        self.assertEqual(same.returncode, 0, same.stdout + same.stderr)
        self.assertIn("PASS", same.stdout)
        report = os.path.join(self.tmp, "c.json")
        other = os.path.join(self.tmp, "other")
        render_reference(NK % 1.01, other, self.tmp)
        diff = subprocess.run([WELDER, "compare", os.path.join(other, "comp.####.exr"), ref, "-f", "1-3", "--json", report,
                               "--diff", os.path.join(self.tmp, "d.####.exr")], capture_output=True, text=True)
        self.assertEqual(diff.returncode, 1, diff.stdout + diff.stderr)
        with open(report) as f:
            r = json.load(f)
        self.assertFalse(r["pass"])
        self.assertEqual(r["failed"], 3)
        self.assertAlmostEqual(r["frames"][0]["max_error"], 0.01, delta=0.002)  # 1% of a ramp reaching ~1
        self.assertTrue(os.path.isfile(os.path.join(self.tmp, "d.0002.exr")))
        # within a looser tolerance it matches
        loose = subprocess.run([WELDER, "compare", os.path.join(other, "comp.####.exr"), ref, "-f", "1-3", "--tolerance", "0.02", "-q"])
        self.assertEqual(loose.returncode, 0)
        missing = subprocess.run([WELDER, "compare", os.path.join(self.tmp, "nope.####.exr"), ref, "-f", "1", "-q"],
                                 capture_output=True, text=True)
        self.assertEqual(missing.returncode, 2)
        no_frames = subprocess.run([WELDER, "compare", ref, ref], capture_output=True, text=True)
        self.assertEqual(no_frames.returncode, 2)

    def test_shots_report(self):
        self.shot("match", 1.2, 1.2)
        self.shot("changed", 1.2, 1.0)
        self.shot("loose", 1.0, 1.001, {"tolerance": 0.01, "frames": "2-3"})
        out = os.path.join(self.tmp, "results")
        code = nk_compare.main([os.path.join(self.tmp, "shots"), "--welder", WELDER, "--out", out, "-j", "2"])
        self.assertEqual(code, 1)  # one shot differs
        with open(os.path.join(out, "report.json")) as f:
            shots = {s["shot"]: s for s in json.load(f)["shots"]}
        self.assertEqual(shots["match"]["status"], "match")
        self.assertTrue(shots["match"]["pass"])
        self.assertEqual(shots["changed"]["status"], "differs")
        self.assertEqual(shots["changed"]["frames_failed"], [1, 2, 3])
        self.assertEqual(shots["loose"]["status"], "match")
        self.assertEqual(shots["loose"]["frames"], "2-3")
        self.assertEqual(shots["match"]["import"]["translated"], shots["match"]["import"]["nodes"])
        with open(os.path.join(out, "report.html")) as f:
            page = f.read()
        self.assertIn("2 of 3 shots match", page)
        self.assertIn("differs", page)
        # only one shot, by name
        self.assertEqual(nk_compare.main([os.path.join(self.tmp, "shots"), "--welder", WELDER, "--out", out, "--shot", "match"]), 0)

    def test_relative_plates_in_two_sequences(self):
        shots = os.path.join(self.tmp, "shots")
        out = os.path.join(self.tmp, "results")
        for seq, gain in (("seqA", 1), ("seqB", 2)):
            shot = os.path.join(shots, seq, "sh010")
            ref = os.path.join(shot, "ref")
            os.makedirs(ref)
            render_reference(NK % gain, ref, self.tmp)
            project = "" if seq == "seqA" else " project_directory ref\n"
            plate = "ref/comp.####.exr" if seq == "seqA" else "comp.####.exr"
            script = "Root {\n inputs 0\n first_frame 1\n last_frame 3\n" + project + "}\n"
            script += "Read {\n inputs 0\n file " + plate + "\n name Plate\n}\n"
            script += "Write {\n file out/comp.####.exr\n datatype \"32 bit float\"\n name Write1\n}\n"
            with open(os.path.join(shot, "comp.nk"), "w") as f:
                f.write(script)
        self.assertEqual(nk_compare.main([shots, "--welder", WELDER, "--out", out, "--shot", "sh010", "-j", "2"]), 0)
        with open(os.path.join(out, "report.json")) as f:
            results = json.load(f)["shots"]
        self.assertEqual({r["shot"] for r in results}, {"seqA/sh010", "seqB/sh010"})
        self.assertEqual(len({r["log"] for r in results}), 2)
        self.assertTrue(all(r["pass"] for r in results))
        self.assertEqual([s[0] for s in nk_compare.find_shots(shots, {"seqA/sh010"})], ["seqA/sh010"])

    def test_no_shots(self):
        os.makedirs(os.path.join(self.tmp, "empty"))
        self.assertEqual(nk_compare.main([os.path.join(self.tmp, "empty"), "--welder", WELDER]), 2)


class FramePaths(unittest.TestCase):
    def test_frames_of(self):
        comp = {"frame_range": [1001, 1010]}
        self.assertEqual(nk_compare.frames_of(comp, {"params": {}}, {}), "1001-1010")
        self.assertEqual(nk_compare.frames_of(comp, {"params": {"use_limit": True, "first": 5, "last": 7}}, {}), "5-7")
        self.assertEqual(nk_compare.frames_of(comp, {"params": {}}, {"frames": "1,3"}), "1,3")

    def test_pick_write(self):
        comp = {"nodes": [{"type": "Write", "name": "W1", "params": {"disable": True}}, {"type": "Write", "name": "W2", "params": {}}]}
        self.assertEqual(nk_compare.pick_write(comp, None)["name"], "W2")
        self.assertEqual(nk_compare.pick_write(comp, "W1")["name"], "W1")
        with self.assertRaises(ValueError):
            nk_compare.pick_write(comp, "W3")


if __name__ == "__main__":
    unittest.main()
