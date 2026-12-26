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
import webbrowser

ROOT = Path(__file__).resolve().parents[1]
OUT = ROOT / "out"
SDK = OUT / "emsdk"
BUILD = OUT / "web"
ASSETS = {".json", ".png", ".jpg", ".jpeg", ".bmp", ".tga", ".sprite",
          ".glb", ".gltf", ".bin", ".kmesh", ".kmat", ".material", ".prefab",
          ".kanim", ".kclip", ".ttf", ".otf", ".tilemap", ".tileset", ".ui",
          ".mat", ".anim", ".clips", ".animctrl", ".kui", ".wav", ".ogg", ".iblcache"}


def setup():
    paths = [SDK/"upstream/emscripten", Path(sys.executable).parent]
    os.environ.update(EMSDK=str(SDK), EMSDK_QUIET="1", PYTHONUTF8="1")
    paths.extend((SDK/"node").glob("*_64bit/bin"))
    for vs in Path(os.environ["ProgramFiles"]).glob("Microsoft Visual Studio/*/*"):
        cm = vs/"Common7/IDE/CommonExtensions/Microsoft/CMake"
        paths.extend([cm/"CMake/bin", cm/"Ninja"])
    os.environ["PATH"] = os.pathsep.join(map(str, paths)) + os.pathsep + os.environ["PATH"]
    os.environ.update(EMCC_CORES="2", CMAKE_BUILD_PARALLEL_LEVEL="2", _CL_="/MP1", BINARYEN_CORES="2")
    for exe in ("cmake", "ninja", "emcmake", "emcc"):
        if not shutil.which(exe):
            raise RuntimeError(f"Missing tool {exe}. See doc/WEBGPU.md")


def refresh_bindings(project, editor):
    if not any((project / d).is_dir() for d in ("Assets/Scripts", "scripts")):
        return
    if not editor:
        editor = OUT / "desktop/bin/krom_editor_vulkan.exe"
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
    code = (ROOT/"shaders/web_lighting.wgsl").read_bytes()
    shaders["web_lighting"] = dict(profile="WebGPU quality",
        entries=re.findall(r"@(?:fragment|vertex|compute)\s+(?:@workgroup_size\([^)]+\)\s*)?fn (\w+)", code.decode()),
        wgslHash=hashlib.sha256(code).hexdigest())
    return shaders


def stage(project, data, scene):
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
    warnings = set()
    def scene_name(name):
        return Path(name).stem if name.lower().endswith(".json") else Path(name).name

    config["buildExclude"] = [scene_name(s) for s in config.get("buildExclude", [])]
    config["sceneOrder"] = [scene_name(s) for s in config.get("sceneOrder", [])
                            if scene_name(s) not in config["buildExclude"]]
    if not config["sceneOrder"] and config.get("editorScene"):
        initial = scene_name(config["editorScene"])
        if initial not in config["buildExclude"]:
            config["sceneOrder"].append(initial)
    for p in assets.rglob("*"):
        rel = p.relative_to(assets)
        if any(s.lower() == "scripts" or s.startswith(".") for s in rel.parts):
            continue
        if not p.is_file() or p.suffix.lower() not in ASSETS or not p.resolve().is_relative_to(assets):
            continue
        if p.suffix.lower()==".iblcache" and rel.as_posix() != "Environment/web.iblcache":
            continue
        if rel.parts[0].lower()=="scenes" and (p.stem in config["buildExclude"] or
                (config["sceneOrder"] and p.stem not in config["sceneOrder"])):
            continue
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


