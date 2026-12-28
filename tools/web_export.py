"""Build the experimental KROM WebGPU player from a saved editor project."""
from pathlib import Path
import argparse
import uuid
import re
import hashlib
import http.server
import http.client
import json
import os
import shutil
import subprocess
import sys
import tempfile
import time
import threading
import webbrowser

import web_assets
from web_assets import sha as file_hash
import web_delivery

ROOT = Path(__file__).resolve().parents[1]
OUT = ROOT / "out"
SDK = OUT / "emsdk"
BUILD = OUT / "web"
ASSETS = web_assets.WEB


def node_executable():
    # Windows emsdk installs node.exe directly in the version directory.
    # Prefer the active SDK even when the editor inherited a different PATH.
    config = SDK/".emscripten"
    if config.is_file():
        match = re.search(r"""^\s*NODE_JS\s*=\s*['"]([^'"]+)['"]""",
                          config.read_text(encoding="utf-8-sig"), re.M)
        if match:
            node = Path(match.group(1).replace("$CFGDIR", str(SDK)))
            if node.is_absolute() and node.is_file():
                return str(node)
    for version in sorted((SDK/"node").glob("*_64bit"), reverse=True):
        for name in ("node.exe", "bin/node.exe", "bin/node"):
            if (version/name).is_file():
                return str(version/name)
    node = shutil.which("node")
    if not node:
        raise RuntimeError(f"WebGPU IBL requires Node.js. Check {SDK/'node'} or PATH. See doc/WEBGPU.md")
    return node


def setup():
    paths = [SDK/"upstream/emscripten", Path(sys.executable).parent]
    os.environ.update(EMSDK=str(SDK), EMSDK_QUIET="1", PYTHONUTF8="1")
    if os.name == "nt":
        os.environ["_CL_"] = "/MP1"
        for vs in Path(os.environ["ProgramFiles"]).glob("Microsoft Visual Studio/*/*"):
            cm = vs/"Common7/IDE/CommonExtensions/Microsoft/CMake"
            paths.extend([cm/"CMake/bin", cm/"Ninja"])
    else:
        paths.append(Path(node_executable()).parent)
        if os.environ.get("DXC_PATH"):
            paths.append(Path(os.environ["DXC_PATH"]).parent)
    os.environ["PATH"] = os.pathsep.join(map(str, paths)) + os.pathsep + os.environ["PATH"]
    os.environ.update(EMCC_CORES="2", CMAKE_BUILD_PARALLEL_LEVEL="2", BINARYEN_CORES="2")
    for exe in ("cmake", "ninja", "emcmake", "emcc"):
        if not shutil.which(exe):
            raise RuntimeError(f"Missing tool {exe}. See doc/WEBGPU.md")


def refresh_bindings(project, editor):
    if not any((project / d).is_dir() for d in ("Assets/Scripts", "scripts")):
        return
    if not editor:
        editor = OUT / ("desktop/bin/krom_editor_vulkan.exe" if os.name == "nt" else "linux/bin/krom_editor_vulkan")
    if not editor.is_file():
        raise ValueError(f"Missing editor for script registration: {editor}. Pass --editor <exe>.")
    subprocess.run([str(editor), "--generate-bindings", str(project)], check=True)


