#!/usr/bin/env python3
"""
nk_compare — check Welder's .nk import against the frames Nuke rendered.

    python3 tools/nk_compare.py <shots-dir> [--welder build/welder] [--out nk-compare-results]
                                [--tolerance 0.002] [--fail-percent 0] [--shot NAME ...] [-j 4]

For every shot it imports the .nk with tools/nk2strata.py, renders the .nk's Write with
`welder render` (same file type and knobs, into the results folder), compares each frame with
`welder compare` against the reference frames, and writes a report (report.html, report.json,
and a line per shot on the terminal). Exit code 0 when every shot matches.

Shot layout (docs/NK_COMPARE.md):

    <shots-dir>/<shot>/<anything>.nk        the script (one per folder)
    <shot>/ref/<the Write's file name>      Nuke's render of that Write, e.g. ref/comp.####.exr
    <shot>/shot.json                        optional settings:
        {"write": "Write1",                 which Write (default: the first enabled one)
         "frames": "1001-1010",             default: the Write's / script's frame range
         "reference": "ref/comp.####.exr",  default: ref/<the Write's file name>
         "tolerance": 0.002, "fail_percent": 0.0, "channels": ["R", "G", "B", "A"],
         "path_mappings": [["/shows/demo/plates", "plates"]]}   (folders relative to the shot)

Standard library only (Python 3.8+).
"""
import argparse
import concurrent.futures
import datetime
import html
import json
import os
import re
import shutil
import subprocess
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import nk2strata  # noqa: E402


def find_welder(given):
    if given:
        return given
    root = os.path.dirname(HERE)
    for p in ("build/welder", "build/welder.exe", "welder", "welder.exe", "bin/welder.exe"):
        c = os.path.join(root, p)
        if os.path.isfile(c):
            return c
    return shutil.which("welder") or "welder"


def find_shots(root, only):
    """[(name, folder, nk)] for each folder under root holding one .nk (root itself included)."""
    root = os.path.abspath(root)
    shots = []
    for folder, dirs, files in os.walk(root):
        dirs[:] = sorted(d for d in dirs if d not in ("ref", "out", "results") and not d.startswith("."))
        nks = sorted(f for f in files if f.lower().endswith(".nk"))
        if len(nks) == 1:
            name = os.path.relpath(folder, root).replace(os.sep, "/")
            if not only or name in only or os.path.basename(folder) in only:
                shots.append((name, folder, os.path.join(folder, nks[0])))
    if shots and shots[0][0] == ".":
        root_name = os.path.basename(root)
        if root_name and not any(s[0].split("/")[0] == root_name for s in shots[1:]):
            shots[0] = (root_name, *shots[0][1:])
    return shots


def pick_write(comp, wanted):
    writes = [n for n in comp["nodes"] if n.get("type") == "Write"]
    if wanted:
        for n in writes:
            if n["name"] == wanted:
                return n
        raise ValueError("no Write named %s (Writes: %s)" % (wanted, ", ".join(n["name"] for n in writes) or "none"))
    for n in writes:
        if not n.get("params", {}).get("disable"):
            return n
    raise ValueError("the script has no Write to render")


def frames_of(comp, write, settings):
    if settings.get("frames"):
        return str(settings["frames"])
    p = write.get("params", {})
    if p.get("use_limit") and "first" in p and "last" in p:
        return "%d-%d" % (int(p["first"]), int(p["last"]))
    fr = comp.get("frame_range", [1, 1])
    return "%d-%d" % (int(fr[0]), int(fr[1]))


def run(cmd, log):
    with open(log, "a", encoding="utf-8") as f:
        f.write("$ " + " ".join(cmd) + "\n")
        f.flush()
        p = subprocess.run(cmd, stdout=f, stderr=subprocess.STDOUT)
    return p.returncode


def tail(path, n=12):
    try:
        with open(path, encoding="utf-8", errors="replace") as f:
            return "".join(f.readlines()[-n:])
    except OSError:
        return ""


