"""ShotGrid (Autodesk Flow Production Tracking) for Welder.

Load the shot a comp belongs to, publish rendered Writes as Versions (with their movie), and read
the shot's notes - from the Scripts > ShotGrid menu, or from your own scripts:

    import welder_shotgrid as sg
    shot = sg.load_shot()            # frame range and fps from ShotGrid, a note in the node graph
    sg.publish_version("Write1", "slap comp, new grade")
    sg.show_notes()

Settings come from a ScriptKey your ShotGrid admin makes (Admin > Scripts), in shotgrid.json in
Welder's settings folder (%APPDATA%\\Welder on Windows, ~/.config/welder elsewhere):

    {"site": "https://yourstudio.shotgrid.autodesk.com", "script_name": "welder",
     "script_key": "...", "project_id": 123}

or in the environment: SHOTGRID_SITE, SHOTGRID_SCRIPT_NAME, SHOTGRID_SCRIPT_KEY,
SHOTGRID_PROJECT_ID (these win). project_id is optional: it narrows the shot search when shot
codes repeat across projects.

Only the Python standard library is used (ShotGrid's REST API, v1.1): nothing to install.
"""

import json
import os
import re
import sys
import time
import urllib.error
import urllib.parse
import urllib.request

API = "/api/v1.1"
SHOT_FIELDS = ["code", "description", "sg_status_list", "sg_cut_in", "sg_cut_out", "sg_head_in", "sg_tail_out",
               "project"]


class ShotGridError(RuntimeError):
    pass


# ---------------------------------------------------------------- settings

def settings_path():
    if sys.platform == "win32":
        base = os.environ.get("APPDATA") or os.path.expanduser("~")
        return os.path.join(base, "Welder", "shotgrid.json")
    base = os.environ.get("XDG_CONFIG_HOME") or os.path.join(os.path.expanduser("~"), ".config")
    return os.path.join(base, "welder", "shotgrid.json")


def load_settings():
    s = {}
    p = settings_path()
    if os.path.exists(p):
        with open(p, encoding="utf-8") as f:
            s = json.load(f)
    env = {"site": "SHOTGRID_SITE", "script_name": "SHOTGRID_SCRIPT_NAME", "script_key": "SHOTGRID_SCRIPT_KEY",
           "project_id": "SHOTGRID_PROJECT_ID"}
    for k, e in env.items():
        if os.environ.get(e):
            s[k] = os.environ[e]
    if s.get("project_id") not in (None, ""):
        s["project_id"] = int(s["project_id"])
    missing = [k for k in ("site", "script_name", "script_key") if not s.get(k)]
    if missing:
        raise ShotGridError("ShotGrid isn't set up: %s missing. Run Scripts > ShotGrid > Settings, or set "
                            "SHOTGRID_SITE / SHOTGRID_SCRIPT_NAME / SHOTGRID_SCRIPT_KEY." % ", ".join(missing))
    s["site"] = s["site"].rstrip("/")
    return s


def write_settings_template():
    """Writes an empty shotgrid.json to fill in (if there is none) and returns its path."""
    p = settings_path()
    if not os.path.exists(p):
        os.makedirs(os.path.dirname(p), exist_ok=True)
        with open(p, "w", encoding="utf-8") as f:
            json.dump({"site": "https://yourstudio.shotgrid.autodesk.com", "script_name": "", "script_key": "",
                       "project_id": None}, f, indent=2)
    return p


# ---------------------------------------------------------------- REST client