def shader_manifest():
    shaders = {}
    for stage, bindings in (("vs", [0]), ("ps", [0, 16, 40])):
        name = f"web_forward.{stage}"
        source = (ROOT / "shaders" / (name + ".hlsl")).read_bytes()
        wgsl = (BUILD / (name + ".wgsl")).read_bytes()
        found = sorted(int(b) for b in re.findall(rb"@group\(0u?\)\s+@binding\((\d+)u?\)", wgsl))
        if bindings != found:
            raise ValueError(f"{name} WebGPU basic: expected group 0 bindings {bindings}, got {found}")
        layout = {0: "uniform:128", 16: "texture_2d:f32", 40: "filtering_sampler"}
        used = {slot: layout[slot] for slot in bindings}
        shaders[name] = dict(stage=stage, entry="main", profile="WebGPU_WGSL",
            format="SourceText", defines={}, includes={}, group0=used,
            layoutHash=hashlib.sha256(json.dumps(used).encode()).hexdigest(),
            sourceHash=hashlib.sha256(source).hexdigest(),
            wgslHash=hashlib.sha256(wgsl).hexdigest())
    for variant, stage, expected in (("shadow","vs",[0,1]), ("shadow","ps",[1,16,40]),
                                     ("surface","vs",[0,1]), ("surface","ps",[1,16,17,18,19,20,21,40])):
        name = f"web_{variant}.{stage}"
        wgsl = (BUILD/(name+".wgsl")).read_bytes()
        slots = sorted(int(b) for b in re.findall(rb"@group\(0u?\)\s+@binding\((\d+)u?\)", wgsl))
        if slots != expected:
            raise ValueError(f"{name}: expected bindings {expected}, got {slots}")
        source = (ROOT/"shaders/web_surface.hlsl").read_bytes()
        shaders[name] = dict(stage=stage, entry="main", profile="WebGPU quality",
            group0=slots, defines={"VERTEX": stage=="vs", "SHADOW": variant=="shadow"},
            sourceHash=hashlib.sha256(source).hexdigest(), wgslHash=hashlib.sha256(wgsl).hexdigest())
    code = (BUILD/"web_lighting.wgsl").read_bytes()
    shaders["web_lighting"] = dict(profile="WebGPU quality",
        entries=re.findall(r"@(?:fragment|vertex|compute)\s+(?:@workgroup_size\([^)]+\)\s*)?fn (\w+)", code.decode()),
        wgslHash=hashlib.sha256(code).hexdigest())
    return shaders


def stage(project, data, scene, resources=None, report=None):
    config = json.loads((project/"krom-project.json").read_text(encoding="utf-8-sig"))
    assets = (project/config.get("assetRoot", "Assets")).resolve()
    if not assets.is_relative_to(project) or assets == project:
        raise ValueError("Invalid asset root")
    if assets != (project / "Assets").resolve():
        raise ValueError("The web build currently requires the standard project Assets folder")
    if scene:
        if Path(scene).name != scene or not (assets/"Scenes"/(scene+".json")).is_file():
            raise ValueError("Save the scene before preview")
        config.update(sceneOrder=[scene], buildExclude=[], editorScene=f"Assets/Scenes/{scene}.json")
    sources = [p for d in (assets/"Scripts", project/"scripts") for p in d.rglob("*")
               if p.suffix.lower() in {".cpp", ".cxx", ".h", ".hpp"}]
    if sources and not (project/"generated/ScriptBindings.cpp").is_file():
        raise ValueError("Missing generated/ScriptBindings.cpp. Refresh scripts in the editor.")
    config.update(assetRoot="Assets", backend="webgpu", shaderCache="shader-bin")
    bindings = project/"generated/ScriptBindings.cpp"
    registered = bindings.read_text(encoding="utf-8-sig") if bindings.is_file() else ""
    scenes = set()
    graph = web_assets.inventory(project, config, web=True)
    if report is not None:
        report.update(graph)
    warnings = set(graph["warnings"])
    config.update(sceneOrder=graph["sceneOrder"], buildExclude=graph["buildExclude"])
    for logical in graph["assets"]:
        p = assets/logical
        rel = p.relative_to(assets)
        if rel.parts[0].lower()=="scenes" and p.suffix.lower()==".json":
            scenes.add(p.stem)
            model = json.loads(p.read_text(encoding="utf-8-sig"))
            for entity in model.get("entities", []):
                for component in entity.get("components", []):
                    kind = component.get("type", "")
                    if kind.startswith(("Particle", "Canvas", "Skinned")):
                        warnings.add(f"{p.name}: {kind} unavailable in WebGPU basic")
                    if kind == "UiLayoutComponent":
                        layout = component.get("layoutPath")
                        if layout and (not (assets/layout).is_file() or
                                       not (assets/layout).resolve().is_relative_to(assets)):
                            raise ValueError(f"{p.name}: missing layout {layout}")
                    if kind == "ScriptList":
                        for script in component.get("scripts", []):
                            name = script.get("class", "")
                            if not name or f'registry.Register<{name}>' not in registered:
                                raise ValueError(f"{p.name}: unregistered script {name}. Refresh script bindings.")
                            for field in script.get("fields", {}):
                                if f'&{name}::{field}' not in registered:
                                    raise ValueError(f"{p.name}: unregistered script field {name}.{field}")
                    if component.get("type") == "SpriteComponent":
                        image = component.get("image", "")
                        if image and (not (assets/image).is_file() or
                                      not (assets/image).resolve().is_relative_to(assets) or
                                      (assets/image).suffix.lower() not in ASSETS):
                            raise ValueError(f"{p.name}: missing sprite {image}")
        elif resources is not None:
            resources[Path("Assets")/rel] = p
            continue
        dest = data/"Assets"/rel
        dest.parent.mkdir(parents=True, exist_ok=True)
        shutil.copyfile(p,dest)
    if not scenes:
        raise ValueError("No scenes selected for the web export")


    missing = set(config["sceneOrder"]) - scenes
    if missing:
        raise ValueError(f"Missing scenes: {sorted(missing)}")
    if not config["sceneOrder"]:
        config["sceneOrder"] = sorted(scenes)
    config["editorScene"] = f'Assets/Scenes/{config["sceneOrder"][0]}.json'
    (data/"krom-project.json").write_text(json.dumps(config, ensure_ascii=False), encoding="utf-8")
    print("WebGPU basic: sprites, UI, text, static meshes and one directional light. See doc/WEBGPU.md.")
    print("Experimental ?quality=1: HDR, AgX, cascaded directional shadows, SSR, optional baked IBL.")
    for warning in sorted(warnings):
        print("Warning:", warning)
    return sorted(warnings)


