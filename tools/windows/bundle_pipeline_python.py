"""Stage a relocatable Windows Python with the pipeline packages for Build Welder.bat."""
import argparse
import hashlib
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import urllib.request
import zipfile


PYTHON_VERSION = "3.13.17"
PYTHON_ARCHIVE = f"python-{PYTHON_VERSION}-embed-amd64.zip"
PYTHON_URL = f"https://www.python.org/ftp/python/{PYTHON_VERSION}/{PYTHON_ARCHIVE}"
PYTHON_SHA256 = "9e35319bffedab8b36ad44d8f377cb4f1733bcec257a0b6d04d94f01486ddb38"
REQUIREMENTS = Path(__file__).with_name("pipeline-python-windows.txt")
MARKER = ".welder-pipeline-python"


def verify(runtime):
    env = dict(os.environ, QT_QPA_PLATFORM="offscreen")
    subprocess.run(
        [str(runtime / "python.exe"), "-B", "-c",
         "import requests, PySide6; from PySide6.QtWidgets import QApplication, QWidget; "
         "app = QApplication([]); widget = QWidget(); "
         "print('Pipeline Python: requests', requests.__version__, 'PySide6', PySide6.__version__)"],
        env=env, check=True,
    )


def install(runtime, work):
    archive = work / PYTHON_ARCHIVE
    print(f"Downloading embedded Python {PYTHON_VERSION} for Windows x64", flush=True)
    with urllib.request.urlopen(PYTHON_URL, timeout=60) as response, archive.open("wb") as out:
        shutil.copyfileobj(response, out)
    if hashlib.sha256(archive.read_bytes()).hexdigest() != PYTHON_SHA256:
        raise ValueError("Embedded Python archive SHA-256 does not match python.org.")
    with zipfile.ZipFile(archive) as source:
        source.extractall(runtime)

    packages = runtime / "Lib" / "site-packages"
    subprocess.run(
        [sys.executable, "-m", "pip", "install", "--disable-pip-version-check", "--no-compile",
         "--only-binary=:all:", "--platform", "win_amd64", "--implementation", "cp",
         "--python-version", "3.13", "--abi", "cp313", "--target", str(packages),
         "-r", str(REQUIREMENTS)],
        check=True,
    )
    pth = runtime / "python313._pth"
    # Embeddable Python ignores PYTHONPATH, including the CLI's tools path.
    paths = "\nLib\\site-packages\n..\\tools\\python\n"
    pth.write_text(pth.read_text(encoding="utf-8") + paths, encoding="utf-8")


def stage(destination, stamp, source=None):
    marker = destination / MARKER
    if destination.exists() and not marker.is_file():
        raise FileExistsError(f"Move the existing Python folder before bundling: {destination}")
    if marker.is_file() and marker.read_text(encoding="ascii") == stamp:
        try:
            verify(destination)
            return
        except (OSError, subprocess.CalledProcessError):
            print(f"Refreshing incomplete Python runtime at {destination}", flush=True)

    destination.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(prefix=".welder-python-", dir=destination.parent) as temporary:
        work = Path(temporary)
        candidate = work / "runtime"
        if source is None:
            install(candidate, work)
        else:
            shutil.copytree(source, candidate)
        verify(candidate)
        (candidate / MARKER).write_text(stamp, encoding="ascii")
        # Keep the current runtime available if switching directories fails.
        previous = work / "previous"
        if destination.exists():
            destination.rename(previous)
        try:
            candidate.rename(destination)
        except OSError:
            if previous.exists():
                previous.rename(destination)
            raise


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("build_dir", type=Path)
    parser.add_argument("package_dir", type=Path)
    args = parser.parse_args()
    stamp = hashlib.sha256(Path(__file__).read_bytes() + REQUIREMENTS.read_bytes()).hexdigest()
    build_runtime = args.build_dir.resolve() / "python"
    package_runtime = args.package_dir.resolve() / "python"
    stage(build_runtime, stamp)
    if package_runtime != build_runtime:
        stage(package_runtime, stamp, source=build_runtime)


if __name__ == "__main__":
    main()
