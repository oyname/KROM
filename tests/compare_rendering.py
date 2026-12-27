"""Compare synchronized Room 2 captures and separate no-readback timing runs."""
import argparse
import csv
import json
from pathlib import Path

import numpy as np


def read(folder, name):
    with (folder / name).open() as f:
        rows = list(csv.DictReader(f))
    if len(rows) != 480:
        raise ValueError(f"{folder}: expected 480 frames")
    if any(int(r["frame"]) != i or int(r["render_frame"]) != int(rows[0]["render_frame"])+i
           or not int(r["gi"]) or not int(r["ssr"]) for i,r in enumerate(rows)):
        raise ValueError(f"{folder}: discontinuous frames or disabled effects")
    return rows


def compare(folders, timing):
    name = 'timing.csv' if timing else 'frames.csv'
    rows = [read(f, name) for f in folders]
    for run in rows:
        if "sim_frame" not in run[0] or any(int(r["sim_frame"]) != int(run[0]["sim_frame"]) + i
                                            for i, r in enumerate(run)):
            raise ValueError("Expected uninterrupted --fixed-60hz runs")
    if any(rows[0][0][k] != rows[1][0][k] for k in ("sim_frame", "warmup_frames")):
        raise ValueError("Simulation start or warmup differs. Repeat with warm shader caches.")
    for key in ('camera_x','cube_x'):
        if not np.allclose([float(r[key]) for r in rows[0]], [float(r[key]) for r in rows[1]], atol=1e-5, rtol=0):
            raise ValueError(f"Different paths: {key}")
    if not timing:
        frames = [np.memmap(f/'960x540.rgba', mode='r', dtype=np.uint8, shape=(480,540,960,4)) for f in folders]
    report = {}
    for start,phase in zip(range(0,480,120), ('rest','pan','stop','object')):
        if timing:
            report[phase] = []
            for run in rows:
                dt = np.diff([float(r['time_ms']) for r in run[start:start+120]])
                if np.any(dt <= 0):
                    raise ValueError("Check capture clock")
                report[phase].append(dict(fps=1000/float(dt.mean()), median_ms=float(np.median(dt)),
                                          p95_ms=float(np.percentile(dt,95))))
        else:
            changed = total = peak = 0
            first = None
            for i in range(start,start+120):
                d = np.abs(frames[0][i,:,:,:3].astype(np.int16)-frames[1][i,:,:,:3])
                if d.any():
                    if first is None:
                        first = i
                    changed += 1
                    total += int(d.sum())
                    peak = max(peak,int(d.max()))
            report[phase] = dict(changed=changed, first=first, peak=peak, mean_abs=total/(120*540*960*3))
    return report


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('folders', nargs=2, type=Path, help='Reference and candidate backend folders')
    parser.add_argument('--timing', action='store_true')
    args = parser.parse_args()
    print(json.dumps(compare(args.folders,args.timing),indent=2))
