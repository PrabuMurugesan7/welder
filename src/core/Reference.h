// Referenced groups: a Group whose contents come from a shared, versioned .sgizmo file.
//
// A studio keeps a setup (a despill, a lens kit, a grade stack) in one place, e.g.
// //server/tools/Despill/Despill_v###.sgizmo. A Group with that file in its "reference file"
// knob and "latest" (or a version number) in "version" is reloaded from it whenever the comp is
// opened - in the editor, on the command line and on the farm alike - so every shot using it
// picks up a new version. The artist's values on the group's own knobs are kept across reloads;
// its contents are not (edit them, then Publish a new version, or Make Local to break the link).
// The comp keeps a copy of the contents too, so it still opens and renders when the file can't
// be reached; a warning says so.
//
// Files: the same JSON as a saved gizmo ({"strata_nodes": [...]}, the group first) plus
// "welder_reference": {"version": 3, "published": "...", "by": "..."}.
#pragma once

#include <string>
#include <vector>

#include "Comp.h"

namespace strata::refs {

// The file for `version` ("latest" or a number) of `pattern`. A pattern with a run of '#'
// (Despill_v###.sgizmo) is versioned: "latest" is the highest number on disk. A plain path is
// one file (its version is the one written in it). "" with err set when nothing matches.
std::string resolveFile(const std::string& pattern, const std::string& version, int* resolvedVersion, std::string* err);

// Every version number of a versioned pattern found on disk, lowest first.
std::vector<int> versionsOnDisk(const std::string& pattern);

// Replaces `group`'s contents with the file's (names made unique in this comp, expressions
// renamed with them). Keeps the group's own knob values and its connections. False (comp
// unchanged, err set) when the file can't be read.
bool reload(Comp& comp, Node* group, std::string* err);

// Reloads every linked group (ref_file set). Problems go to comp.warnings, and those groups keep
// the contents saved in the comp. Returns how many were reloaded.
int reloadAll(Comp& comp);

// Writes `group` as the next version of its reference file (version 1 when none exist yet; a
// plain path is overwritten with its version + 1). On success the group is linked to it and
// path / version say which file was written.
bool publish(Comp& comp, Node* group, std::string* path, int* version, std::string* err);

// Breaks the link: the contents stay as they are, the knobs that link it are cleared.
void makeLocal(Node* group);

// The members of a group (nested groups' members too).
std::vector<Node*> contents(const Comp& comp, const Node* group);

}  // namespace strata::refs
