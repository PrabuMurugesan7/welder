# Finds this comp's shot in ShotGrid (from the comp's file name), sets the frame range and fps,
# and puts the shot's details in a ShotGrid sticky note in the node graph.
import welder_shotgrid as sg

try:
    shot = sg.load_shot()
    print("Loaded %s (shot %d)" % (shot["code"], shot["id"]))
except sg.ShotGridError as e:
    print("ShotGrid: %s" % e)
