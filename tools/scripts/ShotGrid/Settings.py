# Opens shotgrid.json (making an empty one the first time): your site, and the script name and
# key your ShotGrid admin makes under Admin > Scripts.
import os
import subprocess
import sys
import welder_shotgrid as sg

path = sg.write_settings_template()
print("ShotGrid settings: %s" % path)
try:
    if sys.platform == "win32":
        os.startfile(path)  # noqa: (Windows only)
    elif sys.platform == "darwin":
        subprocess.Popen(["open", path])
    else:
        subprocess.Popen(["xdg-open", path])
except Exception as e:
    print("open it in a text editor: %s (%s)" % (path, e))
