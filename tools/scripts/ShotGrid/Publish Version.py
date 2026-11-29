# Publishes the selected Write nodes (or every Write, when none is selected) as Versions of this
# comp's shot, with their movie when there is one. The Version's description is the text of a
# sticky note called "PublishNote" if the comp has one.
import welder
import welder_shotgrid as sg

comp = welder.comp()
try:
    selected = welder.selected()
except Exception:  # (no editor: on the command line)
    selected = []
writes = [n for n in selected if n.type == "Write"] or comp.nodes(type="Write")
note = comp["PublishNote"]["label"].value if "PublishNote" in comp else ""
if not writes:
    print("ShotGrid: there's no Write node to publish")
for w in writes:
    try:
        v = sg.publish_version(w, note)
        print("Published %s as Version %d" % (w.name, v["id"]))
    except sg.ShotGridError as e:
        print("ShotGrid (%s): %s" % (w.name, e))
