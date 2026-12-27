"""Independent top-mip comparison of exported BC data using Pillow's BCN decoder.

Requires NumPy and Pillow. Use a loose desktop GPU export or its encoder cache.
Images are read-only. Report errors in 8-bit channel values and degrees.
"""
import argparse
import json
from pathlib import Path
import sys
import numpy as np
from PIL import Image

sys.path.insert(0,str(Path(__file__).resolve().parents[1]/"tools"))
import gpu_textures


def summarize(values):
    return dict(mean=float(values.mean()),p95=float(np.percentile(values,95)),maximum=float(values.max()))


def compare(original, product, role, samples=65536):
    info=gpu_textures.inspect(product,role)
    width,height=info["width"],info["height"]
    normal=role=="normal"
    with product.open("rb") as stream:
        stream.seek(gpu_textures.HEADER.size)
        data=stream.read(((width+3)//4)*((height+3)//4)*16)
    decoded=Image.frombytes("RGB" if normal else "RGBA",(width,height),data,
                            "bcn",(5,"BC5") if normal else (7,"BC7"))
    # Uniform deterministic sampling over the unpadded image. Avoid a regular
    # grid that could repeatedly hit a single location in each compression block.
    indices=np.random.default_rng(42).choice(width*height,min(samples,width*height),replace=False)
    y,x=indices//width,indices%width
    with Image.open(original) as source:
        if source.size!=decoded.size:
            raise ValueError(f"Image dimensions changed: {original}")
        ref=np.asarray(source.convert("RGBA"))[y,x].astype(np.float32)
    bc=np.asarray(decoded)[y,x].astype(np.float32)
    result=dict(samples=len(indices),format=info["format"])
    if normal:
        xy=bc[:,:2]/127.5-1
        z=np.sqrt(np.clip(1-np.sum(xy*xy,axis=1),0,1))
        actual=np.column_stack((xy,z))
        expected=ref[:,:3]/127.5-1
        for array in (expected,actual):
            array/=np.maximum(1e-8,np.linalg.norm(array,axis=1,keepdims=True))
        result["angularErrorDegrees"]=summarize(np.degrees(np.arccos(
            np.clip(np.sum(actual*expected,axis=1),-1,1))))
    else:
        result["absoluteRgbError"]=summarize(np.abs(ref[:,:3]-bc[:,:3]))
        result["absoluteAlphaError"]=summarize(np.abs(ref[:,3]-bc[:,3]))
    return result


def main():
    parser=argparse.ArgumentParser(description=__doc__)
    parser.add_argument("project",type=Path)
    parser.add_argument("stage",type=Path)
    parser.add_argument("--cache",type=Path)
    args=parser.parse_args()
    config=json.loads((args.project/"krom-project.json").read_text(encoding="utf-8-sig"))
    records=json.loads((args.stage/"asset-report.json").read_text(encoding="utf-8"))["assets"]
    results={}
    for path,entry in records.items():
        if not entry.get("gpuBytes"):
            continue
        key=entry["dependencies"][0]
        original=args.project/config.get("assetRoot","Assets")/key
        product=args.stage/"Content"/path
        if not product.is_file() and args.cache:
            product=args.cache/(entry["cacheKey"]+".kbc")
        if gpu_textures.sha(original)!=records[key]["sha256"] or gpu_textures.sha(product)!=entry["sha256"]:
            raise ValueError(f"Export or source changed: {path}")
        results[path]=compare(original,product,entry["role"])
    if not results:
        raise ValueError("No GPU textures in report")
    print(json.dumps(results,indent=2))


if __name__=="__main__":
    main()
