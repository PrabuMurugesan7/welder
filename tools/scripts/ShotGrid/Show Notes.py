# The latest notes on this comp's shot, printed here and put in the ShotGrid sticky note.
import welder_shotgrid as sg

try:
    sg.show_notes()
except sg.ShotGridError as e:
    print("ShotGrid: %s" % e)