def bake_environments(project, data, report=None):
    """Keep the original HDR outside the web bundle. Bind each bake to its scene."""
    assets = (project/"Assets").resolve()
    cache = BUILD/"ibl"
    requested = []
    for path in (data/"Assets/Scenes").glob("*.json"):
        model = json.loads(path.read_text(encoding="utf-8-sig"))
        env = model.get("environment") or {}
        if not env.get("enableIBL") or not env.get("texturePath"):
            continue
        image = (assets/env["texturePath"].replace("\\","/")).resolve()
        if not image.is_relative_to(assets) or not image.is_file():
            raise ValueError(f"{path.name}: missing environment within Assets: {image.name}")
        settings = [str(max(0.,float(env.get("iblIntensity",1)))),
                    str(int(bool(env.get("removeSunFromLighting",True)))),
                    str(float(env.get("skyRotationDeg",0)))]
        key = hashlib.sha256(json.dumps([image.suffix.lower(),settings]).encode()).hexdigest()
        requested.append((path,model,image,settings,key))
    if not requested:
        return []
    cache.mkdir(exist_ok=True)
    subprocess.run(["cmake","--build",str(BUILD),"--target","krom_web_ibl","-j2"],check=True)
    names = []
    tool = digest({p.name: p for p in (BUILD/"bin").glob("krom_web_ibl.*")})
    for path, model, image, settings, key in requested:
        key = digest({key+tool: image})
        name = key+".iblcache"
        if not (cache/name).is_file() or not (cache/name).stat().st_size:
            with tempfile.TemporaryDirectory(dir=cache) as tmp:
                source = Path(tmp)/("source"+image.suffix)
                shutil.copyfile(image, source)
                subprocess.run([node_executable(), "../../bin/krom_web_ibl.js", source.name, name, *settings],
                               cwd=tmp, check=True)
                os.replace(Path(tmp)/name, cache/name)
        (data/"ibl").mkdir(exist_ok=True)
        shutil.copyfile(cache/name,data/"ibl"/name)
        model["environment"]["texturePath"] = "/project/ibl/"+name
        path.write_text(json.dumps(model,ensure_ascii=False),encoding="utf-8")
        if report is not None:
            source_name = image.relative_to(assets).as_posix()
            record = report["assets"]["Scenes/"+path.name]
            record["variants"] = ["baked-ibl-reference"]
            record["exportBytes"] = path.stat().st_size
            baked_path = "/project/ibl/"+name
            record["dependencies"].append(baked_path)
            record["dependencies"].sort()
            entry = report.setdefault("environmentSources",{}).setdefault(source_name,
                dict(sha256=file_hash(image),sourceBytes=image.stat().st_size,role="environment",
                     variants={},scenes=[]))
            entry["variants"][baked_path] = dict(exportBytes=(data/"ibl"/name).stat().st_size,
                                                 sha256=file_hash(data/"ibl"/name))
            entry["scenes"].append(path.stem)
        names.append(path.stem)
        print(f"WebGPU IBL: {path.name} <- {image.name}")
    return names


