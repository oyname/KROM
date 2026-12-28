"""Run WebGallery captures in isolated desktop editor profiles. One GB per capture."""
import argparse
import csv
import json
import os
from pathlib import Path
import shutil
import subprocess
import time

ROOT = Path(__file__).resolve().parents[1]
SHADER_EXPERIMENTS = ("KROM_OPT_GI_TRACE", "KROM_OPT_CASCADES",
                      "KROM_OPT_BVH_ACCESS", "KROM_OPT_SURFACE_CACHE",
                      "KROM_OPT_REUSE_DIRECT", "KROM_OPT_SUN_BLOCKER", "KROM_OPT_SKIP_SKY",
                      "KROM_OPT_RC_STABLE", "KROM_OPT_BVH_TRIANGLE",
                      "KROM_OPT_RC_BATCH", "KROM_OPT_RC_OVERLAP", "KROM_OPT_BVH_PREPARE",
                      "KROM_RC_COMPACT", "KROM_RC_SPARSE", "KROM_RC_LOW_STORAGE",
                      "KROM_RC_SHARED_GUIDE", "KROM_RC_WAVES", "KROM_RC_ASYNC_CLEAR")


def capture(binary_dir, folder, backend, mask, cache=None, ibl=False, asset_export=None, fixed_60hz=False):
    target = folder / f"{backend}-{mask:03b}"
    target.mkdir(parents=True, exist_ok=False)
    project = target / "WebGallery"
    shutil.copytree(ROOT / "projects/WebGallery", project,
                    ignore=shutil.ignore_patterns("generated", "editor", "shader-bin"))
    if cache:
        shutil.copytree(cache / f"{backend}-111/WebGallery/shader-bin", project / "shader-bin")
    scene = project / "Assets/Scenes/Gallery.json"
    data = json.loads(scene.read_text(encoding="utf-8"))
    if ibl:
        sky = Path("Textures/sky2.hdr")
        (project / "Assets/Textures").mkdir(exist_ok=True)
        shutil.copy2(ROOT / "projects/DemoProject/Assets" / sky, project / "Assets" / sky)
        data["environment"] = dict(texturePath=sky.as_posix(), enableIBL=True, showSkybox=False,
                                   removeSunFromLighting=True, exposureEv=0, exposureMode="fixed",
                                   iblIntensity=1, ambientIntensity=1, ambientColor=[.06, .06, .08])
    sun, = [c for obj in data["entities"] for c in obj["components"] if c["type"] == "LightComponent"]
    sun["castShadows"] = sun["shadowEnabled"] = bool(mask & 1)
    scene.write_text(json.dumps(data, indent=2), encoding="utf-8")
    config = project / "krom-project.json"
    settings = json.loads(config.read_text(encoding="utf-8"))
    settings["settings"].setdefault("rendering", {}).update(
        msaaSamples=1, postAA="off", gtaoEnabled=False, bloomEnabled=False,
        contactShadowsEnabled=False, ssrEnabled=bool(mask & 2), ssrRayTraced=False,
        giEnabled=bool(mask & 4), giGather="cascades", giFarShadows=False,
        shadowSunResolution=2048)
    config.write_text(json.dumps(settings, indent=2), encoding="utf-8")
    record(binary_dir, target, backend, config, mask, bool(cache), ibl, asset_export=asset_export, fixed_60hz=fixed_60hz)


