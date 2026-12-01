"""LearnFix: learn a fix from a few hand-done frames, then apply it to the rest of the shot.

train  inputs: src (the plate) and fixed (the same frames fixed by hand: paint, a grade, a
       removal...), optionally mask (where the fix is: its alpha, or luminance). A small U-Net
       learns the change as a correction added to the plate, in a log space so highlights and
       darks count alike. Crops are picked around the changed pixels as often as anywhere else,
       so a small fix isn't drowned by the unchanged frame. Writes out/model.pt and, on the
       training frames, the model's result next to the hand fix (output "rgba"), with the loss.
apply  input src (every frame), the train job's key in params["model_job"], optionally mask
       (limits the fix to it). Runs the model in overlapping tiles (so a 4K frame doesn't need a
       4K-sized GPU allocation) and writes "rgba" (the plate's own alpha kept).

Frames come and go as linear Rec.709, top row first (strata_ml.util.FrameSeq).
"""

import os
import random

import numpy as np

from ..util import Cancelled  # noqa: F401  (ctx.progress raises it)


# ---------------------------------------------------------------- the model

def _torch():
    import torch
    import torch.nn as nn
    import torch.nn.functional as F
    return torch, nn, F


def encode(x, np_or_torch=np):
    """Linear light -> a log-like space (sign-preserving): HDR highlights and dark detail weigh alike."""
    return np_or_torch.sign(x) * np_or_torch.log1p(np_or_torch.abs(x) * 4.0)


def decode(y, np_or_torch=np):
    return np_or_torch.sign(y) * np_or_torch.expm1(np_or_torch.abs(y)) / 4.0


def build(width=32, in_ch=3):
    torch, nn, F = _torch()

    def block(a, b):
        return nn.Sequential(nn.Conv2d(a, b, 3, padding=1), nn.LeakyReLU(0.1, inplace=True),
                             nn.Conv2d(b, b, 3, padding=1), nn.LeakyReLU(0.1, inplace=True))

    class UNet(nn.Module):
        """Three levels; predicts the correction (3 channels) to add to the encoded plate."""

        def __init__(self):
            super().__init__()
            w = width
            self.e1, self.e2, self.e3 = block(in_ch, w), block(w, 2 * w), block(2 * w, 4 * w)
            self.d2, self.d1 = block(6 * w, 2 * w), block(3 * w, w)
            self.head = nn.Conv2d(w, 3, 1)
            nn.init.zeros_(self.head.weight)  # starts as "change nothing"
            nn.init.zeros_(self.head.bias)

        def forward(self, x):
            a = self.e1(x)
            b = self.e2(F.avg_pool2d(a, 2))
            c = self.e3(F.avg_pool2d(b, 2))
            u = F.interpolate(c, size=b.shape[-2:], mode="bilinear", align_corners=False)
            u = self.d2(torch.cat([u, b], 1))
            u = F.interpolate(u, size=a.shape[-2:], mode="bilinear", align_corners=False)
            u = self.d1(torch.cat([u, a], 1))
            return x[:, :3] + self.head(u)

    return UNet()


def _device():
    try:
        from ..device import current
        return current().torch_device
    except Exception:  # noqa: BLE001
        torch, _, _ = _torch()
        return "cuda" if torch.cuda.is_available() else "cpu"


def _mask_of(seq, frame):
    """A mask input's matte: its alpha when it has one, else its luminance."""
    if seq is None:
        return None
    if "A" in seq.channels:
        return np.clip(seq.alpha(frame), 0, 1)
    rgb = seq.rgb(frame)
    return np.clip(0.2126 * rgb[..., 0] + 0.7152 * rgb[..., 1] + 0.0722 * rgb[..., 2], 0, 1)


