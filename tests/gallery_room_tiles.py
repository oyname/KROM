"""Find local Room 2 brightness jumps that a broad surface average can miss."""
import argparse
from contextlib import ExitStack
from pathlib import Path

import numpy as np

from gallery_review import recording


# Fixed screen coordinates are valid only after the GalleryPath camera stops.
# Leave out the moving cube, its direct shadow, the door and the sunlit floor.
REGIONS = {"wall": (96, 64, 528, 224), "floor": (320, 400, 320, 128)}
TILE = 16


def measure(folder):
    values = {name: [] for name in REGIONS}
    with ExitStack() as stack:
        stream = recording(stack, folder)
        stride = 540 * 960 * 4
        stream.seek(359 * stride)
        for _ in range(359, 480):
            image = np.frombuffer(stream.read(stride), dtype=np.uint8).reshape(540, 960, 4)
            for name, (x, y, width, height) in REGIONS.items():
                region = image[y:y+height, x:x+width, :3]
                tiles = region.reshape(height//TILE, TILE, width//TILE, TILE, 3)
                values[name].append(tiles.mean(axis=(1, 3, 4)))
    result = {}
    for name, series in values.items():
        delta = np.abs(np.diff(series, axis=0))
        frame, row, col = map(int, np.unravel_index(delta.argmax(), delta.shape))
        x, y = REGIONS[name][:2]
        stat = dict(peak=float(delta.max()), p99=float(np.percentile(delta, 99)),
                    frame=frame+360, x=x+TILE*col, y=y+TILE*row)
        result[name] = stat
        print(f"{folder} {name}  p99 {stat['p99']:.3f}  max {stat['peak']:.3f}  "
              f"frame {stat['frame']}  tile ({stat['x']}, {stat['y']})")
    return result


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("folders", type=Path, nargs="+")
    parser.add_argument("--limit", type=float, help="Fail above this mean step in 8-bit RGB levels")
    args = parser.parse_args()
    peak = max(stat["peak"] for folder in args.folders for stat in measure(folder).values())
    if args.limit is not None and peak > args.limit:
        raise SystemExit(f"Room 2 peak {peak:.3f} exceeds {args.limit}")