def progress(step, message):
    print(f"[{step}/6] WebGPU {message}", flush=True)


def digest(files):
    h = hashlib.sha256()
    for name, path in sorted(files.items()):
        h.update(str(name).encode() + b"\0")
        h.update(file_hash(path).encode())
    return h.hexdigest()


def build_player(project):
    scripts = {p.relative_to(project): p for d in ("Assets/Scripts", "scripts", "generated")
               for p in (project/d).rglob("*") if p.suffix.lower() in {".cpp", ".cxx", ".h", ".hpp"}}
    lighting = os.environ.get("KROM_WEB_LIGHTING", "A")
    if lighting not in ("A", "B", "C", "D"):
        raise ValueError("KROM_WEB_LIGHTING must be A, B, C or D")
    signature = json.dumps([str(project), digest(scripts), str(SDK), lighting])
    stamp = BUILD/"player-config.json"
    cache = BUILD/"CMakeCache.txt"
    settings = cache.read_text(encoding="utf-8") if cache.exists() else ""
    if not ((BUILD/"build.ninja").exists() and stamp.exists()
            and re.search(r"^KROM_WEB_LIGHTING:STRING=" + lighting + "$", settings, re.M)
            and stamp.read_text() == signature
            and re.search(r"^KROM_WEB_PROJECT:[^=]+=" + re.escape(project.as_posix()) + "$",
                          settings, re.M)):
        stamp.unlink(missing_ok=True)
        subprocess.run(["emcmake", "cmake", "-G", "Ninja", "-S", str(ROOT), "-B", str(BUILD),
                        "-DKROM_BUILD_WEBGPU=ON", "-DCMAKE_BUILD_TYPE=Release",
                        f"-DKROM_WEB_LIGHTING={lighting}", f"-DKROM_WEB_PROJECT={project.as_posix()}"], check=True)
        stamp.write_text(signature)
    progress(2, "Checking player and C++ dependencies")
    # Keep Ninja's dependency checks for engine headers, shaders and build files.
    subprocess.run(["cmake", "--build", str(BUILD), "--target", "krom", "-j2"], check=True)


def package_parts(files, limit=128 * 1024**2):
    """Keep complete assets together. Each part mounts into the same virtual tree."""
    part = {}
    size = 0
    for rel, source in sorted(files.items()):
        length = source.stat().st_size
        if part and size + length > limit:
            yield part
            part = {}
            size = 0
        if length > 200_000_000:
            raise ValueError(f"{rel}: source exceeds the 200 MB hosting limit")
        part[rel] = source
        size += length
    if part:
        yield part


def export_packages(name, files, folder):
    return "".join(package(name if i == 0 else f"{name}-{i}", part, folder)
                   for i, part in enumerate(package_parts(files)))


def package(name, files, folder, preview=False, deferred=False, profile=""):
    if not files:
        return ""
    packer = SDK/"upstream/emscripten/tools/file_packager.py"
    version = SDK/"upstream/emscripten/emscripten-version.txt"
    inputs = digest(files)
    # Large data files may exceed the browser's per-entry HTTP cache limit.
    options = ["--separate-metadata"] if deferred else []
    if preview and sum(p.stat().st_size for p in files.values()) >= 8 * 1024**2:
        options = ["--use-preload-cache", "--indexedDB-name=KROM-Preview"]
    key = digest({inputs+profile: packer, "sdk"+" ".join(options): version})
    cache = BUILD/"packages"/name/key
    outputs = [name+".js", name+".data"]
    if deferred:
        outputs.append(name+".js.metadata")
    checksum = cache/"checksum"
    products = {item: cache/item for item in outputs}
    if not (checksum.is_file() and all(p.is_file() for p in products.values())
            and checksum.read_text() == digest(products)):
        cache.parent.mkdir(parents=True, exist_ok=True)
        with tempfile.TemporaryDirectory(dir=cache.parent) as tmp:
            root = Path(tmp)/"tree"
            for rel, source in files.items():
                target = root/rel
                target.parent.mkdir(parents=True, exist_ok=True)
                shutil.copyfile(source, target)
            if digest({p: root/p for p in files}) != inputs:
                raise RuntimeError("Assets changed while packaging. Retry the export.")
            subprocess.run([sys.executable, str(packer), name+".data", "--preload",
                            "tree@/project", "--js-output="+name+".js", "--no-node", *options],
                           cwd=tmp, check=True)
            cache.mkdir(exist_ok=True)
            for item in outputs:
                os.replace(Path(tmp)/item, cache/item)
            checksum.write_text(digest(products))
    else:
        print(f"WebGPU {name}: cache hit")
    os.utime(cache)
    for item in outputs:
        if not deferred or item.endswith(".data"):
            shutil.copyfile(cache/item, folder/item)
    # Bound disk usage. Remove only our generated package files.
    entries = [p for p in cache.parent.iterdir() if re.fullmatch("[0-9a-f]{64}", p.name)
               and p.is_dir() and p.resolve() == p and p != cache]
    for old in sorted(entries, key=lambda p: p.stat().st_mtime, reverse=True)[7:]:
        for item in [*outputs, "checksum"]:
            (old/item).unlink(missing_ok=True)
        if not any(old.iterdir()):
            old.rmdir()
    if deferred:
        meta = json.loads((cache/(name+".js.metadata")).read_text(encoding="utf-8"))
        return web_delivery.verify_part(folder/(name+".data"), meta["files"], files)
    return f'<script src="{name}.js"></script>\n'


