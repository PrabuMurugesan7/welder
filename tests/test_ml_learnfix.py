"""LearnFix (ml/strata_ml/tasks/learnfix.py): learn a cleanup from two hand-fixed frames and apply it to
frames it never saw. Needs numpy and PyTorch (CPU is fine; about a minute); skipped without them.

    python -m unittest tests/test_ml_learnfix.py
"""
import json
import os
import shutil
import sys
import tempfile
import unittest

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(HERE, "..", "ml"))
sys.path.insert(0, HERE)

try:
    import numpy as np
    import torch  # noqa: F401
    HAVE = True
except Exception:  # noqa: BLE001
    HAVE = False

if HAVE:
    from test_ml_worker import status, write_job

S = 96  # frame size


def background(f):
    """A smooth textured plate that drifts a little each frame (linear light, top row first)."""
    y, x = np.mgrid[0:S, 0:S].astype(np.float32)
    t = f * 0.15
    r = 0.25 + 0.12 * np.sin(x * 0.11 + t) * np.cos(y * 0.07 - t)
    g = 0.30 + 0.10 * np.cos(x * 0.05 - y * 0.09 + t)
    b = 0.20 + 0.08 * np.sin((x + y) * 0.06 + 2 * t)
    return np.stack([r, g, b], -1)


def marker_at(f):
    """A tracking marker (a bright green dot, radius 4) that moves across the frame."""
    return 20 + 7 * f, 30 + 4 * f  # (x, y)


def plate(f):
    img = background(f).copy()
    mx, my = marker_at(f)
    y, x = np.mgrid[0:S, 0:S]
    dot = ((x - mx) ** 2 + (y - my) ** 2) <= 16
    img[dot] = [0.05, 0.9, 0.1]
    return img, dot


def rgba(rgb):
    return np.concatenate([rgb, np.ones(rgb.shape[:2] + (1,), np.float32)], -1)


@unittest.skipUnless(HAVE, "numpy / torch not installed")
class LearnFixTest(unittest.TestCase):
    def setUp(self):
        self.home = tempfile.mkdtemp(prefix="welder-learnfix-")
        from strata_ml.worker import Worker, load_tasks
        load_tasks()
        self.w = Worker(self.home)

    def tearDown(self):
        shutil.rmtree(self.home, ignore_errors=True)

    def run_queue(self):
        while True:
            k = self.w.next_job()
            if not k:
                break
            self.w.run_job(k)

    def test_learns_a_marker_cleanup_from_two_frames(self):
        train_frames = [1, 6]
        src = [rgba(plate(f)[0]) for f in train_frames]
        fixed = [rgba(background(f)) for f in train_frames]  # the marker painted out by hand
        jd = write_job(self.home, "train1", "learnfix_train", {"steps": 600, "crop": 48, "batch": 8, "size": "small", "lr": 2e-3},
                       {"src": (train_frames, src), "fixed": (train_frames, fixed)})
        self.run_queue()
        st = status(jd)
        self.assertEqual(st["state"], "done", st.get("message"))
        with open(os.path.join(jd, "result.json")) as f:
            res = json.load(f)
        self.assertTrue(os.path.exists(os.path.join(jd, "out", "model.pt")))
        self.assertLess(res["loss"], res["first_loss"] * 0.5, res)  # it learned something

        # apply to frames it never saw (2-5), with the marker somewhere new on each
        apply_frames = [2, 3, 4, 5]
        ja = write_job(self.home, "apply1", "learnfix_apply", {"model_job": "train1"},
                       {"src": (apply_frames, [rgba(plate(f)[0]) for f in apply_frames])})
        self.run_queue()
        st = status(ja)
        self.assertEqual(st["state"], "done", st.get("message"))
        for f in apply_frames:
            img, dot = plate(f)
            clean = background(f)
            out = np.load(os.path.join(ja, "out", f"rgba.{f}.npy")).astype(np.float32)[..., :3]
            before = np.abs(img - clean)[dot].mean()
            after = np.abs(out - clean)[dot].mean()
            # the marker is mostly gone...
            self.assertLess(after, before * 0.35, f"frame {f}: marker error {before:.3f} -> {after:.3f}")
            # ...and the rest of the plate is left as it was
            mx, my = marker_at(f)
            yy, xx = np.mgrid[0:S, 0:S]
            ring = ((xx - mx) ** 2 + (yy - my) ** 2) <= 64  # the dot and a margin around it
            elsewhere = np.abs(out - img)[~ring].mean()
            self.assertLess(elsewhere, 0.01, f"frame {f}: the plate changed away from the marker")
            print(f"    frame {f}: marker error {before:.3f} -> {after:.3f}, change elsewhere {elsewhere:.4f}")

    def test_mask_limits_the_fix(self):
        # train as above, briefly, then apply with an empty mask: nothing may change
        f = [1, 6]
        write_job(self.home, "t2", "learnfix_train", {"steps": 60, "crop": 48, "size": "small"},
                  {"src": (f, [rgba(plate(i)[0]) for i in f]), "fixed": (f, [rgba(background(i)) for i in f])})
        self.run_queue()
        empty = np.zeros((S, S, 4), np.float32)
        ja = write_job(self.home, "a2", "learnfix_apply", {"model_job": "t2"},
                       {"src": ([3], [rgba(plate(3)[0])]), "mask": ([3], [empty])})
        self.run_queue()
        self.assertEqual(status(ja)["state"], "done")
        out = np.load(os.path.join(ja, "out", "rgba.3.npy")).astype(np.float32)[..., :3]
        self.assertLess(np.abs(out - plate(3)[0]).max(), 2e-3)  # (half-float output)

    def test_clear_errors(self):
        same = [rgba(background(1))]
        jd = write_job(self.home, "t3", "learnfix_train", {"steps": 5}, {"src": ([1], same), "fixed": ([1], same)})
        self.run_queue()
        st = status(jd)
        self.assertEqual(st["state"], "error")
        self.assertIn("nothing to learn", st["message"])
        ja = write_job(self.home, "a3", "learnfix_apply", {"model_job": "missing"}, {"src": ([1], same)})
        self.run_queue()
        self.assertIn("press Train first", status(ja)["message"])


if __name__ == "__main__":
    unittest.main(verbosity=2)
