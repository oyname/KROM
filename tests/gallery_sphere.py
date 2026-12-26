"""Reproduce the WebGallery sun-mask artifact in both desktop editors."""
import argparse
from contextlib import ExitStack
import json
from pathlib import Path
import shutil

import numpy as np

from capture_gallery import ROOT, record
from gallery_review import recording


def prepare(target):
    project = target / "WebGallery"
    source = ROOT / "projects/WebGallery"
    shutil.copytree(source / "Assets", project / "Assets")
    config = project / "krom-project.json"
    settings = json.loads((source / config.name).read_text(encoding="utf-8"))
    settings["settings"]["rendering"] = dict(contactShadowsEnabled=True, gtaoEnabled=True,
                                             ssrEnabled=True, giEnabled=False)
    config.write_text(json.dumps(settings), encoding="utf-8")
    scene = project / "Assets/Scenes/Gallery.json"
    data = json.loads(scene.read_text(encoding="utf-8"))
    entities = data["entities"]
    camera, = [e for e in entities if any(c.get("name") == "Camera" for c in e["components"])]
    parts = {c["type"]: c for c in camera["components"]}
    parts["CameraComponent"].update(fovYDeg=60, nearPlane=.05, farPlane=2000)
    # Editor pose (-5.02961, 3.19573, 10.7802), pitch -10, yaw -21.45.
    # Keep the driver's local X track and place its origin at the observed pose.
    parts["TransformComponent"].update(localPosition=[0, 2.4, 6],
        localRotation=[-.0856332793, -.1853871944, -.0162192779, .9787928609])
    index = max(e["entityIndex"] for e in entities) + 1
    parent = index * 256 + 1
    camera["components"].append(dict(type="ParentComponent", parentId=parent))
    entities.append(dict(entityId=parent, entityIndex=index, entityGeneration=1, components=[
        dict(type="NameComponent", name="Camera Offset"),
        dict(type="GuidComponent", guid="23a5c1f2-8d75-4af6-b707-e271396953d6"),
        dict(type="ActiveComponent", active=True),
        dict(type="TransformComponent", localPosition=[-5.02961, .79573, 4.7802],
             localRotation=[0, 0, 0, 1], localScale=[1, 1, 1], inheritParentScale=True)]))
    data["entityCount"] = len(entities)
    scene.write_text(json.dumps(data), encoding="utf-8")
    return config


def check(target):
    samples = np.empty((480, 11, 21), dtype=np.int16)
    with ExitStack() as stack:
        stream = recording(stack, target)
        for sample in samples:
            frame = np.frombuffer(stream.read(540*960*4), np.uint8).reshape(540, 960, 4)
            # Track the right edge of the turquoise sphere as the camera moves.
            row = frame[276, 340:475, :3].astype(int)
            edge = np.flatnonzero((row[:, 1] - row[:, 0] > 20) & (row[:, 2] > row[:, 0]))
            if not len(edge):
                raise ValueError(f"{target}: missing matte sphere")
            x = 340 + edge[-1] - 43
            sample[:] = frame[247:258, x-14:x+7, 1]
    minimum = samples.min()
    step = np.abs(np.diff(samples, axis=0)).max()
    print(target, "minimum green", minimum, "largest step", step)
    if minimum < 150 or step > 8:
        raise ValueError(f"{target}: dark spots or unstable sun shadow")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("folder", type=Path)
    parser.add_argument("--bin", type=Path, default=ROOT / "out/desktop/bin")
    parser.add_argument("--check-only", action="store_true", help="Check one existing 480-frame capture")
    args = parser.parse_args()
    if args.check_only:
        check(args.folder)
    else:
        for api in ("vulkan", "dx11"):
            output = args.folder.resolve() / api
            output.mkdir(parents=True)
            record(args.bin.resolve(), output, api, prepare(output), 3, False, False)
            check(output)
