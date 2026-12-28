"""Resolve data references for desktop and web games. No project-specific asset lists."""
import hashlib
import json
import os
from collections import defaultdict
import re
import struct
from pathlib import Path
from urllib.parse import unquote

# Only these formats can contain references. Never decode textures as text.
DESCRIPTORS = {".json", ".sprite", ".mat", ".material", ".kmat", ".prefab",
               ".animctrl", ".clips", ".anim", ".tilemap", ".tileset", ".kui",
               ".ui", ".gltf", ".glb", ".kclip", ".kanim", ".kscene", ".hlsl", ".hlsli"}


def references(path):
    if path.suffix.lower() not in DESCRIPTORS:
        return
    if path.suffix.lower() == ".glb":
        with path.open("rb") as stream:
            header = stream.read(20)
            if header[:4] != b"glTF" or header[16:] != b"JSON":
                return
            size = struct.unpack_from("<I", header, 12)[0]
            text = stream.read(min(size, path.stat().st_size)).decode("utf-8")
    else:
        text = path.read_text(encoding="utf-8-sig", errors="replace")
    try:
        model = json.loads(text)
    except ValueError:
        # Legacy materials: unquoted texture paths and quoted graph inputs.
        for line in text.splitlines():
            yield from re.findall(r'"([^"]+)"', line)
            if " " in line.strip():
                yield line.strip().split(None, 1)[-1]
        return

    def visit(value):
        if isinstance(value, dict):
            if value.get("type") == "ScriptList":
                for script in value.get("scripts", []):
                    yield ("script", script.get("class", ""))
            for entry in value.values():
                yield from visit(entry)
        elif isinstance(value, list):
            for entry in value:
                yield from visit(entry)
        elif isinstance(value, str):
            yield value

    yield from visit(model)


WEB = {".json", ".png", ".jpg", ".jpeg", ".bmp", ".tga", ".sprite",
       ".glb", ".gltf", ".bin", ".kmesh", ".kmat", ".material", ".prefab",
       ".kanim", ".kclip", ".ttf", ".otf", ".tilemap", ".tileset", ".ui",
       ".mat", ".anim", ".clips", ".animctrl", ".kui", ".wav", ".ogg", ".iblcache"}
SKIP = {".exe", ".dll", ".pdb", ".lib", ".obj", ".log", ".sav", ".cpp", ".cxx",
        ".h", ".hpp", ".pdb", ".pak", ".bat", ".cmd", ".ps1", ".py", ".wasm"}
ROLE = {ext: role for role, extensions in {
    "model": ".glb .gltf .kmesh", "image": ".png .jpeg .jpg .bmp .tga",
    "environment": ".hdr .iblcache .kprobe", "material": ".mat .material .kmat",
    "font": ".ttf .otf", "audio": ".wav .ogg", "ui": ".kui .ui",
    "animation": ".anim .animctrl .clips .kanim .kclip",
}.items() for ext in extensions.split()}


def sha(path):
    with path.open("rb") as f:
        digest = hashlib.sha256()
        for chunk in iter(lambda: f.read(1024 * 1024), b""):
            digest.update(chunk)
        return digest.hexdigest()


def selection(config, assets):
    def name(item):
        item = item.replace("\\", "/").split("/")[-1]
        return Path(item).stem if item.lower().endswith((".json", ".kscene")) else item
    excluded = [name(x) for x in config.get("buildExclude", [])]
    order = config.get("sceneOrder") or ([config["editorScene"]] if config.get("editorScene")
                                         else sorted(p.name for p in (assets/"Scenes").glob("*.json")))
    scenes = list(dict.fromkeys(name(x) for x in order if x and name(x) not in excluded))
    if not scenes:
        raise ValueError("No scenes selected for export")
    for item in scenes:
        if not (assets/"Scenes"/(item+".json")).is_file():
            raise ValueError(f"Missing scenes: {item}")
    return scenes, excluded


