"""Summarize unsmoothed GPU timings from --timing-only with KROM_PERF_GPU_PASSES=1."""
import argparse
import csv
import json
import math
import statistics
from collections import defaultdict
from pathlib import Path


def summarize(folder):
    frames = defaultdict(dict)
    with (folder / "gpu.tsv").open() as stream:
        for row in csv.DictReader(stream, delimiter="\t"):
            frame = frames[int(row["gpu_frame"])]
            name = row["pass"]
            ms = float(row["ms"])
            if name in frame or not math.isfinite(ms) or ms < 0:
                raise ValueError(f"{folder}: invalid or duplicate GPU sample {row}")
            frame[name] = ms
    if not frames:
        raise ValueError(f"{folder}: no GPU timestamps")
    samples = defaultdict(list)
    for frame in frames.values():
        for name, value in frame.items():
            samples[name].append(value)
        # Sum pass times within each frame before taking percentiles. Detailed
        # RC timestamps are children of the main pass, including the paired work.
        if "RadianceCascades" in frame:
            samples["Surface cache + radiance cascades"].append(sum(
                ms for name, ms in frame.items()
                if "." not in name and name.startswith(("SurfaceCache", "RadianceCascades"))))
        # Child timestamps (.List, .Rays) are already included in SsrTrace.
        group = ("SsrTrace", "SsrFilter", "SsrComposite")
        if all(name in frame for name in group):
            samples["SSR trace + filter + composite"].append(sum(frame[name] for name in group))
    return {name: dict(count=len(seq), median_ms=statistics.median(seq),
                       p95_ms=sorted(seq)[math.ceil(.95 * len(seq)) - 1])
            for name, seq in samples.items()}


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("folders", type=Path, nargs="+")
    args = parser.parse_args()
    print(json.dumps({str(f): summarize(f) for f in args.folders}, indent=2))