def bake_environments(project, data):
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
        key = hashlib.sha256(json.dumps([str(image),settings]).encode()).hexdigest()
        requested.append((path,model,image,settings,key))
    if not requested:
        return []
    cache.mkdir(exist_ok=True)
    subprocess.run(["cmake","--build",str(BUILD),"--target","krom_web_ibl","-j2"],check=True)
    names = []
    for path, model, image, settings, key in requested:
        name = key+".iblcache"
        # Relative paths avoid drive-letter interpretation by NODERAWFS.
        source = cache/(key+image.suffix)
        shutil.copyfile(image,source)
        try:
            subprocess.run(["node","../bin/krom_web_ibl.js",source.name,name,*settings],cwd=cache,check=True)
        finally:
            source.unlink(missing_ok=True)
        (data/"ibl").mkdir(exist_ok=True)
        shutil.copyfile(cache/name,data/"ibl"/name)
        model["environment"]["texturePath"] = "/project/ibl/"+name
        path.write_text(json.dumps(model,ensure_ascii=False),encoding="utf-8")
        names.append(path.stem)
        print(f"WebGPU IBL: {path.name} <- {image.name}")
    return names


def export(project, scene, quality=False, effects=3):
    setup()
    # Do not place staging data in the game output or in the project source tree.
    BUILD.mkdir(exist_ok=True)
    data = BUILD / "web-game-data"
    with tempfile.TemporaryDirectory(dir=BUILD, prefix="staging-") as tmp:
        staging = Path(tmp) / "game"
        staging.mkdir()
        warnings = stage(project, staging, scene)
        if data.exists():
            if data.is_symlink() or data.resolve().parent != BUILD or not (data / "krom-project.json").is_file():
                raise RuntimeError(f"Unexpected staging directory: {data}")
            data.rename(Path(tmp) / "previous")
        staging.rename(data)
    subprocess.run(["emcmake", "cmake", "-G", "Ninja", "-S", str(ROOT), "-B", str(BUILD),
                    "-DKROM_BUILD_WEBGPU=ON", "-DCMAKE_BUILD_TYPE=Release",
                    f"-DKROM_WEB_PROJECT={project.as_posix()}",
                    f"-DKROM_WEB_DATA={data.as_posix()}"], check=True)
    baked = bake_environments(project,data)
    subprocess.run(["cmake", "--build", str(BUILD), "--target", "krom", "-j2"], check=True)
    base = project/"Build"
    base.mkdir(exist_ok=True)
    if base.resolve().parent!=project:
        raise ValueError("Build directory outside project")
    folder = base/(".web-"+uuid.uuid4().hex)
    folder.mkdir()
    try:
        for ext in ["html","js","wasm","data"]:
            shutil.copyfile(BUILD/"bin"/("krom."+ext),folder/("index.html" if ext=="html" else "krom."+ext))
        if quality:
            html = folder/"index.html"
            source = html.read_text(encoding="utf-8")
            if source.count("kromWebProfile:-1,")!=1:
                raise ValueError("Missing WebGPU profile slot in player template")
            html.write_text(source.replace("kromWebProfile:-1,",f"kromWebProfile:{effects},"),encoding="utf-8")
            print(f"WebGPU quality: shadows={bool(effects&1)}, SSR={bool(effects&2)}, "
                  f"GI={bool(effects&4)}, radiance cascades={bool(effects&8)}")
        shutil.copytree(ROOT/"licenses",folder/"licenses")
        shutil.copyfile(ROOT/"LICENSE",folder/"licenses/KROM.txt")
        shutil.copyfile(SDK/"upstream/emscripten/LICENSE",folder/"licenses/Emscripten.txt")
        shutil.copyfile(OUT/"dawn/LICENSE",folder/"licenses/Dawn.txt")
        cache = (BUILD / "CMakeCache.txt").read_text(encoding="utf-8")
        dxc = Path(re.search(r"^dxc:FILEPATH=(.*)$", cache, re.M)[1])
        tint, = (OUT / "dawn").glob("Dawn-*/bin/tint.exe")
        info = {
            "profile": "WebGPU quality" if quality else "WebGPU basic",
            "effects": effects if quality else 0,
            "quality": {"experimental": True, "query": "?quality=1",
                        "bakedScenes": baked, "ibl": bool(baked) or (data/"Assets/Environment/web.iblcache").is_file()},
            "tools": {
                "emscripten": (SDK/"upstream/emscripten/emscripten-version.txt").read_text().strip().strip('"'),
                "dxcSHA256": hashlib.sha256(dxc.read_bytes()).hexdigest(),
                "tintSHA256": hashlib.sha256(tint.read_bytes()).hexdigest(),
            },
            "shaders": shader_manifest(),
            "warnings": warnings,
            "files": {p.name: hashlib.sha256(p.read_bytes()).hexdigest()
                      for p in folder.iterdir() if p.is_file()},
        }
        (folder/"manifest.json").write_text(json.dumps(info,indent=2))
        target = base/("WebPreview" if scene else "Web")
        previous = None
        if target.exists():
            if target.is_symlink() or not (target/"manifest.json").is_file():
                raise RuntimeError(f"Existing directory is not a KROM export: {target}")
            previous = base/(target.name+"-"+str(time.time_ns()))
            target.rename(previous)
        try:
            folder.rename(target)
        except Exception:
            if previous:
                previous.rename(target)
            raise
    finally:
        if folder.exists():
            shutil.rmtree(folder)
    print("WebGPU export:",target,flush=True)
    return target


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

    class Handler(http.server.SimpleHTTPRequestHandler):
        def __init__(self,*args,**kw):
            super().__init__(*args,directory=str(folder),**kw)

        extensions_map = {**http.server.SimpleHTTPRequestHandler.extensions_map,
                          ".wasm": "application/wasm", ".js": "application/javascript"}

        def end_headers(self):
            self.send_header("Cache-Control", "no-store")
            self.send_header("X-Krom-Preview", identity)
            super().end_headers()

        def send_head(self):
            path = Path(self.translate_path(self.path)).resolve()
            if not path.is_relative_to(folder) or (path.is_dir() and path != folder):
                self.send_error(404)
                return None
            return super().send_head()

    try:
        server = http.server.ThreadingHTTPServer(("127.0.0.1", port), Handler)
    except OSError:
        conn = http.client.HTTPConnection("127.0.0.1", port, timeout=1)
        try:
            conn.request("HEAD", "/manifest.json")
            if conn.getresponse().getheader("X-Krom-Preview") == identity:
                launch(port)
                return
        except (OSError, http.client.HTTPException):
            pass
        finally:
            conn.close()
        server = http.server.ThreadingHTTPServer(("127.0.0.1", 0), Handler)
    with server:
        server.timeout = 30 if test_file else 600
        launch(server.server_port)
        # Leave the loaded game running. Shut down the helper after inactivity.
        server.handle_timeout = lambda: setattr(server, "expired", True)
        while not getattr(server, "expired", False):
            server.handle_request()


def main():
    parser=argparse.ArgumentParser()
    parser.add_argument("project",type=Path)
    parser.add_argument("--scene")
    parser.add_argument("--quality",action="store_true",help="Use the experimental 3D profile on launch")
    parser.add_argument("--effects",type=int,choices=range(16),default=3,
                        help="Quality bit mask: shadows=1 SSR=2 GI=4 radiance cascades=8")
    parser.add_argument("--serve",action="store_true")
    parser.add_argument("--editor",type=Path)
    parser.add_argument("--bindings-refreshed",action="store_true",help=argparse.SUPPRESS)
    args=parser.parse_args()
    project=args.project.resolve()
    if args.serve:
        preview(project/"Build/WebPreview")
        return
    with (OUT/"web-build.lock").open("a+b") as lock:
        import msvcrt
        lock.seek(0)
        msvcrt.locking(lock.fileno(),msvcrt.LK_NBLCK,1)
        if not args.bindings_refreshed:
            refresh_bindings(project,args.editor)
        if args.effects&8 and not args.effects&4:
            parser.error("Radiance cascades require GI")
        export(project,args.scene,args.quality,args.effects)


if __name__=="__main__":
    main()
