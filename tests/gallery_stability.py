"""Measure consecutive WebGallery frames. Needs NumPy. Metrics are in 8-bit RGB levels."""
import argparse
import csv
from pathlib import Path

import numpy as np


def regions():
    # World-space points on Gallery.json planes. Follow the same points across the pan.
    for label, x, y, z in [
        ("wall", np.linspace(-3, 3, 120), np.linspace(3.0, 3.9, 40), -3),
        ("floor", np.linspace(-2, 2, 100), 0, np.linspace(2.0, 2.45, 28)),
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


def measure(folder):
    frames = None
    if (folder / "960x540.rgba").exists():
        frames = np.memmap(folder / "960x540.rgba", dtype=np.uint8, mode="r",
                           shape=(480, 540, 960, 4))
    else:
        from PIL import Image
    with (folder / "frames.csv").open() as stream:
        positions = [float(row["camera_x"]) for row in csv.DictReader(stream)]
    if len(positions) != 480:
        raise ValueError("Expected 480 frames")
    patches = list(regions())
    previous = {}
    with (folder / "stability.csv").open("w", newline="") as stream:
        out = csv.writer(stream)
        out.writerow(["frame", "phase", "patch", "mean_rgb", "mean_abs_step", "max_abs_step"])
        for i, camera in enumerate(positions):
            if frames is None:
                with Image.open(folder / f"{i:03d}.png") as png:
                    if png.size != (960, 540):
                        raise ValueError(f"{folder}: unexpected screenshot resolution")
                    image = np.asarray(png.convert("RGB"))
            else:
                image = frames[i, :, :, :3]
            for name, x, scale, y in patches:
                pixels = sample(image, 480 + (x-camera)*scale, y)
                diff = np.abs(pixels - previous.get(name, pixels))
                out.writerow([i, i//120, name, pixels.mean(), diff.mean(), diff.max()])
                previous[name] = pixels


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("folders", nargs="+", type=Path)
    for path in parser.parse_args().folders:
        measure(path)
