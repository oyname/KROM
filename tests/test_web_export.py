"""Exercise web packaging without a browser or SDK. Run from repository root."""
import json
import os
from unittest import mock
from pathlib import Path
import shutil
import sys
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tools"))
import web_export


class ExportTests(unittest.TestCase):
    def test_lighting_variant_resets_manually_changed_cache(self):
        with mock.patch.object(web_export, "BUILD", self.root), \
                mock.patch.dict(os.environ, KROM_WEB_LIGHTING="A"), \
                mock.patch.object(web_export.subprocess, "run") as run:
            web_export.build_player(self.project)
            (self.root/"build.ninja").touch()
            cache = self.root/"CMakeCache.txt"
            entry = "KROM_WEB_PROJECT:PATH=" + self.project.as_posix() + "\nKROM_WEB_LIGHTING:STRING="
            cache.write_text(entry + "D\n")
            run.reset_mock()
            web_export.build_player(self.project)
            self.assertIn("-DKROM_WEB_LIGHTING=A", run.call_args_list[0].args[0])
            cache.write_text(entry + "A\n")
            run.reset_mock()
            web_export.build_player(self.project)
            self.assertEqual(run.call_count, 1)
            self.assertIn("--build", run.call_args.args[0])

    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.root = Path(temp.name).resolve()
        self.project = self.root / "Orbit"
        self.data = self.root / "data"
        self.data.mkdir()
        shutil.copytree(ROOT / "projects/WebOrbit", self.project,
                        ignore=shutil.ignore_patterns("Build", "editor", "shader-bin"))
        self.assets = self.project / "Assets"

    def test_build_lock_releases_on_close(self):
        path = self.root / "build.lock"
        with path.open("a+b") as owner, path.open("a+b") as contender:
            web_export.lock_build(owner)
            with self.assertRaises(OSError):
                web_export.lock_build(contender)
        with path.open("a+b") as next_build:
            web_export.lock_build(next_build)

    @unittest.skipUnless(sys.platform.startswith("linux"), "Linux host")
    def test_linux_setup_without_visual_studio(self):
        with mock.patch.dict(os.environ, {"PATH": "/usr/bin", "DXC_PATH": "/tools/dxc"}, clear=True), \
                mock.patch.object(web_export, "node_executable", return_value="/tools/node/bin/node"), \
                mock.patch("shutil.which", side_effect=lambda name: "/usr/bin/" + name):
            web_export.setup()
            paths = os.environ["PATH"].split(os.pathsep)
            self.assertIn("/tools/node/bin", paths)
            self.assertIn("/tools", paths)

    def test_selected_assets(self):
        for file in ("module.dll", "module.pdb", "Rotate.cpp", "Rotate.hpp"):
            (self.assets/file).touch()
        shutil.copyfile(self.assets/"Scenes/Orbit.json", self.assets/"Scenes/Other.json")
        web_export.stage(self.project, self.data, "Orbit")
        self.assertEqual(sorted(p.name for p in self.data.rglob("*") if p.is_file()),
                         ["Amber.png","Dial.png","Mint.png","Orbit.json","krom-project.json"])
        config = json.loads((self.data/"krom-project.json").read_text())
        self.assertEqual(config["sceneOrder"],["Orbit"])

    def test_transitive_and_dynamic_references(self):
        (self.assets/"unused.png").touch()
        (self.assets/"sound.ogg").touch()
        (self.assets/"Scripts/Rotate.cpp").write_text('play("sound.ogg");')
        (self.assets/"Sprites/a.prefab").write_text('{"material":"b.mat"}')
        (self.assets/"Sprites/b.mat").write_text('image Dial.png\nnode "a.prefab"')
        (self.assets/"Sprites/runtime.png").touch()
        (self.project/"web-assets.json").write_text('["Sprites/*.prefab","Sprites/run*.png"]')
        web_export.stage(self.project, self.data, "Orbit")
        for name in ("Sprites/a.prefab", "Sprites/b.mat", "Sprites/runtime.png", "sound.ogg"):
            self.assertTrue((self.data/"Assets"/name).exists(), name)
        self.assertFalse((self.data/"Assets/unused.png").exists())

    def test_controller_includes_model_clip_settings(self):
        scene = self.assets/"Scenes/Orbit.json"
        scene.write_text(json.dumps({"entities": [{"components": [{
            "type": "AnimationPlayerComponent", "controllerAssetPath": "motion.animctrl"
        }]}]}))
        (self.assets/"motion.animctrl").write_text(json.dumps({
            "states": [{"samples": [{"clip": "walk.glb#clip/abc"}]},
                       {"clip": "jump.gltf#clip/def"}]}))
        for model in ("walk.glb", "jump.gltf", "unused.glb"):
            (self.assets/model).touch()
            (self.assets/(model+".clips")).write_text('{"kromclips":1}')
        resources = {}
        web_export.stage(self.project, self.data, "Orbit", resources)
        self.assertEqual({p.name for p in resources if p.suffix == ".clips"},
                         {"walk.glb.clips", "jump.gltf.clips"})

    def test_no_traversal(self):
        (self.project/"web-assets.json").write_text('["../*.json"]')
        with self.assertRaisesRegex(ValueError, "Invalid asset pattern"):
            web_export.stage(self.project, self.data, "Orbit")

    def test_package_cache(self):
        source = self.assets/"Sprites/Mint.png"
        assets = {Path("Assets/Mint.png"): source}
        tool = self.root/"upstream/emscripten/tools/file_packager.py"
        tool.parent.mkdir(parents=True)
        tool.touch()
        (tool.parents[1]/"emscripten-version.txt").write_text("1")
        def pack(args, cwd, check):
            self.assertTrue(check)
            (Path(cwd)/"resources.js").write_text("loader")
            shutil.copyfile(Path(cwd)/"tree/Assets/Mint.png", Path(cwd)/args[2])
        with mock.patch.object(web_export, "SDK", self.root), mock.patch.object(
                web_export, "BUILD", self.root), mock.patch("subprocess.run", side_effect=pack) as run:
            for _ in range(2):
                web_export.package("resources", assets, self.data)
            self.assertEqual(run.call_count, 1)
            before = source.stat()
            source.write_bytes(b"x" * before.st_size)
            os.utime(source, ns=(before.st_atime_ns, before.st_mtime_ns))
            web_export.package("resources", assets, self.data)
            self.assertEqual(run.call_count, 2)
            self.assertEqual((self.data/"resources.data").read_bytes(), source.read_bytes())

    def test_preview_preserves_local_edits(self):
        index = self.data/"index.html"
        index.write_text("original")
        manifest = {"temporaryPreview": True, "files": {"index.html": web_export.file_hash(index)}}
        (self.data/"manifest.json").write_text(json.dumps(manifest))
        self.assertTrue(web_export.disposable_preview(self.data))
        index.write_text("modified")
        self.assertFalse(web_export.disposable_preview(self.data))
        index.write_text("original")
        (self.data/"notes.txt").touch()
        self.assertFalse(web_export.disposable_preview(self.data))

    def test_sdk_node_without_system_path(self):
        node = self.root/"node/1_64bit/node.exe"
        node.parent.mkdir(parents=True)
        node.touch()
        with mock.patch.object(web_export, "SDK", self.root), mock.patch("shutil.which", return_value=None):
            self.assertEqual(web_export.node_executable(), str(node))
            other = self.root/"node/2_64bit/bin/node.exe"
            other.parent.mkdir(parents=True)
            other.touch()
            (self.root/".emscripten").write_text("NODE_JS = '$CFGDIR/node/1_64bit/node.exe'")
            self.assertEqual(web_export.node_executable(), str(node))
            node.unlink()
            self.assertEqual(web_export.node_executable(), str(other))
            other.unlink()
            with self.assertRaisesRegex(RuntimeError, "Node.js"):
                web_export.node_executable()

    def test_split_packages(self):
        files = {}
        for name, size in (("c", 2), ("a", 3), ("b", 5), ("d", 9)):
            source = self.root/name
            source.write_bytes(b"x" * size)
            files[Path(name)] = source
        parts = list(web_export.package_parts(files, limit=8))
        self.assertEqual([[p.name for p in group] for group in parts], [["a", "b"], ["c"], ["d"]])
        self.assertEqual(list(web_export.package_parts({})), [])
        with mock.patch.object(web_export, "package_parts", return_value=parts), mock.patch.object(
                web_export, "package", side_effect=lambda name, *_: name+";"):
            self.assertEqual(web_export.export_packages("resources", files, self.data),
                             "resources;resources-1;resources-2;")

    def test_missing_asset(self):
        (self.assets/"Sprites/Mint.png").unlink()
        with self.assertRaisesRegex(ValueError, "missing sprite Sprites/Mint.png"):
            web_export.stage(self.project, self.data, None)

    def test_stale_registration(self):
        bindings = self.project / "generated/ScriptBindings.cpp"
        bindings.write_text(bindings.read_text().replace("speedDegPerSecond", "stale"))
        with self.assertRaisesRegex(ValueError, "Rotate.speedDegPerSecond"):
            web_export.stage(self.project, self.data, None)

    def test_missing_bindings(self):
        (self.project/"generated/ScriptBindings.cpp").unlink()
        with self.assertRaisesRegex(ValueError, "Missing generated"):
            web_export.stage(self.project, self.data, None)

    def test_unknown_scene(self):
        with self.assertRaisesRegex(ValueError, "Save the scene"):
            web_export.stage(self.project, self.data, "Unknown")


if __name__ == "__main__":
    unittest.main()