class Client:
    """A small ShotGrid REST client: a script key's token (renewed when it runs out), search,
    create, update and file upload."""

    def __init__(self, site, script_name, script_key, timeout=30):
        self.site = site.rstrip("/")
        self.script_name = script_name
        self.script_key = script_key
        self.timeout = timeout
        self._token = None
        self._expires = 0.0

    @classmethod
    def from_settings(cls, settings=None):
        s = settings or load_settings()
        return cls(s["site"], s["script_name"], s["script_key"])

    # -- plumbing
    def _open(self, req):
        try:
            with urllib.request.urlopen(req, timeout=self.timeout) as r:
                body = r.read()
                return json.loads(body) if body else {}
        except urllib.error.HTTPError as e:
            detail = ""
            try:
                errs = json.loads(e.read()).get("errors", [])
                detail = "; ".join(x.get("title", "") + (": " + x["detail"] if x.get("detail") else "") for x in errs)
            except Exception:
                pass
            raise ShotGridError("ShotGrid said %d %s%s" % (e.code, e.reason, (" (" + detail + ")") if detail else ""))
        except urllib.error.URLError as e:
            raise ShotGridError("can't reach %s: %s" % (self.site, e.reason))

    def _auth(self):
        if self._token and time.time() < self._expires - 30:
            return self._token
        data = urllib.parse.urlencode({"grant_type": "client_credentials", "client_id": self.script_name,
                                       "client_secret": self.script_key}).encode()
        req = urllib.request.Request(self.site + API + "/auth/access_token", data=data, method="POST",
                                     headers={"Accept": "application/json",
                                              "Content-Type": "application/x-www-form-urlencoded"})
        r = self._open(req)
        if "access_token" not in r:
            raise ShotGridError("ShotGrid didn't give a token (check the script name and key)")
        self._token = r["access_token"]
        self._expires = time.time() + float(r.get("expires_in", 600))
        return self._token

    def request(self, method, path, body=None, content_type="application/json", query=None):
        url = self.site + API + path
        if query:
            url += "?" + urllib.parse.urlencode(query)
        data = None if body is None else json.dumps(body).encode()
        req = urllib.request.Request(url, data=data, method=method,
                                     headers={"Accept": "application/json", "Content-Type": content_type,
                                              "Authorization": "Bearer " + self._auth()})
        return self._open(req)

    # -- entities
    @staticmethod
    def _flat(rec):
        """A REST record {"id", "type", "attributes", "relationships"} as one dict."""
        out = {"id": rec.get("id"), "type": rec.get("type")}
        out.update(rec.get("attributes", {}))
        for k, v in rec.get("relationships", {}).items():
            out[k] = v.get("data")
        return out

    def find(self, entity_type, filters, fields, sort=None, limit=500):
        body = {"filters": filters, "fields": fields}
        query = {"page[size]": limit}
        if sort:
            query["sort"] = sort
        r = self.request("POST", "/entity/%s/_search" % _plural(entity_type), body,
                         content_type="application/vnd+shotgun.api3_array+json", query=query)
        return [self._flat(x) for x in r.get("data", [])]

    def create(self, entity_type, data):
        r = self.request("POST", "/entity/%s" % _plural(entity_type), data)
        return self._flat(r.get("data", {}))

    def update(self, entity_type, entity_id, data):
        r = self.request("PUT", "/entity/%s/%d" % (_plural(entity_type), entity_id), data)
        return self._flat(r.get("data", {}))

    def upload(self, entity_type, entity_id, field, path, display_name=None):
        """Uploads a file into a field (sg_uploaded_movie on a Version): ask for an upload URL, send
        the bytes there, then tell ShotGrid it's done."""
        name = os.path.basename(path)
        base = "/entity/%s/%d/%s/_upload" % (_plural(entity_type), entity_id, field)
        info = self.request("GET", base, query={"filename": name})
        target = info.get("links", {}).get("upload")
        if not target:
            raise ShotGridError("ShotGrid gave no upload address")
        with open(path, "rb") as f:
            blob = f.read()
        headers = {"Content-Type": "application/octet-stream"}
        if target.startswith(self.site):  # a ShotGrid-hosted upload needs the token; S3's signed URL must not get it
            headers["Authorization"] = "Bearer " + self._auth()
        self._open(urllib.request.Request(target, data=blob, method="PUT", headers=headers))
        complete = info.get("links", {}).get("complete_upload") or (API + base)
        if complete.startswith(API):
            complete = complete[len(API):]
        self.request("POST", complete, {"upload_info": info.get("data", {}),
                                        "upload_data": {"display_name": display_name or name}})


def _plural(entity_type):
    t = entity_type[0].lower() + entity_type[1:]
    return t if t.endswith("s") else t + "s"


# ---------------------------------------------------------------- shots

def shot_candidates(comp_path):
    """Possible shot codes from a comp's file name, longest first:
    TGU_001_0069_comp_CAD_v006.weld -> TGU_001_0069_comp_CAD, ..., TGU_001_0069, TGU_001, TGU."""
    stem = os.path.splitext(os.path.basename(comp_path or ""))[0]
    stem = re.sub(r"[._-]v\d+$", "", stem)
    parts = re.split(r"([_.-])", stem)
    out = []
    for i in range(len(parts), 0, -2):
        code = "".join(parts[:i]).strip("_.-")
        if code and code not in out:
            out.append(code)
    return out


def find_shot(client, comp_path, project_id=None):
    codes = shot_candidates(comp_path)
    if not codes:
        raise ShotGridError("save the comp first: the shot is found from its file name")
    filters = [["code", "in", codes]]
    if project_id:
        filters.append(["project", "is", {"type": "Project", "id": project_id}])
    shots = client.find("Shot", filters, SHOT_FIELDS)
    if not shots:
        raise ShotGridError("no shot in ShotGrid matches %s (looked for %s)" % (os.path.basename(comp_path), ", ".join(codes)))
    rank = {c: i for i, c in enumerate(codes)}  # the longest matching code
    shots.sort(key=lambda s: rank.get(s.get("code"), 99))
    return shots[0]


def frame_range_of(shot):
    """The shot's working range: cut in-out, else head in to tail out."""
    a, b = shot.get("sg_cut_in"), shot.get("sg_cut_out")
    if a is None or b is None:
        a, b = shot.get("sg_head_in"), shot.get("sg_tail_out")
    return (a, b) if a is not None and b is not None else None


def frames_path(pattern):
    """A Write's file pattern as ShotGrid wants it: #### -> %04d."""
    return re.sub(r"#+", lambda m: "%%0%dd" % len(m.group(0)), pattern)