def export(project, scene, quality=False, effects=3, packs=None, make_zip=False, gpu=None, encoder=None):
    begin = time.perf_counter()
    settings = json.loads((project/"krom-project.json").read_text(encoding="utf-8-sig")).get("settings",{})
    if packs is None:
        packs = settings.get("assetPacks") is True
    if gpu is None:
        gpu = settings.get("gpuTextures") is True
    setup()
    os.environ["NINJA_STATUS"] = "Ninja %f/%t "
    BUILD.mkdir(exist_ok=True)
    with tempfile.TemporaryDirectory(dir=BUILD, prefix="staging-") as tmp:
        data = Path(tmp)
        resources = {}
        progress(0, "Resolving scenes and asset references")
        report = {}
        warnings = stage(project, data, scene, resources, report)
        report["gpuTextures"]=bool(gpu and quality)
        if gpu and not quality:
            warnings.append("WebGPU basic uses original textures")
        if gpu and quality:
            import gpu_textures
            generated=gpu_textures.prepare(project,project/"Assets",report,encoder,web=True)
            resources.update({Path("Assets")/name:source for name,source in generated.items()})
        progress(1, f"Configuring player ({len(resources)} assets)")
        build_player(project)
        progress(3, "Checking environment lighting")
        baked = bake_environments(project, data, report)
        return publish(project, scene, quality, effects, data, resources, warnings, baked, report, packs, begin, make_zip)


def disposable_preview(folder):
    """Only retire intact previews we generated. Preserve legacy or edited exports."""
    try:
        info = json.loads((folder/"manifest.json").read_text())
        if info.get("temporaryPreview") is not True:
            return False
        expected = info["files"]
        found = {}
        for path in folder.rglob("*"):
            if path.resolve() != path or (path.is_dir() and path.name != "licenses"):
                return False
            if path.is_file() and path != folder/"manifest.json":
                found[path.relative_to(folder).as_posix()] = file_hash(path)
        return found == expected
    except (OSError, KeyError, ValueError, AttributeError):
        return False


