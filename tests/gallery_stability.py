"""Measure consecutive WebGallery frames. Needs NumPy. Metrics are in 8-bit RGB levels."""
import argparse
import csv
import json
import zipfile
from contextlib import ExitStack
from pathlib import Path

import numpy as np


def regions():
    # World-space points on Gallery.json planes. Follow the same points across the pan.
    for label, x, y, z in [
        ("wall", np.linspace(-3, 3, 120), np.linspace(3.0, 3.9, 40), -3),
        ("floor", np.linspace(-2, 2, 100), 0, np.linspace(2.0, 2.45, 28)),
        ("wall_shadow", np.linspace(-3.23, -3.04, 18), 0, np.linspace(.63, 1.3, 36)),
        ("reflection", np.linspace(1.25, 2.25, 40), 0, np.linspace(0.9, 1.8, 40)),
        ("post_base", np.linspace(.1, .6, 32), 0, np.linspace(-1.6, -1.1, 25)),
    ]:
        xx, yy, zz = np.meshgrid(x, y, z)
        tilt = np.deg2rad(12)
        depth = np.cos(tilt)*(6-zz) + np.sin(tilt)*(2.4-yy)
        scale = (270 / np.tan(np.deg2rad(25))) / depth
        yield label, xx, scale, 270 - scale*(np.cos(tilt)*(yy-2.4) + np.sin(tilt)*(6-zz))


def sample(image, x, y):
    u, v = np.floor(x-.5).astype(int), np.floor(y-.5).astype(int)
    if u.min() < 0 or v.min() < 0 or u.max() >= 959 or v.max() >= 539:
        raise ValueError("Gallery patch outside viewport")
    a, b = (x-.5-u)[..., None], (y-.5-v)[..., None]
    return ((1-b)*((1-a)*image[v, u] + a*image[v, u+1])
            + b*((1-a)*image[v+1, u] + a*image[v+1, u+1]))


def room_regions(project):
    data = json.loads((project / "Assets/Scenes/Room 2.json").read_text(encoding="utf-8"))
    editor = data["editorCamera"]
    pitch, yaw = np.deg2rad([editor["pitchDeg"], editor["yawDeg"]])
    sp, sy = np.sin([pitch, yaw])
    cp, cy = np.cos([pitch, yaw])
    x0, y0, z0 = editor["position"]
    patches = [
        ("wall", np.linspace(2.4, 4.4, 75), np.linspace(.65, 2.50, 60), -10.50),
        ("floor", np.linspace(2.4, 3.8, 56), 0, np.linspace(-12.9, -11.8, 41)),
        ("ceiling", np.linspace(2.4, 4.3, 40), 3, np.linspace(-11.15, -10.85, 10)),
    ]

    def project(camera):
        for name, xx, yy, zz in patches:
            x, y, z = np.meshgrid(xx-x0-camera, yy-y0, zz-z0)
            scale = (270 / np.tan(np.pi/6)) / (-sy*cp*x + sp*y - cy*cp*z)
            yield name, 480 + scale*(cy*x-sy*z), 270 - scale*(sy*sp*x+cp*y+cy*sp*z)
    return project


def measure(folder, room=None):
    with (folder / "frames.csv").open() as stream:
        positions = [float(row["camera_x"]) for row in csv.DictReader(stream)]
    if len(positions) != 480:
        raise ValueError("Expected 480 frames")
    if room:
        # Editor logs local X under the offset parent. Web logs world X.
        positions = [x - positions[0] for x in positions]
        if any(abs(x - .005 * min(120, max(0, i-119))) > 1e-5 for i, x in enumerate(positions)):
            raise ValueError("Room camera did not follow GalleryPath")
    patches = list(regions())
    project = room_regions(room) if room else None
    previous = {}
    with ExitStack() as stack:
        raw = folder / "960x540.rgba"
        archive = folder / "960x540.rgba.zip"
        if raw.exists():
            frames = stack.enter_context(raw.open("rb"))
        elif archive.exists():
            compressed = stack.enter_context(zipfile.ZipFile(archive))
            frames = stack.enter_context(compressed.open(raw.name))
        else:
            from PIL import Image
            frames = None
        stream = stack.enter_context((folder / "stability.csv").open("w", newline=""))
        out = csv.writer(stream)
        out.writerow(["frame", "phase", "patch", "mean_rgb", "mean_abs_step", "max_abs_step"])
        for i, camera in enumerate(positions):
            if frames is None:
                with Image.open(folder / f"{i:03d}.png") as png:
                    if png.size != (960, 540):
                        raise ValueError(f"{folder}: unexpected screenshot resolution")
                    image = np.asarray(png.convert("RGB"))
            else:
                image = np.frombuffer(frames.read(540*960*4), np.uint8).reshape(540, 960, 4)[:, :, :3]
            coords = project(camera) if project else (
                (name, 480 + (x-camera)*scale, y) for name, x, scale, y in patches)
            for name, u, v in coords:
                pixels = sample(image, u, v)
                diff = np.abs(pixels - previous.get(name, pixels))
                out.writerow([i, i//120, name, pixels.mean(), diff.mean(), diff.max()])
                previous[name] = pixels


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--room", type=Path, help="Prepared Room 2 project with the reference editorCamera")
    parser.add_argument("folders", nargs="+", type=Path)
    args = parser.parse_args()
    for path in args.folders:
        measure(path, args.room)