def run_tiled(model, enc_rgb, tile=512, overlap=32, device="cpu"):
    """The model over an encoded H x W x 3 image in overlapping tiles, feathered together."""
    torch, _, F = _torch()
    h, w = enc_rgb.shape[:2]
    out = np.zeros_like(enc_rgb, dtype=np.float32)
    weight = np.zeros((h, w, 1), np.float32)
    step = max(16, tile - 2 * overlap)
    ys = list(range(0, max(1, h - tile), step)) + [max(0, h - tile)]
    xs = list(range(0, max(1, w - tile), step)) + [max(0, w - tile)]
    ramp = lambda n: np.minimum(np.minimum(np.arange(n) + 1, np.arange(n)[::-1] + 1) / max(1, overlap), 1.0)
    with torch.no_grad():
        for y in sorted(set(ys)):
            for x in sorted(set(xs)):
                patch = enc_rgb[y:y + tile, x:x + tile]
                ph, pw = patch.shape[:2]
                t = torch.from_numpy(np.ascontiguousarray(patch.transpose(2, 0, 1)))[None].float().to(device)
                pad_h, pad_w = (-ph) % 4, (-pw) % 4
                if pad_h or pad_w:
                    t = F.pad(t, (0, pad_w, 0, pad_h), mode="replicate")
                r = model(t)[0, :, :ph, :pw].float().cpu().numpy().transpose(1, 2, 0)
                wgt = (ramp(ph)[:, None] * ramp(pw)[None, :])[..., None].astype(np.float32)
                out[y:y + ph, x:x + pw] += r * wgt
                weight[y:y + ph, x:x + pw] += wgt
    return out / np.maximum(weight, 1e-6)


# ---------------------------------------------------------------- train

