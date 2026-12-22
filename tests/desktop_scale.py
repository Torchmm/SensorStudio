"""Offscreen workbench geometry and data checks at two Windows scale factors."""
import os
from pathlib import Path
import struct
import subprocess
import sys
import tempfile

sys.path.insert(0, str(Path("tools").resolve()))
from accept_product import compare


def run(exe, scale, width, height):
    env = dict(os.environ, QT_QPA_PLATFORM="offscreen", QT_SCALE_FACTOR=str(scale),
               STUDIO_TEST_SIZE=f"{width}x{height}")
    env.pop("STUDIO_TEST_ARCHIVE", None)
    with tempfile.TemporaryDirectory() as tmp:
        subprocess.run([exe, "--test", "fixtures/trial.bag", tmp], env=env,
                       timeout=60, check=True)
        expected = (round(width * scale), round(height * scale))
        for name in ("chooser", "import", "viewer", "analysis", "diagnostics", "conversion", "compare"):
            path = Path(tmp) / (name + ".png")
            with path.open("rb") as png:
                size = struct.unpack(">II", png.read(24)[16:24])
            assert size == expected, (name, size, expected)
        assert compare(Path(tmp) / "desktop.sbin", False, True) == 517
        print(f"PASS {scale}x {width}x{height}, seven views at {expected}, 517 records")


if __name__ == "__main__":
    run(sys.argv[1], 1.25, 1096, 616)
    run(sys.argv[1], 1.50, 960, 540)

