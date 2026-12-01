"""Check that two stress runs in an artist's folder own only their generated files."""
import subprocess
import sys
import tempfile
from pathlib import Path


def main(cli):
    with tempfile.TemporaryDirectory() as scratch:
        parent = Path(scratch)
        artist_files = ["plates/plate.exr", "renders/final.exr", "stress.weld", "stress-report.txt"]
        for name in artist_files:
            path = parent / name
            path.parent.mkdir(exist_ok=True)
            path.write_bytes(b"existing artist file")

        for run in range(2):
            subprocess.run([cli, "stress", "--dir", str(parent), "--size", "64x64", "--frames", "1",
                            "--layers", "1", "--depth", "1", "--viewer-renders", "1"], check=True)
            assert len(list(parent.glob("*/stress-report.txt"))) == run + 1
        for name in artist_files:
            assert (parent / name).read_bytes() == b"existing artist file"
        for report in parent.glob("*/stress-report.txt"):
            assert "RESULT: PASSED" in report.read_text()
            assert not (report.parent / "plates").exists()
            assert not (report.parent / "renders").exists()


if __name__ == "__main__":
    main(sys.argv[1])