def train(ctx, p):
    torch, nn, F = _torch()
    src, fixed, mask = ctx.input("src"), ctx.input("fixed"), ctx.input("mask")
    if src is None:
        raise RuntimeError("connect the src input (the plate)")
    if fixed is None:
        raise RuntimeError("connect the fixed input (the plate fixed by hand on the training frames)")
    frames = [f for f in src.frames if f in set(fixed.frames)]
    if not frames:
        raise RuntimeError("no training frames: list the frames you fixed by hand in 'training frames'")
    steps = int(p.get("steps", 1500))
    crop = int(p.get("crop", 128))
    batch = int(p.get("batch", 8))
    width = {"small": 24, "medium": 32, "large": 48}.get(p.get("size", "medium"), 32)
    lr = float(p.get("lr", 1e-3))
    seed = int(p.get("seed", 1))
    random.seed(seed)
    np.random.seed(seed)
    torch.manual_seed(seed)
    dev = _device()
    ctx.log(f"LearnFix: {len(frames)} training frame(s), {steps} steps, crops {crop}, batch {batch}, width {width} on {dev}")

    # the pairs, encoded; where they differ (to aim crops at the fix)
    pairs = []
    for f in frames:
        a = encode(src.rgb(f))
        b = encode(fixed.rgb(f))
        if a.shape != b.shape:
            raise RuntimeError(f"frame {f}: src is {a.shape[1]}x{a.shape[0]}, fixed is {b.shape[1]}x{b.shape[0]}")
        diff = np.abs(b - a).max(axis=2)
        m = _mask_of(mask, f) if mask is not None and f in mask.frames else None
        changed = np.argwhere((diff > 2e-3) if m is None else (m > 0.05))
        pairs.append((a.astype(np.float32), b.astype(np.float32), changed))
    if all(len(c) == 0 for _, _, c in pairs):
        raise RuntimeError("the fixed frames are the same as the plate: there's nothing to learn")
    h, w = pairs[0][0].shape[:2]
    crop = max(16, min(crop, h, w) // 4 * 4)

    def sample():
        xs, ys = [], []
        for _ in range(batch):
            a, b, changed = random.choice(pairs)
            if len(changed) and random.random() < 0.6:  # around the fix
                cy, cx = changed[random.randrange(len(changed))]
                y0 = int(np.clip(cy - crop // 2 + random.randint(-crop // 4, crop // 4), 0, h - crop))
                x0 = int(np.clip(cx - crop // 2 + random.randint(-crop // 4, crop // 4), 0, w - crop))
            else:
                y0, x0 = random.randint(0, h - crop), random.randint(0, w - crop)
            pa, pb = a[y0:y0 + crop, x0:x0 + crop], b[y0:y0 + crop, x0:x0 + crop]
            if random.random() < 0.5:  # flips: more examples from the same frames
                pa, pb = pa[:, ::-1], pb[:, ::-1]
            if random.random() < 0.5:
                pa, pb = pa[::-1], pb[::-1]
            xs.append(np.ascontiguousarray(pa.transpose(2, 0, 1)))
            ys.append(np.ascontiguousarray(pb.transpose(2, 0, 1)))
        return torch.from_numpy(np.stack(xs)).to(dev), torch.from_numpy(np.stack(ys)).to(dev)

    model = build(width).to(dev)
    opt = torch.optim.Adam(model.parameters(), lr=lr)
    sched = torch.optim.lr_scheduler.OneCycleLR(opt, max_lr=lr, total_steps=max(1, steps), pct_start=0.1)
    ema, first = None, None
    for s in range(steps):
        x, y = sample()
        pred = model(x)
        err = (pred - y).abs()
        # pixels the fix changed weigh more than the rest (which teaches "leave the plate alone")
        weight = 1.0 + 4.0 * ((y - x).abs().amax(1, keepdim=True) > 2e-3).float()
        loss = (err * weight).mean()
        opt.zero_grad(set_to_none=True)
        loss.backward()
        opt.step()
        sched.step()
        v = float(loss.detach().cpu())
        ema = v if ema is None else 0.95 * ema + 0.05 * v
        first = ema if first is None and s >= 20 else first
        if s % 10 == 0 or s == steps - 1:
            ctx.progress((s + 1) / steps * 0.9, f"step {s + 1}/{steps}  loss {ema:.4f}", detail={"step": s + 1, "loss": ema})

    os.makedirs(ctx.out_dir, exist_ok=True)
    torch.save({"state": {k: v.cpu() for k, v in model.state_dict().items()}, "width": width, "version": 1,
                "frames": frames, "crop": crop, "steps": steps}, os.path.join(ctx.out_dir, "model.pt"))
    # the model's result on the training frames, to compare with the hand fix
    model.eval()
    err = []
    for i, f in enumerate(frames):
        ctx.progress(0.9 + 0.1 * i / len(frames), f"checking frame {f}")
        a, b, _ = pairs[i]
        out = decode(run_tiled(model, a, device=dev))
        err.append(float(np.abs(out - decode(b)).mean()))
        ctx.write_frame("rgba", f, np.concatenate([out, src.alpha(f)[..., None]], axis=2))
    msg = f"trained on {len(frames)} frame(s): loss {first or ema:.4f} -> {ema:.4f}, mean error {np.mean(err):.4f}"
    ctx.log(msg)
    return ctx.result(message=msg, loss=ema, first_loss=first, frames=frames, mean_error=float(np.mean(err)),
                      model="out/model.pt")


# ---------------------------------------------------------------- apply

def load_model(path, dev):
    torch, _, _ = _torch()
    ck = torch.load(path, map_location="cpu", weights_only=True)
    model = build(int(ck.get("width", 32)))
    model.load_state_dict(ck["state"])
    return model.to(dev).eval()


def apply(ctx, p):
    from ..worker import job_dir
    src, mask = ctx.input("src"), ctx.input("mask")
    if src is None:
        raise RuntimeError("connect the src input")
    key = p.get("model_job", "")
    path = p.get("model_path") or (os.path.join(job_dir(ctx.home, key), "out", "model.pt") if key else "")
    if not path or not os.path.exists(path):
        raise RuntimeError("no trained model: press Train first (or the training job's files were cleared)")
    dev = _device()
    model = load_model(path, dev)
    tile = int(p.get("tile", 512))
    for i, f in enumerate(src.frames):
        ctx.progress(i / len(src.frames), f"frame {f}")
        rgb = src.rgb(f)
        out = decode(run_tiled(model, encode(rgb).astype(np.float32), tile=tile, device=dev))
        m = _mask_of(mask, f) if mask is not None and f in mask.frames else None
        if m is not None:
            if m.shape != out.shape[:2]:
                raise RuntimeError(f"frame {f}: the mask isn't the plate's size")
            out = rgb + m[..., None] * (out - rgb)
        ctx.write_frame("rgba", f, np.concatenate([out, src.alpha(f)[..., None]], axis=2))
    return ctx.result(message=f"applied to {len(src.frames)} frame(s)")