# ---------------------------------------------------------------- in Welder

NOTE_NODE = "ShotGrid"


def _welder():
    import welder  # noqa: E402 (only when run from Welder)
    return welder


def _note(comp, text):
    """The ShotGrid sticky note in the node graph (made the first time)."""
    if NOTE_NODE in comp:
        comp[NOTE_NODE]["label"] = text
    else:
        comp.create("StickyNote", NOTE_NODE, label=text)


def load_shot(client=None, settings=None):
    """Finds the comp's shot, sets the frame range (and fps, from the project) and puts the shot's
    details in a sticky note. Returns the shot."""
    w = _welder()
    s = settings or load_settings()
    client = client or Client.from_settings(s)
    comp = w.comp()
    shot = find_shot(client, comp.path, s.get("project_id"))
    rng = frame_range_of(shot)
    if rng:
        comp.frame_range = rng
    project = shot.get("project") or {}
    if project.get("id"):
        p = client.find("Project", [["id", "is", project["id"]]], ["name", "sg_frame_rate"])
        if p and p[0].get("sg_frame_rate"):
            comp.fps = float(p[0]["sg_frame_rate"])
    lines = ["ShotGrid: %s  (shot %d)" % (shot["code"], shot["id"]),
             "status: %s" % (shot.get("sg_status_list") or "-")]
    if rng:
        lines.append("frames: %g-%g" % rng)
    if shot.get("description"):
        lines.append(shot["description"])
    _note(comp, "\n".join(lines))
    w.message("ShotGrid: loaded %s%s" % (shot["code"], " (%g-%g)" % rng if rng else ""))
    return shot


def publish_version(write, description="", client=None, settings=None, upload_movie=True, status="rev"):
    """Makes a Version of the shot for a rendered Write: its frames, range and (when the Write
    renders a movie, or a movie with the same name sits beside the frames) the movie, uploaded so
    it plays in ShotGrid. Returns the Version."""
    w = _welder()
    s = settings or load_settings()
    client = client or Client.from_settings(s)
    comp = w.comp()
    node = comp[write] if isinstance(write, str) else write
    if node.type != "Write":
        raise ShotGridError("%s isn't a Write" % node.name)
    shot = find_shot(client, comp.path, s.get("project_id"))
    pattern = node["file"].value
    if not pattern:
        raise ShotGridError("%s has no file" % node.name)
    if not os.path.isabs(pattern) and comp.path:
        pattern = os.path.join(os.path.dirname(comp.path), pattern)
    first, last = comp.frame_range
    is_movie = os.path.splitext(pattern)[1].lower() in (".mov", ".mp4", ".mxf", ".mkv", ".avi")
    data = {
        "code": os.path.splitext(os.path.basename(comp.path or node.name))[0],
        "entity": {"type": "Shot", "id": shot["id"]},
        "project": shot.get("project"),
        "description": description,
        "sg_status_list": status,
        "sg_first_frame": int(first),
        "sg_last_frame": int(last),
        "frame_range": "%d-%d" % (first, last),
        "frame_count": int(last - first + 1),
    }
    if is_movie:
        data["sg_path_to_movie"] = pattern
    else:
        data["sg_path_to_frames"] = frames_path(pattern)
    version = client.create("Version", {k: v for k, v in data.items() if v is not None})
    movie = pattern if is_movie else None
    if not movie:
        for ext in (".mov", ".mp4"):
            cand = re.sub(r"[._]?#+", "", os.path.splitext(pattern)[0]) + ext
            if os.path.exists(cand):
                movie = cand
                break
    if upload_movie and movie and os.path.exists(movie):
        client.upload("Version", version["id"], "sg_uploaded_movie", movie)
    w.message("ShotGrid: published %s as Version %d%s" % (data["code"], version["id"], " with its movie" if movie else ""))
    return version


def notes(client, shot, limit=20):
    return client.find("Note", [["note_links", "in", [{"type": "Shot", "id": shot["id"]}]]],
                       ["subject", "content", "user", "created_at"], sort="-created_at", limit=limit)


def show_notes(client=None, settings=None, limit=5):
    """The shot's latest notes, printed and put in the ShotGrid sticky note."""
    w = _welder()
    s = settings or load_settings()
    client = client or Client.from_settings(s)
    comp = w.comp()
    shot = find_shot(client, comp.path, s.get("project_id"))
    found = notes(client, shot, limit)
    lines = ["ShotGrid: %s - %d latest note%s" % (shot["code"], len(found), "" if len(found) == 1 else "s")]
    for n in found:
        who = (n.get("user") or {}).get("name", "")
        when = (n.get("created_at") or "")[:10]
        lines.append("- %s %s%s: %s" % (when, who, (" / " + n["subject"]) if n.get("subject") else "",
                                        (n.get("content") or "").strip().replace("\n", " ")))
    text = "\n".join(lines)
    print(text)
    _note(comp, text)
    return found
