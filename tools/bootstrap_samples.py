"""Recreate synthetic CI samples in a fresh source checkout. Never read field data."""
import hashlib
from pathlib import Path
import shutil
from tempfile import TemporaryDirectory

import imagecodecs as ic
import numpy as np
from PIL import Image

import compact
import generate_fixtures as ros
from slambin import encode11 as encode, fixture  # retain the legacy compatibility corpus

ROOT = Path(__file__).resolve().parents[1]


def generate(root):
    samples, sdk = root / "fixtures", root / "sdk/fixtures"
    ros.make(samples)
    ros.verify(samples)
    sdk.mkdir(parents=True)
    raw = fixture(samples / "trial_db3")
    archive = list(compact.make(raw, 0, 3))
    cases = {"reference": raw, "reference_clip": fixture(samples / "trial_db3", True),
             "reference_archive": archive, "reference_compact": list(compact.make(raw, 2, 3))}
    for name, streams in cases.items():
        p = samples / (name + ".sbin")
        p.write_bytes(encode(streams))
        shutil.copyfile(p, sdk / p.name)
    shutil.copyfile(samples / "imu_expected.bin", sdk / "imu_expected.bin")

    # RGB test chart, with the same dimensions as the standalone SDK benchmark.
    y, x = np.ogrid[:703, :1250]
    chart = np.stack(np.broadcast_arrays(x % 256, y % 256, (x ^ y) % 256), axis=-1)
    photo = samples / "tunnel_demo.jpg"
    Image.fromarray(chart.astype(np.uint8)).save(photo, quality=92)
    jpeg = photo.read_bytes()
    with Image.open(photo) as im:
        pixels = np.asarray(im)
    jxl = samples / "jxl"
    jxl.mkdir()
    restored = ic.jpegxl_encode_jpeg(jpeg, numthreads=1)
    (jxl / "d0.jxl").write_bytes(restored)
    for d in (1, 2, 3):
        (jxl / f"d{d}.jxl").write_bytes(
            ic.jpegxl_encode(pixels, lossless=False, distance=d, effort=5, numthreads=1))
    shutil.copyfile(jxl / "d2.jxl", sdk / "d2.jxl")

    def image(name, layout, payload, original=None):
        row = raw[2][3][0]
        meta = dict(raw[2][2], layout=layout)
        if original:
            meta["original_layout"] = original
        return name, 6 if original else 2, meta, [(*row[:-1], payload)]

    jpg = dict(codec="jpeg", format="jpeg", frame_id="cam")
    rev = dict(codec="jxl", width=1250, height=703, encoding="rgb8",
               frame_id="cam", distance=0, mode="jpeg_restore")
    png = (samples / f"frame_{ros.B}.png").read_bytes()
    cloud = (*raw[3][:3], [raw[3][3][0], archive[3][3][1]])
    mixed = [image("jpeg", jpg, jpeg), image("rev", rev, restored, jpg),
             image("png", dict(codec="png", format="png"), png), cloud]
    (sdk / "mixed.sbin").write_bytes(encode(mixed))


def main():
    paths = ("fixtures", "sdk/fixtures")
    for name in (*paths, "SHA256SUMS"):
        if (ROOT / name).exists():
            raise FileExistsError(f"{name} already exists. Use a fresh checkout.")
    with TemporaryDirectory(dir=ROOT) as tmp:
        generate(Path(tmp))
        for name in paths:
            shutil.copytree(Path(tmp) / name, ROOT / name)
    # This local manifest covers regenerated files, not the offline distribution.
    with (ROOT / "SHA256SUMS").open("x", encoding="utf-8", newline="\n") as out:
        for name in (*paths, "examples", "contracts"):
            for p in sorted((ROOT / name).rglob("*")):
                if p.is_file():
                    digest = hashlib.sha256(p.read_bytes()).hexdigest()
                    out.write(f"{digest}  {p.relative_to(ROOT).as_posix()}\n")


if __name__ == "__main__":
    main()
