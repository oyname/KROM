"""Repeat desktop launches in disposable export copies and publish raw samples plus percentiles."""
import argparse
import hashlib
import json
import math
import os
from pathlib import Path
import shutil
import statistics
import subprocess
import tempfile


def stats(values):
    if not values:
        return None
    return dict(count=len(values), median=statistics.median(values),
                p95=sorted(values)[math.ceil(.95*len(values))-1])


def summarize(samples):
    summary = {}
    for cache in ("cold","warm"):
        runs = [r for r in samples if r["cache"] == cache]
        if not runs:
            continue
        row = dict(firstFrameMs=stats([r["loadMs"][0] for r in runs]),
                   switchMs=stats([ms for r in runs for ms in r["loadMs"][1:]]))
        for key in ("readMs", "frameMs", "shaderReadyMs"):
            row[key] = stats([x for r in runs for x in r.get(key,[])])
        for key in ("decodeCpuMs", "textureUploadBytes", "peakTexturePayloadBytes", "peakWorkingSetBytes",
                    "sampledLocalVideoBytes", "httpFirstBytes", "httpTotalBytes"):
            row[key] = stats([r[key] for r in runs if r.get(key) is not None])
        summary[cache] = row
    return summary


def digest(path):
    with path.open("rb") as f:
        return hashlib.file_digest(f,"sha256").hexdigest()


def measure(args):
    exe = args.exe.resolve()
    folder = exe.parent
    project = folder/"krom-project.json"
    config = json.loads(project.read_text(encoding="utf-8-sig"))
    if config.get("assetRoot") != "Content" or len(config["sceneOrder"]) < 2:
        raise ValueError("Use an isolated exported game with at least two scenes")
    if args.output.resolve().is_relative_to(folder):
        raise ValueError("Choose output outside the export")
    args.output.parent.mkdir(exist_ok=True,parents=True)
    report = folder/"asset-report.json"
    data = dict(profile=args.profile, device=args.device, driver=args.driver, commit=args.commit,
                sceneOrder=config["sceneOrder"], exeHash=digest(exe), projectHash=digest(project),
                exportMs=json.loads(report.read_text())["exportMs"] if report.is_file() else None,
                assetHashes={p.relative_to(folder).as_posix():digest(p)
                             for p in (folder/"Content").rglob("*") if p.is_file()},
                samples=[])
    for run in range(args.runs):
        with tempfile.TemporaryDirectory(dir=args.output.parent) as tmp:
            game = Path(tmp).resolve()/"game"
            shutil.copytree(folder,game,ignore=shutil.ignore_patterns(
                "shader-bin","shader_artifacts",".krom","*.log","asset-measurements.json"))
            for name in ("local","roaming"):
                (game/name).mkdir(exist_ok=True)
            for cache in ("cold","warm"):
                metrics = game/"asset-measurements.json"
                metrics.unlink(missing_ok=True)
                env = dict(os.environ,LOCALAPPDATA=str(game/"local"),APPDATA=str(game/"roaming"))
                subprocess.run([game/exe.name, game/"krom-project.json","--asset-benchmark"],
                               cwd=game,env=env,check=True,timeout=1800)
                sample = json.loads(metrics.read_text())
                if len(sample["loadMs"])!=11 or len(sample["frameMs"])!=1320:
                    raise ValueError("Incomplete benchmark")
                data["samples"].append(dict(run=run,cache=cache,**sample))
                data["summary"] = summarize(data["samples"])
                staged = args.output.with_name(args.output.name+".tmp")
                staged.write_text(json.dumps(data,indent=2))
                staged.replace(args.output)
                print(cache,run+1,sample["loadMs"][0],flush=True)


if __name__ == "__main__":
    import sys
    if len(sys.argv)==3 and sys.argv[1]=="--summarize":
        data = json.loads(Path(sys.argv[2]).read_text())
        print(json.dumps(summarize(data["samples"]), indent=2))
        sys.exit()
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("exe",type=Path)
    parser.add_argument("output",type=Path)
    parser.add_argument("--runs",type=int,default=5)
    for field in ("profile","device","driver","commit"):
        parser.add_argument("--"+field,required=True)
    measure(parser.parse_args())