def publish(project, scene, quality, effects, data, resources, warnings, baked, report, packs, begin, make_zip):
    progress(4, "Packaging assets and scene data")
    base = project/"Build"
    base.mkdir(exist_ok=True)
    if base.resolve().parent!=project:
        raise ValueError("Build directory outside project")
    folder = base/(".web-"+uuid.uuid4().hex)
    folder.mkdir()
    try:
        scenes = {}
        for p in data.rglob("*"):
            if p.is_file():
                rel = p.relative_to(data)
                (resources if rel.parts[0] == "ibl" else scenes)[rel] = p
        use_loader = packs or report.get("gpuTextures",False)
        if use_loader:
            plan = web_delivery.scene_packages(folder, {**scenes, **resources}, report,
                [quality,effects,file_hash(Path(__file__))], package_parts, package, eager=not packs)
            script = (ROOT/"templates/web/packages.js").read_text(encoding="utf-8")
            payload = json.dumps(plan, separators=(",", ":")).replace("<", "\\u003c")
            loaders = "<script>\n"+script+"\ninstallKromPackages(Module,"+payload+");\n</script>\n"
        elif scene:
            loaders = package("resources", resources, folder, True) + package("project", scenes, folder)
        else:
            loaders = export_packages("resources", resources, folder)
            loaders += export_packages("project", scenes, folder)
        progress(5, "Publishing web player")
        for ext in ["js", "wasm", "data"]:
            shutil.copyfile(BUILD/"bin"/("krom."+ext), folder/("krom."+ext))
        source = (BUILD/"bin/krom.html").read_text(encoding="utf-8")
        pos = source.rfind("<script")
        if pos < 0 or "krom.js" not in source[pos:]:
            raise ValueError("Missing WebGPU player bootstrap")
        revision = uuid.uuid4().hex
        if scene:
            loaders += PREVIEW_SCRIPT.replace("@revision@", revision)
        report.update(exportMs=(time.perf_counter()-begin)*1000, assetPacks=packs,
                      profile="web-quality" if quality else "web-basic", effects=effects if quality else 0)
        if not use_loader:
            for base_name, group in (("project", scenes), ("resources", resources)):
                for i, part in enumerate([group] if scene else package_parts(group)):
                    for key in part:
                        if key.parts[0] == "Assets":
                            record = report["assets"][key.relative_to("Assets").as_posix()]
                            record["package"] = (base_name if not i else f"{base_name}-{i}")+".data"
                        elif key.parts[0] == "ibl":
                            rel = "/project/"+key.as_posix()
                            report["assets"][rel] = dict(role="environment",sha256=file_hash(part[key]),
                                exportBytes=part[key].stat().st_size, sourceBytes=part[key].stat().st_size,
                                variants=["generated"], dependencies=[], reasons=[],
                                scenes=[scene for scene in report["sceneOrder"]
                                        if rel in report["assets"]["Scenes/"+scene+".json"]["dependencies"]],
                                package=(base_name if not i else f"{base_name}-{i}")+".data")
        for entry in report.get("environmentSources",{}).values():
            for rel, variant in entry["variants"].items():
                variant["package"] = report["assets"][rel]["package"]
        (folder/"asset-report.json").write_text(json.dumps(report,indent=2),encoding="utf-8")
        fingerprints = {p.name: file_hash(p) for p in folder.iterdir()}
        if scene or use_loader:
            # Cache by content, including fetch() calls by the Wasm loader.
            mapping = json.dumps({k: k+"?v="+v for k, v in fingerprints.items()})
            loaders = ("<script>Module.locateFile=(name,base)=>(" + mapping +
                       ")[name] || base+name;</script>\n") + loaders
        source = source[:pos] + loaders + source[pos:]
        if scene or use_loader:
            for name, fingerprint in fingerprints.items():
                if name.endswith(".js"):
                    source = source.replace("src="+name+">", 'src="'+name+'?v='+fingerprint+'">')
                    source = source.replace('src="'+name+'"', 'src="'+name+'?v='+fingerprint+'"')
        if quality:
            if source.count("kromWebProfile:-1,")!=1:
                raise ValueError("Missing WebGPU profile slot in player template")
            source = source.replace("kromWebProfile:-1,", f"kromWebProfile:{effects},")
            print(f"WebGPU quality: shadows={bool(effects&1)}, SSR={bool(effects&2)}, "
                  f"GI={bool(effects&4)}, radiance cascades={bool(effects&8)}")
        (folder/"index.html").write_text(source, encoding="utf-8")
        shutil.copytree(ROOT/"licenses",folder/"licenses")
        shutil.copyfile(ROOT/"LICENSE",folder/"licenses/KROM.txt")
        shutil.copyfile(SDK/"upstream/emscripten/LICENSE",folder/"licenses/Emscripten.txt")
        shutil.copyfile(OUT/"dawn/LICENSE",folder/"licenses/Dawn.txt")
        cache = (BUILD / "CMakeCache.txt").read_text(encoding="utf-8")
        dxc = Path(re.search(r"^dxc:FILEPATH=(.*)$", cache, re.M)[1])
        tint = Path(re.search(r"^KROM_WEB_TINT:FILEPATH=(.*)$", cache, re.M)[1])
        info = {
            "revision": revision,
            "temporaryPreview": bool(scene),
            "profile": "WebGPU quality" if quality else "WebGPU basic",
            "effects": effects if quality else 0,
            "quality": {"experimental": True, "query": "?quality=1",
                        "bakedScenes": baked, "ibl": bool(baked) or Path("Assets/Environment/web.iblcache") in resources},
            "tools": {
                "emscripten": (SDK/"upstream/emscripten/emscripten-version.txt").read_text().strip().strip('"'),
                "dxcSHA256": hashlib.sha256(dxc.read_bytes()).hexdigest(),
                "tintSHA256": hashlib.sha256(tint.read_bytes()).hexdigest(),
            },
            "shaders": shader_manifest(),
            "warnings": warnings,
            "files": {**fingerprints, "index.html": file_hash(folder/"index.html"),
                      **{p.relative_to(folder).as_posix(): file_hash(p)
                         for p in (folder/"licenses").rglob("*") if p.is_file()}},
        }
        (folder/"manifest.json").write_text(json.dumps(info,indent=2))
        if not scene:
            web_delivery.validate_hosting(folder)
        if make_zip:
            web_delivery.upload_zip(folder)
        target = base/("WebPreview" if scene else "Web")
        previous = None
        if target.exists():
            if target.is_symlink() or not (target/"manifest.json").is_file():
                raise RuntimeError(f"Existing directory is not a KROM export: {target}")
            previous = base/(target.name+"-"+str(time.time_ns()))
            target.rename(previous)
        try:
            folder.rename(target)
            if make_zip:
                folder.with_suffix(".zip").replace(target.with_suffix(".zip"))
        except Exception:
            if target.exists() and not folder.exists():
                target.rename(folder)
            if previous:
                previous.rename(target)
            raise
        if scene and previous and disposable_preview(previous):
            shutil.rmtree(previous, ignore_errors=True)
    finally:
        if make_zip:
            folder.with_suffix(".zip").unlink(missing_ok=True)
        if folder.exists():
            shutil.rmtree(folder)
    progress(6, "Ready")
    print("WebGPU export:",target,flush=True)
    return target