def compare_shot(name, folder, nk, a, welder):
    out = os.path.abspath(os.path.join(a.out, name))
    os.makedirs(os.path.join(out, "render"), exist_ok=True)
    log = os.path.join(out, "log.txt")
    open(log, "w").close()
    res = {"shot": name, "nk": nk, "pass": False, "status": "", "log": log}
    settings = {}
    sj = os.path.join(folder, "shot.json")
    if os.path.isfile(sj):
        with open(sj, encoding="utf-8") as f:
            settings = json.load(f)
    tolerance = float(settings.get("tolerance", a.tolerance))
    fail_percent = float(settings.get("fail_percent", a.fail_percent))
    res.update(tolerance=tolerance, fail_percent=fail_percent)
    try:
        # 1. import
        comp, report = nk2strata.convert(nk, a.gizmo_path)
        res["import"] = {"nodes": report["nodes_total"], "translated": report["translated"],
                         "warnings": len(report["warnings"]), "unsupported": report["unsupported_classes"]}
        with open(os.path.join(out, "import_report.json"), "w", encoding="utf-8") as f:
            json.dump(report, f, indent=2)
        write = pick_write(comp, settings.get("write"))
        original = write["params"].get("file", "")
        if not original:
            raise ValueError("the Write %s has no file" % write["name"])
        base = os.path.basename(original.replace("\\", "/"))
        # 2. render the Write into the results folder (same name, so the same type and padding)
        write["params"]["file"] = os.path.join(out, "render", base).replace("\\", "/")
        for n in comp["nodes"]:  # only this Write renders
            if n.get("type") == "Write" and n is not write:
                n.setdefault("params", {})["disable"] = True
        project = comp.setdefault("project", {})
        base_dir = project.get("project_directory", "")
        if not (os.path.isabs(base_dir) or re.match(r"^[A-Za-z]:[/\\]", base_dir)):
            project["project_directory"] = os.path.abspath(os.path.join(folder, base_dir))
        weld = os.path.join(out, os.path.basename(folder) + ".weld")
        with open(weld, "w", encoding="utf-8") as f:
            json.dump(comp, f, indent=2)
        frames = frames_of(comp, write, settings)
        res["frames"] = frames
        cmd = [welder, "render", weld, "-w", write["name"], "-f", frames]
        if settings.get("path_mappings"):
            maps = [[src, os.path.join(folder, dst) if not os.path.isabs(dst) else dst] for src, dst in settings["path_mappings"]]
            mp = os.path.join(out, "path_mappings.json")
            with open(mp, "w", encoding="utf-8") as f:
                json.dump(maps, f)
            cmd += ["--path-mappings", mp]
        if run(cmd, log) != 0:
            res["status"] = "render failed"
            res["error"] = tail(log)
            return res
        # 3. compare
        ref = settings.get("reference") or os.path.join("ref", base)
        ref = ref if os.path.isabs(ref) else os.path.join(folder, ref)
        res["reference"] = ref
        cj = os.path.join(out, "compare.json")
        cmd = [welder, "compare", write["params"]["file"], ref, "-f", frames, "--tolerance", repr(tolerance),
               "--fail-percent", repr(fail_percent), "--json", cj, "-q"]
        if settings.get("channels"):
            cmd += ["--channels", ",".join(settings["channels"])]
        if not a.no_diff:
            cmd += ["--diff", os.path.join(out, "diff", "diff." + "#" * 4 + ".exr")]
            os.makedirs(os.path.join(out, "diff"), exist_ok=True)
        code = run(cmd, log)
        if not os.path.isfile(cj):
            res["status"] = "compare failed"
            res["error"] = tail(log)
            return res
        with open(cj, encoding="utf-8") as f:
            c = json.load(f)
        fr = c["frames"]
        res["compare"] = cj
        res["frames_compared"] = len(fr)
        res["frames_failed"] = [x["frame"] for x in fr if not x.get("pass")]
        res["max_error"] = max((x.get("max_error", 0) for x in fr), default=0)
        worst = max(fr, key=lambda x: x.get("max_error", 0), default=None)
        if worst:
            res["worst"] = {"frame": worst["frame"], **worst.get("worst", {})}
        errors = [x for x in fr if x.get("error") or x.get("problem")]
        if errors:
            res["first_problem"] = errors[0].get("error") or errors[0].get("problem")
        res["pass"] = code == 0
        res["status"] = "match" if code == 0 else ("unreadable" if code == 2 else "differs")
    except (OSError, ValueError, KeyError) as e:
        res["status"] = "error"
        res["error"] = str(e)
    return res


