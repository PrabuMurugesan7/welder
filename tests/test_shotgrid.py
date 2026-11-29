"""ShotGrid (Flow) integration against a stand-in server.

    python3 tests/test_shotgrid.py [path/to/welder]

The stand-in answers the REST calls tools/python/welder_shotgrid.py makes (token, search,
create, the three-step upload, notes) the way ShotGrid's v1.1 API does, and records what it was
sent. Without a welder binary only the client is tested; with one, the menu actions also run
through `welder python` on a headless comp.
"""
import json
import os
import shutil
import subprocess
import sys
import tempfile
import threading
import unittest
import urllib.parse
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(HERE, "..", "tools", "python"))
import welder_shotgrid as sg  # noqa: E402

WELDER = sys.argv.pop(1) if len(sys.argv) > 1 and not sys.argv[1].startswith("-") else None


class Fake:
    """What the stand-in holds."""

    def __init__(self):
        self.shots = [
            {"id": 1201, "code": "TGU_001_0069", "sg_cut_in": 1001, "sg_cut_out": 1084, "sg_status_list": "ip",
             "description": "Hero runs through the market", "project": 77},
            {"id": 1202, "code": "TGU_001", "sg_cut_in": 1, "sg_cut_out": 10, "project": 77},
            {"id": 1300, "code": "ABC_010", "sg_head_in": 993, "sg_tail_out": 1100, "project": 78},
        ]
        self.projects = [{"id": 77, "name": "TGU", "sg_frame_rate": 25.0}, {"id": 78, "name": "ABC"}]
        self.notes = [
            {"id": 9001, "subject": "Grade", "content": "Warmer in the shadows", "created_at": "2026-11-27T10:00:00Z",
             "user": "Anish", "shot": 1201},
            {"id": 9002, "subject": "Edges", "content": "Hair edge chatter at 1040", "created_at": "2026-11-28T09:00:00Z",
             "user": "Gokul", "shot": 1201},
        ]
        self.versions = []
        self.uploads = {}
        self.completed = []
        self.tokens = 0


def record(rec, kind):
    rel = {}
    attrs = {k: v for k, v in rec.items() if k not in ("id", "project", "user", "shot")}
    if "project" in rec:
        rel["project"] = {"data": {"type": "Project", "id": rec["project"]}}
    if "user" in rec:
        rel["user"] = {"data": {"type": "HumanUser", "id": 5, "name": rec["user"]}}
    return {"id": rec["id"], "type": kind, "attributes": attrs, "relationships": rel}


def matches(rec, filters):
    for f in filters:
        field, op, value = f
        if field == "code" and op == "in" and rec.get("code") not in value:
            return False
        if field == "id" and op == "is" and rec.get("id") != value:
            return False
        if field == "project" and op == "is" and rec.get("project") != value["id"]:
            return False
        if field == "note_links" and op == "in" and rec.get("shot") not in [v["id"] for v in value]:
            return False
    return True


