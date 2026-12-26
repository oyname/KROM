"""Report timing for the unrecorded replay and visual stability for the raw Room 2 sequence."""
import argparse
import csv
import json
from pathlib import Path

import numpy as np

from gallery_stability import measure
from gallery_room_tiles import measure as measure_tiles


def analyze(folder, room, refs, without_far=None):
    timing=np.genfromtxt(folder/"motion.csv",delimiter=",",names=True)
    capture=np.genfromtxt(folder/"frames.csv",delimiter=",",names=True)
    for data in (timing,capture):
        if not (np.array_equal(data["frame"],np.arange(480)) and np.all(np.diff(data["submitted"])==1)):
            raise ValueError(f"{folder}: dropped or repeated frame")
    if not np.allclose(timing["camera_x"],capture["camera_x"],rtol=0,atol=.00001):
        raise ValueError(f"{folder}: different paths")
    measure(folder,room)
    with (folder/"stability.csv").open() as stream:
        samples=list(csv.DictReader(stream))
    report={}
    for i,phase in enumerate(("rest","pan","stop","object")):
        span=timing[120*i:120*(i+1)]
        m=span["ms"]
        stats={"median_ms":np.median(m),"mean_ms":m.mean(),"p95_ms":np.percentile(m,95),"p99_ms":np.percentile(m,99)}
        for field in ("buffers","allocated","uploaded","groups","compute"):
            stats[field]=span[field].mean()
        for patch in ("wall","floor","ceiling"):
            values=[row for row in samples if row["patch"]==patch and int(row["phase"])==i]
            stats[patch]=dict(mean=float(values[-1]["mean_rgb"]),
                              step=max(float(v["mean_abs_step"]) for v in values))
        report[phase]=stats
        print(phase,*np.round([stats[k] for k in ("median_ms","mean_ms","p95_ms","uploaded","compute")],2),
              *(f"{stats[k]['mean']:.2f}/{stats[k]['step']:.3f}" for k in ("wall","floor","ceiling")))
    def frames(path):
        # Include the fourth byte in the linear read, then omit alpha from
        # all image statistics. A complete run is about 1 GB per renderer.
        return np.memmap(path/"960x540.rgba","uint8","r",shape=(480,540,960,4))
    actual=frames(folder)
    if without_far:
        # A separate export differs only in settings.rendering.giFarShadows.
        # The ramp is beyond the cascade end. The front wall is inside it.
        off=np.fromfile(without_far/"960x540.rgba",dtype=np.uint8,count=540*960*4).reshape(540,960,4)
        on=actual[0]
        ramp=np.s_[206:214,706:714,:3]
        wall=np.s_[90:240,270:510,:3]
        report["far_shadow"]={"on":on[ramp].mean(),"off":off[ramp].mean()}
        if off[ramp].mean()-on[ramp].mean()<20 or not np.array_equal(off[wall],on[wall]):
            raise ValueError("Far shadow toggle lost its effect or changed the near wall")
    for surface, tiles in measure_tiles(folder).items():
        report["object"][surface]["tiles"]=tiles
    for ref in refs:
        reference=frames(ref)
        errors=[]
        for i in range(480):
            d=np.abs(actual[i].astype(np.int16)-reference[i])[:,:,:3]
            bins=np.bincount(d.ravel(),minlength=256)
            errors.append(dict(frame=i,mae=np.dot(bins,np.arange(256))/d.size,
                               p95=int(np.searchsorted(bins.cumsum(),.95*d.size))))
        report[str(ref)]=errors
        mae=np.array([r["mae"] for r in errors]).reshape(4,120)
        print(ref,"MAE",np.round(mae.mean(axis=1),3),"overall",round(mae.mean(),3))
    (folder/"room-perf.json").write_text(json.dumps(report,indent=2)+"\n")


if __name__=="__main__":
    parser=argparse.ArgumentParser(description=__doc__)
    parser.add_argument("folder",type=Path)
    parser.add_argument("--room",type=Path,required=True)
    parser.add_argument("--references",type=Path,nargs="+",default=[])
    parser.add_argument("--without-far",type=Path,help="Capture with project giFarShadows disabled")
    args=parser.parse_args()
    analyze(args.folder,args.room,args.references,args.without_far)
