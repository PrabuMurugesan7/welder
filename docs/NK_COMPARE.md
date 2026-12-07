# Checking .nk imports against reference renders

`tools/nk_compare.py` imports each test script with `tools/nk2strata.py`, renders it with
`welder render`, and compares every frame with the frames the script rendered in its original
app, using `welder compare`. It writes a report: one line per shot on the terminal, plus
`report.html` and `report.json`. Use it whenever a node mapping changes, and for every script
someone sends in.

Nested sequence folders are supported. For example, `seqA/sh010` and `seqB/sh010` get separate renders and reports. Use `--shot seqA/sh010` to select one or `--shot sh010` to select both. Relative plate paths resolve from the original script folder or its configured project directory.

## Shots

Each shot is a folder with one `.nk` file and the reference render of one of its Writes:

```
nk-shots/
  shot010/
    shot010_comp_v003.nk
    ref/shot010_comp_v003.####.exr     the Write's render, under the same file name
    shot.json                          optional
  grade_test/
    grade.nk
    ref/grade.####.exr
```

To make the references, render the script's Write in the original app. Keep the Write's file
name, put the frames in `ref/`, and copy the plates the script reads (or map their paths, below).
Float EXR (32-bit, or 16-bit half) gives the closest comparison. With 8- or 16-bit files, both
renders are compared as stored code values, so the Write's colour space has to match too.

`shot.json` sets anything that differs from the defaults:

```json
{
  "write": "Write_EXR",
  "frames": "1001-1010",
  "reference": "ref/comp.####.exr",
  "tolerance": 0.002,
  "fail_percent": 0.01,
  "channels": ["R", "G", "B", "A"],
  "path_mappings": [["/shows/demo/shot010/plates", "plates"]]
}
```

| Key | Default |
|---|---|
| `write` | the first enabled Write |
| `frames` | the Write's limit range, or the script's frame range |
| `reference` | `ref/<the Write's file name>` |
| `tolerance` | `--tolerance` (0.002): the largest difference in a channel that still counts as a match |
| `fail_percent` | `--fail-percent` (0): the % of pixels allowed over the tolerance |
| `channels` | every channel both renders have |
| `path_mappings` | none. Pairs of `[path in the script, folder]`: the folder is relative to the shot, so the plates can sit beside the script |

## Running

```
python3 tools/nk_compare.py nk-shots --welder build/welder --out nk-compare-results -j 4
```

Example output:

```
grade_test                   match           max 0.000183
shot010                      DIFFERS         max 0.0412  3/24 frames differ
1 of 2 shots match; report: nk-compare-results/report.html
```

The exit code is 0 when every shot matches, so it works in CI. Each shot's folder under
`--out` holds:

- the translated `.weld` file and `import_report.json` (what the importer approximated or skipped);
- `render/`, Welder's frames;
- `compare.json`, the measurements for each frame;
- `diff/diff.####.exr`, |Welder − reference| for each channel (leave it out with `--no-diff`);
- `log.txt`.

## `welder compare`

The comparison is also a command on its own, for any two images or sequences:

```
welder compare render.####.exr ref/comp.####.exr -f 1001-1010 --tolerance 0.002 --json c.json --diff d.####.exr
```

- It takes images and image sequences (any format Read opens), not movies: give the
  script's Write an image sequence to compare.
- It compares channels by name, over the union of both data windows (black outside a data window).
- For each channel it reports the largest and mean error, the RMSE, the PSNR against a peak of 1,
  where the largest error is, and how many pixels are over the tolerance.
- A size mismatch, or a channel only one side has, fails the frame. To compare just some
  channels, pass `--channels R,G,B`.
- NaN or infinity on only one side counts as the largest possible difference.
- Exit code: 0 when every frame passes, 1 when some differ, 2 when a file can't be read.

## Tests

The `nk_compare` ctest (`tests/test_nk_compare.py`) needs no Nuke renders. It renders references
with Welder itself and checks three things:

- a shot rendered from the same script matches;
- a shot whose reference came from a changed script is reported as differing, on every frame;
- per-shot settings (tolerance, frames) are applied.