PREVIEW_SCRIPT = """<script>
if (location.hostname === "127.0.0.1") {
  fetch("/manifest.json", {method:"HEAD"}).then(response => {
    if (!response.headers.has("X-Krom-Preview")) return;
    const events = new EventSource("/__krom_events");
    events.onmessage = event => {
      if (event.data !== "@revision@") {
        events.close();
        location.reload();
      }
    };
  });
}
</script>
"""


def preview(folder):
    if not (folder / "manifest.json").is_file() or folder.resolve() != folder:
        raise ValueError(f"No valid preview directory: {folder}")

    # Reuse the origin so localStorage survives another preview of this project.
    identity = hashlib.sha256(os.fsencode(folder)).hexdigest()
    port = 24000 + int(identity[:6], 16) % 20000
    test_file = os.environ.get("KROM_WEB_TEST_PREVIEW")

    def launch(actual_port):
        url = f"http://127.0.0.1:{actual_port}/"
        if test_file:
            Path(test_file).write_text(url)
        else:
            webbrowser.open(url)

    clients = set()
    lock = threading.Lock()

    class Handler(http.server.SimpleHTTPRequestHandler):
        def __init__(self,*args,**kw):
            super().__init__(*args,directory=str(folder),**kw)

        extensions_map = {**http.server.SimpleHTTPRequestHandler.extensions_map,
                          ".wasm": "application/wasm", ".js": "application/javascript"}

        def end_headers(self):
            if getattr(self, "etag", None):
                policy = "private, max-age=86400, immutable" if self.versioned else "no-cache"
                self.send_header("Cache-Control", policy)
                self.send_header("ETag", self.etag)
            else:
                self.send_header("Cache-Control", "no-store")
            self.send_header("X-Krom-Preview", identity)
            with lock:
                self.send_header("X-Krom-Clients", str(len(clients)))
            super().end_headers()

        def do_GET(self):
            if self.path != "/__krom_events":
                return super().do_GET()
            self.send_response(200)
            self.send_header("Content-Type", "text/event-stream")
            self.end_headers()
            with lock:
                clients.add(self)
            try:
                previous = None
                while True:
                    try:
                        revision = json.loads((folder/"manifest.json").read_text()).get("revision")
                    except (FileNotFoundError, PermissionError):
                        # An atomic directory swap may be between renames.
                        time.sleep(0.1)
                        continue
                    message = f"data: {revision}\n\n" if revision != previous else ": ping\n\n"
                    self.wfile.write(message.encode())
                    self.wfile.flush()
                    previous = revision
                    time.sleep(1)
            except OSError:
                pass
            finally:
                with lock:
                    clients.discard(self)

        def send_head(self):
            path = Path(self.translate_path(self.path)).resolve()
            if not path.is_relative_to(folder) or (path.is_dir() and path != folder):
                self.send_error(404)
                return None
            # Last-Modified has only second precision. Two quick exports can
            # otherwise serve different data under the same timestamp.
            del self.headers["If-Modified-Since"]
            if path.parent == folder and path.suffix in {".js", ".wasm", ".data"}:
                hashes = json.loads((folder/"manifest.json").read_text()).get("files", {})
                fingerprint = hashes.get(path.name)
                if fingerprint and re.fullmatch("[0-9a-f]{64}", fingerprint):
                    self.etag = f'"{fingerprint}"'
                    self.versioned = self.path.endswith("?v="+fingerprint)
                    if self.headers.get("If-None-Match") == self.etag:
                        self.send_response(304)
                        self.end_headers()
                        return None
            return super().send_head()

    class PreviewServer(http.server.ThreadingHTTPServer):
        # Windows permits two listeners on the same port with SO_REUSEADDR.
        allow_reuse_address = False

    try:
        server = PreviewServer(("127.0.0.1", port), Handler)
    except OSError:
        conn = http.client.HTTPConnection("127.0.0.1", port, timeout=1)
        try:
            conn.request("HEAD", "/manifest.json")
            response = conn.getresponse()
            if response.getheader("X-Krom-Preview") == identity:
                if test_file or response.getheader("X-Krom-Clients", "0") == "0":
                    launch(port)
                return
        except (OSError, http.client.HTTPException):
            pass
        finally:
            conn.close()
        server = PreviewServer(("127.0.0.1", 0), Handler)
    with server:
        server.timeout = 30 if test_file else 600
        launch(server.server_port)
        # Leave the loaded game running. Shut down the helper after inactivity.
        server.handle_timeout = lambda: setattr(server, "expired", not clients)
        while not getattr(server, "expired", False):
            server.handle_request()