def record(binary_dir, target, backend, config, mask, warm_cache, ibl, room=False, asset_export=None, fixed_60hz=False, timing_only=False):
    exe = binary_dir / ("krom_editor_loading_tests" + ("_dx11" if backend == "dx11" else "") + (".exe" if os.name == "nt" else ""))
    env = dict(os.environ, LOCALAPPDATA=str(target / "local"))
    # Adaptive VSync may recreate the Vulkan swapchain under readback load.
    # That skips rendering for one update, duplicating the previous game texture.
    if os.name != "nt":
        env["XDG_CONFIG_HOME"] = str(target / "local")
    profile = target / "local" / ("KROM" if os.name == "nt" else "krom")
    profile.mkdir(parents=True)
    (profile / "editor-preferences.json").write_text('{"presentMode":2}', encoding="utf-8")
    revision = subprocess.check_output(["git", "rev-parse", "HEAD"], cwd=ROOT, text=True).strip()
    print(target, flush=True)
    metadata = dict(revision=revision, backend=backend, mask=f"{mask:03b}", started=time.time(),
                    warm_cache=warm_cache, ibl=ibl, room=room,
                    executable_mtime=exe.stat().st_mtime, format="960x540 RGBA8")
    metadata["shaderExperiments"] = [flag for flag in SHADER_EXPERIMENTS if env.get(flag) == "1"]
    metadata["rcThreads"] = {key: env[key] for key in ("KROM_RC_PROBE_THREADS", "KROM_RC_TRACE_THREADS",
                                                       "KROM_RC_BIN_THREADS", "KROM_RC_SELECT_THREADS") if key in env}
    metadata["bvh4Refit"] = env.get("KROM_EXPERIMENT_BVH4_REFIT") == "1"
    command=[exe,"--gallery",config,target]
    if timing_only:
        command.append("--timing-only")
        metadata["timingOnly"] = True
    if fixed_60hz:
        command.append("--fixed-60hz")
    if asset_export:
        export=Path(asset_export).resolve()
        report=json.loads((export/"asset-report.json").read_text(encoding="utf-8"))
        metadata.update(assetExport=str(export), gpuTextures=report.get("gpuTextures",False),
                        assetPacks=bool(report["packages"]))
        command.extend(["--asset-export",export])
    with (target / "capture.log").open("wb") as log:
        subprocess.run(command, env=env, cwd=binary_dir,
                       stdout=log, stderr=subprocess.STDOUT, check=True, timeout=600)
    with (target / ("timing.csv" if timing_only else "frames.csv")).open() as stream:
        rows = list(csv.DictReader(stream))
    if len(rows) != 480 or (not timing_only and (target / "960x540.rgba").stat().st_size != 480*960*540*4):
        raise ValueError(f"{target}: incomplete recording")
    if fixed_60hz:
        metadata.update(simulationHz=60, warmupFrames=int(rows[0]["warmup_frames"]),
                        simulationStartFrame=int(rows[0]["sim_frame"]))
        if not 360 <= metadata["warmupFrames"] <= 900 or metadata["warmupFrames"] % 60:
            raise ValueError(f"{target}: invalid warmup length")
    for i, row in enumerate(rows):
        if fixed_60hz and (int(row["sim_frame"]) != metadata["simulationStartFrame"] + i
                           or int(row["warmup_frames"]) != metadata["warmupFrames"]):
            raise ValueError(f"{target}: inconsistent capture clock at frame {i}")
        if (int(row["frame"]) != i or int(row["draws"]) <= 0
                or (not room and int(row["draws"]) != 7)
                or (not room and int(row["shadow_views"]) != (3 if mask & 1 else 0))
                or (room and int(row["shadow_views"]) == 0)
                or int(row["render_frame"]) != int(rows[0]["render_frame"]) + i
                or int(row["ssr"]) != bool(mask & 2) or int(row["gi"]) != bool(mask & 4)
                or abs(float(row["camera_x"]) - 0.005 * min(120, max(0, i-119))) > 1e-5
                or abs(float(row["cube_x"]) + .75 - .0125 * max(0, i-359)) > 1e-5):
            raise ValueError(f"{target}: unexpected frame {row}")
    metadata["ended"] = time.time()
    (target / "capture.json").write_text(json.dumps(metadata, indent=2), encoding="utf-8")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("folder", type=Path)
    parser.add_argument("--bin", type=Path, default=ROOT / "out/desktop/bin")
    parser.add_argument("--cache", type=Path, help="Reuse shader caches from a previous Room or mask 7 run")
    parser.add_argument("--fixed-60hz", action="store_true",
                        help="Advance visual time at 60 Hz and wait for stable lighting")
    parser.add_argument("--asset-export",type=Path,help="Use exported content for texture and mesh loading")
    parser.add_argument("--backend", choices=("vulkan","dx11"), action="append",
                        help="Default: both on Windows, Vulkan elsewhere")
    parser.add_argument("--timing-only", action="store_true", help="Room replay without image readback after warmup")
    parser.add_argument("--room", type=Path, help="Capture an isolated prepare_room_gallery.py project")
    parser.add_argument("--ibl", action="store_true", help="Enable DemoProject sky2 lighting for SSR tests")
    parser.add_argument("--masks", nargs="+", type=int, choices=range(8), default=range(8),
                        help="sum of shadows=1, SSR=2, GI=4")
    args = parser.parse_args()
    backends = args.backend or (("vulkan","dx11") if os.name == "nt" else ("vulkan",))
    if args.timing_only and not args.room:
        parser.error("--timing-only requires --room")
    if args.room:
        if args.ibl or args.masks != range(8):
            parser.error("--room uses the prepared project's lighting")
        for api in backends:
            target = args.folder.resolve() / f"room-{api}"
            target.mkdir(parents=True, exist_ok=False)
            project = target / "RoomGallery"
            shutil.copytree(args.room, project, ignore=shutil.ignore_patterns("editor", "shader-bin", "Build"))
            if args.cache:
                shutil.copytree(args.cache / f"room-{api}" / "RoomGallery/shader-bin", project / "shader-bin")
            record(args.bin.resolve(), target, api, project / "krom-project.json", 7, bool(args.cache), True, room=True,
                   asset_export=args.asset_export, fixed_60hz=args.fixed_60hz, timing_only=args.timing_only)
        raise SystemExit(0)
    for value in args.masks:
        for api in backends:
            capture(args.bin.resolve(), args.folder.resolve(), api, value, args.cache, args.ibl, args.asset_export, args.fixed_60hz)
