import json
from pathlib import Path
import struct
import sys
import tempfile
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[1]/"tools"))
import web_assets


class Inventory(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.root = Path(temp.name).resolve()
        self.data = self.root/"Assets"
        self.config = dict(sceneOrder=["Assets\\Scenes\\B.json", "A", "X"], buildExclude=["X"])
        self.file("Scenes/A.json", '{"prefab":"a.prefab","ui":"menu.kui"}')
        self.file("Scenes/B.json", '{"sprite":"hero.sprite","audio":"ping.wav"}')
        self.file("Scenes/X.json")
        self.file("hero.sprite", '{"texture":"icon.png"}')
        self.file("menu.kui", '{"font":"font.ttf","image":"icon.png"}')
        self.file("a.prefab", '{"mat":"m.mat","controller":"c.animctrl"}')
        self.file("m.mat", 'graphNode 3 "red.png" 1\ntexture green.png')
        self.file("c.animctrl", '{"id":"model/a.gltf#clip/abc"}')
        self.file("model/a.gltf", '{"images":[{"uri":"a%20b.png"}],"buffers":[{"uri":"data:type;base64,IA=="},{"uri":"mesh.bin"}]}')
        for name in ("font.ttf", "icon.png", "ping.wav", "model/a b.png", "model/mesh.bin",
                     "green.png", "red.png", "model/a.gltf.clips", "unused.png", "exclude.dll"):
            self.file(name)

    def file(self, name, text="{}"):
        path = self.data/name
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_text(text, encoding="utf-8")
        return path

    def test_graph(self):
        for web in (True, False):
            result = web_assets.inventory(self.root, self.config, web)
            self.assertEqual(result["sceneOrder"], ["B", "A"])
            files = result["assets"]
            self.assertEqual(files["model/a.gltf"]["dependencies"],
                             ["model/a b.png", "model/a.gltf.clips", "model/mesh.bin"])
            self.assertEqual(files["m.mat"]["dependencies"], ["green.png", "red.png"])
            self.assertEqual(files["icon.png"]["scenes"], ["B", "A"])
            self.assertEqual(files["font.ttf"]["scenes"], ["A"])
            self.assertEqual(files["ping.wav"]["scenes"], ["B"])
            self.assertEqual(files["model/mesh.bin"]["group"], files["Scenes/A.json"]["group"])
            self.assertNotIn("Scenes/X.json", files)
            self.assertNotIn("exclude.dll", files)
            self.assertEqual("unused.png" in files, not web)

    def test_dynamic_and_glb(self):
        text = b'{"buffers":[{"byteLength":4}],"images":[{"uri":"icon.png"}]}'
        self.file("file.glb").write_bytes(struct.pack("<4sIIII", b"glTF", 2, len(text)+20,
                                                      len(text), 0x4e4f534a) + text)
        self.file("Scripts/Foo.cpp", 'struct Foo { void run(){LoadTexture("image/" + name + ".png");} };')
        self.file("Scenes/B.json", json.dumps(dict(type="ScriptList", scripts=[dict(**{"class":"Foo"})],
                                                   model="file.glb")))
        result = web_assets.inventory(self.root, self.config, True)
        self.assertIn("dynamic LoadTexture", result["assets"]["unused.png"]["reasons"])
        self.assertEqual(result["assets"]["file.glb"]["dependencies"], ["icon.png"])

    def test_script_destinations_stay_lazy(self):
        self.file("Scenes/B.json", '{"type":"ScriptList","scripts":[{"class":"Demo"}]}')
        self.file("Scripts/Demo.cpp", 'struct Demo {void run() { ctx.LoadScene("Scenes/A.json");'
                  'ctx.PlayOneShotAt(clip, pos); ctx.SetUiImage("target", name); }};')
        graph = web_assets.inventory(self.root,self.config,True)["assets"]
        self.assertEqual(graph["Scenes/A.json"]["scenes"],["A"])
        self.assertEqual(graph["font.ttf"]["scenes"],["A"])
        self.assertIn("dynamic PlayOneShotAt", graph["ping.wav"]["reasons"])
        self.assertIn("dynamic SetUiImage", graph["red.png"]["reasons"])

    def test_excluded_order_does_not_fall_back(self):
        with self.assertRaises(ValueError):
            web_assets.inventory(self.root, dict(sceneOrder=["X"], buildExclude=["X"]))


if __name__ == "__main__":
    unittest.main()