def write_html(path, results, a):
    rows = []
    for r in results:
        imp = r.get("import", {})
        unsupported = ", ".join("%s x%d" % kv for kv in sorted(imp.get("unsupported", {}).items()))
        detail = r.get("error") or r.get("first_problem") or ""
        if r.get("frames_failed"):
            ff = r["frames_failed"]
            detail = ("frames %s%s; " % (", ".join(map(str, ff[:12])), "..." if len(ff) > 12 else "")) + detail
        worst = r.get("worst", {})
        rel = lambda p: os.path.relpath(p, os.path.dirname(path)).replace("\\", "/") if p else ""
        rows.append(
            "<tr class='%s'><td>%s</td><td><b>%s</b></td><td>%s</td><td>%s</td><td>%s</td><td>%s</td><td>%s</td>"
            "<td><pre>%s</pre></td><td><a href='%s'>log</a>%s</td></tr>" % (
                "pass" if r["pass"] else "fail", html.escape(r["shot"]), html.escape(r["status"]),
                html.escape(r.get("frames", "")),
                "%.6g" % r["max_error"] if "max_error" in r else "",
                html.escape("frame %s, %s at %s,%s" % (worst.get("frame"), worst.get("channel"), worst.get("x"), worst.get("y")))
                if worst.get("channel") else "",
                "%d / %d" % (imp.get("translated", 0), imp.get("nodes", 0)) + (" (%d warnings)" % imp["warnings"] if imp.get("warnings") else ""),
                html.escape(unsupported), html.escape(detail.strip()),
                html.escape(rel(r.get("log"))),
                " &middot; <a href='%s'>compare</a>" % html.escape(rel(r["compare"])) if r.get("compare") else ""))
    passed = sum(1 for r in results if r["pass"])
    doc = """<!doctype html><meta charset="utf-8"><title>nk compare</title>
<style>
body{font:14px system-ui,sans-serif;margin:24px;background:#1e1e1e;color:#ddd}
table{border-collapse:collapse;width:100%%}td,th{border-bottom:1px solid #444;padding:6px 8px;text-align:left;vertical-align:top}
th{color:#aaa;font-weight:600}tr.pass b{color:#7c7}tr.fail b{color:#f77}pre{margin:0;white-space:pre-wrap;font-size:12px;color:#bbb}
a{color:#8ab4f8}
</style>
<h2>Welder .nk import vs reference renders</h2>
<p>%d of %d shots match &middot; tolerance %g, fail above %g%% of pixels &middot; %s</p>
<table><tr><th>shot</th><th>result</th><th>frames</th><th>max error</th><th>worst</th><th>nodes translated</th>
<th>unsupported</th><th>details</th><th></th></tr>
%s
</table>""" % (passed, len(results), a.tolerance, a.fail_percent, datetime.datetime.now().strftime("%Y-%m-%d %H:%M"), "\n".join(rows))
    with open(path, "w", encoding="utf-8") as f:
        f.write(doc)


def main(argv=None):
    ap = argparse.ArgumentParser(description="Compare Welder's renders of .nk scripts with reference renders.")
    ap.add_argument("shots", help="a folder of shot folders (each: one .nk, ref/ frames, optional shot.json)")
    ap.add_argument("--welder", help="the welder command-line program (default: build/welder, then PATH)")
    ap.add_argument("--out", default="nk-compare-results", help="results folder (default: nk-compare-results)")
    ap.add_argument("--tolerance", type=float, default=0.002, help="largest per-channel difference that still matches")
    ap.add_argument("--fail-percent", type=float, default=0.0, help="%% of pixels allowed over the tolerance")
    ap.add_argument("--shot", action="append", default=[], help="only this shot (repeatable)")
    ap.add_argument("--gizmo-path", action="append", default=[], help="a folder to find .gizmo files in (repeatable)")
    ap.add_argument("--no-diff", action="store_true", help="don't write difference images")
    ap.add_argument("-j", "--jobs", type=int, default=1, help="shots at a time")
    a = ap.parse_args(argv)
    welder = find_welder(a.welder)
    shots = find_shots(a.shots, set(a.shot))
    if not shots:
        print("no shots under %s (a shot is a folder with one .nk)" % a.shots, file=sys.stderr)
        return 2
    os.makedirs(a.out, exist_ok=True)
    with concurrent.futures.ThreadPoolExecutor(max_workers=max(1, a.jobs)) as ex:
        results = list(ex.map(lambda s: compare_shot(s[0], s[1], s[2], a, welder), shots))
    for r in results:
        extra = ""
        if "max_error" in r:
            extra = "  max %.6g" % r["max_error"]
            if r.get("frames_failed"):
                extra += "  %d/%d frames differ" % (len(r["frames_failed"]), r.get("frames_compared", 0))
        if r.get("error"):
            extra += "  " + r["error"].strip().splitlines()[-1] if r["error"].strip() else ""
        print("%-28s %-14s%s" % (r["shot"], r["status"].upper() if not r["pass"] else "match", extra))
    with open(os.path.join(a.out, "report.json"), "w", encoding="utf-8") as f:
        json.dump({"tolerance": a.tolerance, "fail_percent": a.fail_percent, "shots": results}, f, indent=2)
    write_html(os.path.join(a.out, "report.html"), results, a)
    passed = sum(1 for r in results if r["pass"])
    print("%d of %d shots match; report: %s" % (passed, len(results), os.path.join(a.out, "report.html")))
    return 0 if passed == len(results) else 1


if __name__ == "__main__":
    sys.exit(main())
