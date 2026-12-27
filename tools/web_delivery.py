"""Per-scene Emscripten data packages and static hosting validation."""
import hashlib
import json
from pathlib import Path
import tempfile
import zipfile

from web_assets import sha


def verify_part(path, entries, files):
    expected = {"/project/"+rel.as_posix(): source for rel, source in files.items()}
    cursor = 0
    with path.open("rb") as stream:
        for entry in sorted(entries, key=lambda e: e["start"]):
            source = expected.pop(entry["filename"])
            if entry["start"] != cursor or entry["end"] != cursor+source.stat().st_size:
                raise ValueError(f"Incorrect package index for {source}")
            with source.open("rb") as src:
                while data := src.read(1048576):
                    if data != stream.read(len(data)):
                        raise ValueError(f"Asset changed during export: {source}")
            cursor = entry["end"]
        if expected or stream.read(1):
            raise ValueError(f"Incomplete package: {path}")
    return dict(url=path.name, bytes=cursor, sha256=sha(path), files=entries)


def scene_packages(folder, files, report, profile, split, package, eager=False):
    order = report["sceneOrder"]
    graph = report["assets"]
    uses = {Path("Assets")/name: record["scenes"] for name, record in graph.items()}
    uses[Path("krom-project.json")] = order
    for name in order:
        scene = Path("Assets/Scenes")/(name+".json")
        config = json.loads(files[scene].read_text(encoding="utf-8-sig"))
        env = (config.get("environment") or {}).get("texturePath", "")
        if env.startswith("/project/ibl/"):
            ibl = Path(env.removeprefix("/project/"))
            group = uses.setdefault(ibl, [])
            if name not in group:
                group.append(name)
            record = graph[scene.relative_to("Assets").as_posix()]
            if env not in record["dependencies"]:
                record["dependencies"].append(env)
            record["variants"] = ["baked-ibl-reference"]
            record["exportBytes"] = files[scene].stat().st_size
    # Alternative encodings share the logical filename, never a download group.
    variants = {Path("Assets")/key:Path("Assets")/entry["dependencies"][0]
                for key,entry in graph.items() if entry.get("gpuBytes")}
    originals = set(variants.values())
    groups = {}
    for rel, source in files.items():
        owners = tuple(order if eager else uses[rel])
        if not owners:
            raise ValueError(f"Missing package owners: {rel}")
        mode = "bc" if rel in variants else "original" if rel in originals else "shared"
        groups.setdefault((owners,mode), {})[rel] = source
    index = {name: [] for name in order}
    packages = []
    for (owners,mode), group in sorted(groups.items()):
        group_id = "g-"+hashlib.sha256(json.dumps(owners).encode()).hexdigest()[:20]
        if mode!="shared":
            group_id+="-"+mode
        for i, part in enumerate(split(group)):
            deps = {d: graph[d]["sha256"] for key in part if key.parts[0] == "Assets"
                    for d in graph[key.relative_to("Assets").as_posix()]["dependencies"] if d in graph}
            signature = json.dumps([profile, deps, sha(Path(__file__))], sort_keys=True)
            version = hashlib.sha256(signature.encode()).hexdigest()
            logical = {variants.get(key,key):path for key,path in part.items()}
            item = package(f"{group_id}-{i}", logical, folder, deferred=True, profile=version)
            if mode!="shared":
                item["mode"]=mode
            for owner in owners:
                index[owner].append(len(packages))
            packages.append(item)
            for key, source in part.items():
                if key.parts[0] == "Assets":
                    record = graph[key.relative_to("Assets").as_posix()]
                else:
                    size = source.stat().st_size
                    record = dict(sha256=sha(source), sourceBytes=size, exportBytes=size,
                                  scenes=list(owners), role="environment" if key.parts[0]=="ibl" else "project",
                                  dependencies=[], variants=["generated"], reasons=[], group=group_id)
                    graph["/project/"+key.as_posix()] = record
                if sha(source) != record["sha256"] and record["variants"] == ["original"]:
                    raise ValueError(f"Asset changed during export: {source}")
                record["package"] = item["url"]
    plan = dict(start=order[0], scenes=index, packages=packages, gpu=bool(variants))
    report["packages"] = packages
    return plan


def validate_hosting(folder):
    if not (folder/"index.html").is_file():
        raise ValueError("Missing index.html at upload root")
    paths = sorted(p for p in folder.rglob("*") if p.is_file())
    if len(paths) > 1000:
        raise ValueError("Upload exceeds 1000 files")
    total = 0
    for p in paths:
        name = p.relative_to(folder).as_posix()
        if len(name) > 240 or p.resolve() != p.absolute():
            raise ValueError(f"Invalid upload path: {name}")
        size = p.stat().st_size
        if size > 200_000_000:
            raise ValueError(f"Upload file exceeds 200 MB: {name}")
        total += size
    if total > 500_000_000:
        raise ValueError("Unpacked upload exceeds 500 MB")
    return paths


def upload_zip(folder):
    paths = validate_hosting(folder)
    with tempfile.TemporaryDirectory(dir=folder.parent) as tmp:
        path = Path(tmp)/"Web.zip"
        with zipfile.ZipFile(path, "w", zipfile.ZIP_DEFLATED) as archive:
            for source in paths:
                archive.write(source, source.relative_to(folder).as_posix())
        with zipfile.ZipFile(path) as archive:
            if archive.testzip() is not None:
                raise ValueError("Corrupt upload ZIP")
        path.replace(folder.with_suffix(".zip"))