def make_handler(fake, site):
    class H(BaseHTTPRequestHandler):
        def log_message(self, *a):
            pass

        def _send(self, code, body):
            data = json.dumps(body).encode()
            self.send_response(code)
            self.send_header("Content-Type", "application/json")
            self.send_header("Content-Length", str(len(data)))
            self.end_headers()
            self.wfile.write(data)

        def _body(self):
            n = int(self.headers.get("Content-Length") or 0)
            return self.rfile.read(n) if n else b""

        def _authed(self):
            auth = self.headers.get("Authorization", "")
            if not auth.startswith("Bearer tok-") or not 0 < int(auth[11:] or 0) <= fake.tokens:  # every token issued stays valid
                self._send(401, {"errors": [{"title": "Unauthorized"}]})
                return False
            return True

        def do_POST(self):  # noqa: N802
            u = urllib.parse.urlparse(self.path)
            body = self._body()
            if u.path == "/api/v1.1/auth/access_token":
                form = urllib.parse.parse_qs(body.decode())
                if form.get("client_id") != ["welder"] or form.get("client_secret") != ["s3cret"]:
                    return self._send(400, {"errors": [{"title": "Invalid credentials"}]})
                fake.tokens += 1
                return self._send(200, {"token_type": "Bearer", "access_token": "tok-%d" % fake.tokens, "expires_in": 600})
            if not self._authed():
                return
            if u.path.endswith("/_search"):
                if self.headers.get("Content-Type") != "application/vnd+shotgun.api3_array+json":
                    return self._send(400, {"errors": [{"title": "array filters need the api3_array content type"}]})
                q = json.loads(body)
                kind = u.path.split("/")[-2]
                table, label = {"shots": (fake.shots, "Shot"), "projects": (fake.projects, "Project"),
                                "notes": (fake.notes, "Note")}[kind]
                rows = [r for r in table if matches(r, q["filters"])]
                if urllib.parse.parse_qs(u.query).get("sort") == ["-created_at"]:
                    rows.sort(key=lambda r: r.get("created_at", ""), reverse=True)
                return self._send(200, {"data": [record(r, label) for r in rows]})
            if u.path == "/api/v1.1/entity/versions":
                v = json.loads(body)
                v["id"] = 5000 + len(fake.versions)
                fake.versions.append(v)
                return self._send(201, {"data": {"id": v["id"], "type": "Version", "attributes": {"code": v.get("code")}}})
            if u.path.endswith("/sg_uploaded_movie/_upload"):
                fake.completed.append(json.loads(body))
                return self._send(201, {})
            self._send(404, {"errors": [{"title": "no such endpoint " + u.path}]})

        def do_GET(self):  # noqa: N802
            u = urllib.parse.urlparse(self.path)
            if not self._authed():
                return
            if u.path.endswith("/sg_uploaded_movie/_upload"):
                name = urllib.parse.parse_qs(u.query)["filename"][0]
                return self._send(200, {"data": {"upload_id": "u1", "original_filename": name, "upload_type": "Attachment"},
                                        "links": {"upload": site + "/upload/u1", "complete_upload": u.path}})
            self._send(404, {"errors": [{"title": "no such endpoint"}]})

        def do_PUT(self):  # noqa: N802
            u = urllib.parse.urlparse(self.path)
            if u.path.startswith("/upload/"):
                if not self._authed():  # a ShotGrid-hosted upload takes the token
                    return
                fake.uploads[u.path] = self._body()
                return self._send(200, {})
            self._send(404, {"errors": [{"title": "no such endpoint"}]})

    return H


class ShotGridTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.fake = Fake()
        cls.server = ThreadingHTTPServer(("127.0.0.1", 0), None)
        cls.site = "http://127.0.0.1:%d" % cls.server.server_address[1]
        cls.server.RequestHandlerClass = make_handler(cls.fake, cls.site)
        threading.Thread(target=cls.server.serve_forever, daemon=True).start()
        cls.client = sg.Client(cls.site, "welder", "s3cret")
        cls.tmp = tempfile.mkdtemp()

    @classmethod
    def tearDownClass(cls):
        cls.server.shutdown()
        shutil.rmtree(cls.tmp, ignore_errors=True)

    def test_shot_codes_from_comp_names(self):
        self.assertEqual(sg.shot_candidates("/shows/TGU/TGU_001_0069_comp_CAD_v006.weld"),
                         ["TGU_001_0069_comp_CAD", "TGU_001_0069_comp", "TGU_001_0069", "TGU_001", "TGU"])
        self.assertEqual(sg.shot_candidates("ABC_010.v002.weld"), ["ABC_010", "ABC"])
        self.assertEqual(sg.frames_path("render/shot.####.exr"), "render/shot.%04d.exr")

    def test_finds_the_longest_matching_shot(self):
        shot = sg.find_shot(self.client, "TGU_001_0069_comp_CAD_v006.weld")
        self.assertEqual(shot["id"], 1201)
        self.assertEqual(shot["project"], {"type": "Project", "id": 77})
        self.assertEqual(sg.frame_range_of(shot), (1001, 1084))
        abc = sg.find_shot(self.client, "ABC_010_comp_v001.weld")
        self.assertEqual(sg.frame_range_of(abc), (993, 1100))  # head / tail when there's no cut range
        with self.assertRaises(sg.ShotGridError):
            sg.find_shot(self.client, "XYZ_999_comp_v001.weld")
        with self.assertRaises(sg.ShotGridError):  # narrowed to another project
            sg.find_shot(self.client, "TGU_001_0069_comp_v001.weld", project_id=78)

    def test_bad_key_is_a_clear_error(self):
        bad = sg.Client(self.site, "welder", "wrong")
        with self.assertRaises(sg.ShotGridError) as e:
            bad.find("Shot", [], ["code"])
        self.assertIn("400", str(e.exception))

    def test_unreachable_site(self):
        c = sg.Client("http://127.0.0.1:9", "welder", "s3cret", timeout=2)
        with self.assertRaises(sg.ShotGridError) as e:
            c.find("Shot", [], ["code"])
        self.assertIn("can't reach", str(e.exception))

    def test_notes_newest_first(self):
        found = sg.notes(self.client, {"id": 1201})
        self.assertEqual([n["id"] for n in found], [9002, 9001])
        self.assertEqual(found[0]["user"]["name"], "Gokul")

    def test_create_and_upload(self):
        movie = os.path.join(self.tmp, "x.mov")
        with open(movie, "wb") as f:
            f.write(b"\x00movie")
        v = self.client.create("Version", {"code": "test", "entity": {"type": "Shot", "id": 1201}})
        self.client.upload("Version", v["id"], "sg_uploaded_movie", movie)
        self.assertEqual(self.fake.uploads["/upload/u1"], b"\x00movie")
        self.assertEqual(self.fake.completed[-1]["upload_info"]["original_filename"], "x.mov")
        self.assertEqual(self.fake.completed[-1]["upload_data"]["display_name"], "x.mov")

    def test_settings_from_environment(self):
        old = dict(os.environ)
        try:
            os.environ.update({"SHOTGRID_SITE": self.site + "/", "SHOTGRID_SCRIPT_NAME": "welder",
                               "SHOTGRID_SCRIPT_KEY": "s3cret", "SHOTGRID_PROJECT_ID": "77",
                               "APPDATA": self.tmp, "XDG_CONFIG_HOME": self.tmp})
            s = sg.load_settings()
            self.assertEqual(s["site"], self.site)
            self.assertEqual(s["project_id"], 77)
            del os.environ["SHOTGRID_SCRIPT_KEY"]
            with self.assertRaises(sg.ShotGridError):
                sg.load_settings()
        finally:
            os.environ.clear()
            os.environ.update(old)

    @unittest.skipUnless(WELDER, "pass the welder binary to run the menu actions through it")
    def test_menu_actions_through_welder(self):
        shotdir = os.path.join(self.tmp, "TGU")
        os.makedirs(os.path.join(shotdir, "render"), exist_ok=True)
        comp = os.path.join(shotdir, "TGU_001_0069_comp_CAD_v006.weld")
        with open(comp, "w") as f:
            json.dump({"strata": 1, "format": {"width": 8, "height": 8}, "frame_range": [1, 10], "nodes": [
                {"name": "C", "type": "Constant", "params": {"color": [0.2, 0.3, 0.4, 1], "format": [8, 8]}},
                {"name": "Write1", "type": "Write", "inputs": ["C"], "params": {"file": "render/TGU_001_0069.####.exr"}},
                {"name": "PublishNote", "type": "StickyNote", "params": {"label": "slap comp, warmer shadows"}}]}, f)
        with open(os.path.join(shotdir, "render", "TGU_001_0069.mov"), "wb") as f:
            f.write(b"\x00mov")  # a movie beside the frames goes up with the Version
        scripts = os.path.join(HERE, "..", "tools", "scripts", "ShotGrid")
        driver = os.path.join(self.tmp, "drive.py")
        with open(driver, "w") as f:
            f.write("import runpy, welder\n"
                    "for s in ('Load Shot', 'Publish Version', 'Show Notes'):\n"
                    "    runpy.run_path(%r + '/' + s + '.py')\n"
                    "c = welder.comp()\n"
                    "print('RANGE', c.frame_range, 'FPS', c.fps)\n"
                    "print('NOTE', repr(c['ShotGrid']['label'].value))\n" % scripts)
        env = dict(os.environ, SHOTGRID_SITE=self.site, SHOTGRID_SCRIPT_NAME="welder", SHOTGRID_SCRIPT_KEY="s3cret",
                   APPDATA=self.tmp, XDG_CONFIG_HOME=self.tmp, PYTHONPATH=os.path.join(HERE, "..", "tools", "python"))
        r = subprocess.run([WELDER, "python", driver, "--comp", comp], capture_output=True, text=True, env=env, timeout=120)
        out = r.stdout + r.stderr
        self.assertEqual(r.returncode, 0, out)
        self.assertIn("Loaded TGU_001_0069 (shot 1201)", out)
        self.assertIn("RANGE (1001.0, 1084.0) FPS 25.0", out)
        self.assertIn("Published Write1 as Version", out)
        v = self.fake.versions[-1]
        self.assertEqual(v["entity"], {"type": "Shot", "id": 1201})
        self.assertEqual(v["project"], {"type": "Project", "id": 77})
        self.assertEqual(v["description"], "slap comp, warmer shadows")
        self.assertTrue(v["sg_path_to_frames"].endswith("render/TGU_001_0069.%04d.exr"))
        self.assertEqual((v["sg_first_frame"], v["sg_last_frame"], v["frame_count"]), (1001, 1084, 84))
        self.assertEqual(self.fake.uploads.get("/upload/u1"), b"\x00mov")
        self.assertIn("Hair edge chatter at 1040", out)
        self.assertIn("NOTE 'ShotGrid: TGU_001_0069 - 2 latest notes", out)


if __name__ == "__main__":
    unittest.main(verbosity=2)