def lock_build(lock):
    if os.name == "nt":
        import msvcrt
        lock.seek(0)
        msvcrt.locking(lock.fileno(), msvcrt.LK_NBLCK, 1)
    else:
        import fcntl
        fcntl.flock(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)


def main():
    parser=argparse.ArgumentParser()
    parser.add_argument("project",type=Path)
    parser.add_argument("--scene")
    parser.add_argument("--quality",action="store_true",help="Use the experimental 3D profile on launch")
    parser.add_argument("--effects",type=int,choices=range(16),default=3,
                        help="Quality bit mask: shadows=1 SSR=2 GI=4 radiance cascades=8")
    parser.add_argument("--gpu-textures", action=argparse.BooleanOptionalAction, default=None)
    parser.add_argument("--texture-encoder", type=Path)
    parser.add_argument("--asset-packs", action=argparse.BooleanOptionalAction, default=None)
    parser.add_argument("--zip", action="store_true", help="Validate and create an upload ZIP")
    parser.add_argument("--serve",action="store_true")
    parser.add_argument("--editor",type=Path)
    parser.add_argument("--bindings-refreshed",action="store_true",help=argparse.SUPPRESS)
    args=parser.parse_args()
    project=args.project.resolve()
    if args.serve:
        preview(project/"Build/WebPreview")
        return
    OUT.mkdir(exist_ok=True)
    with (OUT/"web-build.lock").open("a+b") as lock:
        lock_build(lock)
        if not args.bindings_refreshed:
            refresh_bindings(project,args.editor)
        if args.effects&8 and not args.effects&4:
            parser.error("Radiance cascades require GI")
        export(project,args.scene,args.quality,args.effects,args.asset_packs,args.zip,args.gpu_textures,args.texture_encoder)


if __name__=="__main__":
    main()