def inventory(project, config, web=False):
    """One graph per build. Propagate scene membership independently through cycles."""
    assets = (project/config.get("assetRoot", "Assets")).resolve()
    if not assets.is_relative_to(project) or assets == project:
        raise ValueError("Invalid asset root")
    scenes, excluded = selection(config, assets)
    candidates = {}
    for p in assets.rglob("*"):
        rel = p.relative_to(assets)
        ext = p.suffix.lower()
        if ext in SKIP or web and ext not in WEB or not p.is_file():
            continue
        if any(s.startswith(".") or s.lower() in {"scripts", "shader-bin", "logs", "saves"}
               for s in rel.parts) or not p.resolve().is_relative_to(assets):
            continue
        if rel.parts[0].lower() == "scenes" and ext in {".json", ".kscene"} and p.stem not in scenes:
            continue
        candidates[p] = rel.as_posix()
    sources = {p.resolve(): p.read_text(encoding="utf-8-sig", errors="replace")
               for d in (assets/"Scripts", project/"scripts") for p in d.rglob("*")
               if p.suffix.lower() in {".cpp", ".cxx", ".h", ".hpp"} and p.is_file()
               and p.resolve().is_relative_to(project)}
    roots = set()
    reasons = defaultdict(set)
    edges = {}
    used = defaultdict(set)
    warnings = set()

    def root(path, reason):
        if path in candidates:
            reasons[path].add(reason)
            roots.add(path)

    root(assets/"Environment/web.iblcache", "default")
    root(assets/"fonts/default.ttf", "default")
    extra = project/"web-assets.json"
    if extra.is_file():
        patterns = json.loads(extra.read_text(encoding="utf-8-sig"))
        if not isinstance(patterns, list):
            raise ValueError("web-assets.json must contain a list of asset patterns")
        for pattern in patterns:
            if (not isinstance(pattern, str) or not pattern or ":" in pattern or
                    pattern.startswith(("/", "\\")) or ".." in pattern.replace("\\", "/").split("/")):
                raise ValueError(f"Invalid asset pattern: {pattern}")
            for item in assets.glob(pattern):
                root(item, "web-assets.json")

    def dependencies(path):
        result = set()
        visited = set()

        def resolve(name, base):
            name = name.strip().replace("\\", "/").split("#", 1)[0].split("?", 1)[0]
            if not name or len(name) > 1024 or ":" in name or "\x00" in name:
                return
            name = name.removeprefix("/project/").removeprefix("Assets/")
            if Path(name).anchor or not Path(name).suffix:
                return
            for folder in dict.fromkeys((base, assets)):
                candidate = Path(os.path.normpath(folder/name))
                if candidate in candidates:
                    # A LoadScene destination is a separate root, not a dependency
                    # of the scene containing the trigger.
                    if candidate.parent == assets/"Scenes" and candidate.suffix.lower() in {".json",".kscene"}:
                        return
                    result.add(candidate)
                    return

        def source(src):
            src = src.resolve()
            if src in visited or src not in sources:
                return
            visited.add(src)
            text = sources[src]
            for literal in re.findall(r'"([^"\n]+)"', text):
                resolve(literal.replace("\\\\", "/"), assets)
            for header in re.findall(r'^\s*#\s*include\s*"([^"]+)"', text, re.M):
                for base in (src.parent, assets/"Scripts", project/"scripts", project):
                    source(base/header)
            for ext in (".h", ".hpp", ".cpp", ".cxx"):
                source(src.with_suffix(ext))
            # Unknown script inputs may be assembled dynamically. Limit the fallback
            # to the relevant resource class and the scenes using this script.
            text = re.sub(r"//[^\n]*|/\*.*?\*/", "", text, flags=re.S)
            text = re.sub(r'\bSetUiImage\s*\(\s*[^,\n]+,', 'SetUiImage(', text)
            for match in re.finditer(r'\b(PlayOneShotAt|PlayOneShot|PlaySound|SpawnEffect|SetUiImage|SetSpriteImage|SpawnPrefab|InstantiatePrefab|Load(?:Texture|Mesh|Model|Sprite|Material|Font|Asset|Prefab|Audio|Sound|File|Text))\s*\(\s*([^,\n;)]+)', text):
                call, arg = match.groups()
                if re.fullmatch(r'"[^"]+"', arg.strip()):
                    continue
                kinds = {"PlayOneShotAt": "audio", "SpawnEffect": "prefab",
                         "SetUiImage": "image", "SetSpriteImage": "image", "PlayOneShot": "audio", "PlaySound": "audio", "LoadSound": "audio",
                         "LoadTexture": "image", "LoadMesh": "model"}.get(call, call[4:].lower())
                for item, logical in candidates.items():
                    ext = item.suffix.lower()
                    if logical.lower().startswith("scenes/"):
                        continue
                    if (kinds in {"asset", "file", "text"} or
                            ROLE.get(ext, ext[1:]) == ("prefab" if call.endswith("Prefab") else kinds)):
                        result.add(item)
                        reasons[item].add("dynamic " + call)
                warnings.add(f"{src.name}: dynamic {call} input")
            for ext in re.findall(r'(?:\+|<<)\s*"\.([a-zA-Z0-9]+)"', text):
                for item in candidates:
                    if item.suffix.lower() == "."+ext.lower() and item.parent != assets/"Scenes":
                        result.add(item)
                        reasons[item].add("dynamic extension")

        if path.suffix.lower() in {".glb", ".gltf", ".kmesh"}:
            sidecar = path.with_name(path.name+".clips")
            if sidecar in candidates:
                result.add(sidecar)
        for value in references(path):
            if isinstance(value, tuple):
                name = value[1].split("::")[-1]
                for src, text in sources.items():
                    if name and (src.stem == name or re.search(r"\b(?:class|struct)\s+" + re.escape(name) + r"\b", text)):
                        source(src)
            elif path.suffix.lower() in {".glb", ".gltf"}:
                if not value.startswith("data:"):
                    resolve(unquote(value), path.parent)
            else:
                resolve(value, path.parent)
        return result

    for scene in scenes:
        start = assets/"Scenes"/(scene+".json")
        if start not in candidates:
            raise ValueError(f"Invalid scene path: {scene}")
        queue = [start, *roots]
        while queue:
            path = queue.pop()
            if scene in used[path]:
                continue
            used[path].add(scene)
            if path not in edges:
                edges[path] = dependencies(path)
            queue.extend(edges[path])

    # The desktop API permits arbitrary runtime file reads, including probe scans.
    # Preserve unclassified assets separately from the known dependency groups.
    if not web:
        for path in candidates.keys() - used.keys():
            reasons[path].add("unclassified runtime path")
            edges[path] = dependencies(path)
            used[path] = set()

    records = {}
    for p in sorted(used, key=candidates.get):
        key = candidates[p]
        owners = [name for name in scenes if name in used[p]]
        group = "g-" + hashlib.sha256(json.dumps(owners).encode()).hexdigest()[:20]
        ext = p.suffix.lower()
        role = "scene" if key.startswith("Scenes/") else ROLE.get(ext, ext[1:] or "data")
        size = p.stat().st_size
        records[key] = dict(sha256=sha(p), sourceBytes=size, exportBytes=size, role=role,
                            variants=["original"], dependencies=sorted(candidates[x] for x in edges[p]),
                            scenes=owners, reasons=sorted(reasons[p]), group=group, package="loose")
    return dict(schema=1, profile="web" if web else "windows", sceneOrder=scenes,
                buildExclude=excluded, warnings=sorted(warnings), assets=records)


if __name__ == "__main__":
    import argparse
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("project", type=Path)
    parser.add_argument("--web", action="store_true")
    args = parser.parse_args()
    project = args.project.resolve()
    config = json.loads((project/"krom-project.json").read_text(encoding="utf-8-sig"))
    print(json.dumps(inventory(project, config, args.web), indent=2))
