"""Exercise web packaging without a browser or SDK. Run from repository root."""
import json
from pathlib import Path
import shutil
import sys
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tools"))
import web_export


class ExportTests(unittest.TestCase):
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

    def test_selected_assets(self):
        for file in ("module.dll", "module.pdb", "Rotate.cpp", "Rotate.hpp"):
            (self.assets/file).touch()
        shutil.copyfile(self.assets/"Scenes/Orbit.json", self.assets/"Scenes/Other.json")
        web_export.stage(self.project, self.data, "Orbit")
        self.assertEqual(sorted(p.name for p in self.data.rglob("*") if p.is_file()),
                         ["Amber.png","Dial.png","Mint.png","Orbit.json","krom-project.json"])
        config = json.loads((self.data/"krom-project.json").read_text())
        self.assertEqual(config["sceneOrder"],["Orbit"])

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
