import json
import os
import urllib.error
import urllib.request
import time
from unittest import mock
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest
import zipfile

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0,str(ROOT/"tools"))
import web_assets
import web_delivery
import web_export


class WebDelivery(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.root = Path(temp.name).resolve()
        self.folder = self.root/"Web"
        self.folder.mkdir()

    def test_browser_loader(self):
        try:
            node = web_export.node_executable()
        except RuntimeError:
            self.skipTest("Node required for JS test")
        result = subprocess.run([node, ROOT/"tests/asset_loader.cjs"], capture_output=True,
                                text=True, timeout=15)
        self.assertEqual(result.returncode,0,result.stderr)
        self.assertIn("loader passed",result.stdout)

    def test_hosting_negotiation(self):
        try:
            node = web_export.node_executable()
        except RuntimeError:
            self.skipTest("Node required for HTTP test")
        raw = b"abc"*10000
        (self.folder/"index.html").write_bytes(raw)
        for args in ([],["--brotli"]):
            server = subprocess.Popen([node, ROOT/"tools/web_host.cjs", self.folder, *args],
                stdout=subprocess.PIPE, text=True, env={**os.environ,"PORT":"0"})
            try:
                url = server.stdout.readline().strip()
                for encoding in ("br", "br;q=0"):
                    req = urllib.request.Request(url,headers={"Accept-Encoding":encoding})
                    with urllib.request.urlopen(req,timeout=10) as response:
                        self.assertEqual(response.headers.get("Vary"), "Accept-Encoding")
                        body = response.read()
                        if args and encoding == "br":
                            self.assertEqual(response.headers["Content-Encoding"],"br")
                            self.assertLess(len(body),len(raw))
                            plain = subprocess.check_output([node,"-e",
                                "process.stdout.write(require('zlib').brotliDecompressSync(require('fs').readFileSync(0)))"], input=body)
                            self.assertEqual(plain,raw)
                        else:
                            self.assertIsNone(response.headers["Content-Encoding"])
                            self.assertEqual(body,raw)
                        tag = response.headers["ETag"]
                    req.add_header("If-None-Match",tag)
                    with self.assertRaises(urllib.error.HTTPError) as cached:
                        urllib.request.urlopen(req,timeout=10)
                    with cached.exception as reply:
                        self.assertEqual(reply.code,304)
                        self.assertEqual(reply.read(),b"")
                (self.folder/"index.html").write_bytes(raw+b"!")
                with urllib.request.urlopen(req,timeout=10) as changed:
                    self.assertNotEqual(changed.headers["ETag"],tag)
                    self.assertEqual(changed.read(),raw+b"!")
                (self.folder/"index.html").write_bytes(raw)
            finally:
                server.terminate()
                server.wait(timeout=10)
                server.stdout.close()

    def test_ownership(self):
        def fake_package(name, files, folder, **kwargs):
            entries = []
            dest = folder/(name+".data")
            with dest.open("wb") as stream:
                for key, source in files.items():
                    start = stream.tell()
                    stream.write(source.read_bytes())
                    entries.append(dict(filename="/project/"+key.as_posix(),start=start,end=stream.tell()))
            return web_delivery.verify_part(dest,entries,files)

        inputs = {"Assets/Scenes/Home.json": '{"ui":"home.kui","sound":"click.wav"}',
                  "Assets/Scenes/Level.json": '{"model":"item.glb","sound":"click.wav"}',
                  "Assets/home.kui":"{}", "Assets/item.glb":"", "Assets/click.wav":"x",
                  "krom-project.json":"{}"}
        files = {}
        for name,value in inputs.items():
            dest = self.root/name
            dest.parent.mkdir(parents=True,exist_ok=True)
            dest.write_text(value)
            files[Path(name)] = dest
        graph = web_assets.inventory(self.root,dict(sceneOrder=["Home","Level"]),True)
        files[Path("Assets/Scenes/Level.json")].write_text(json.dumps(
            dict(model="item.glb",environment=dict(texturePath="/project/ibl/test.iblcache"))))
        cache = self.root/"cache"
        cache.write_bytes(b"data")
        files[Path("ibl/test.iblcache")] = cache
        plan = web_delivery.scene_packages(self.folder,files,graph,[],web_export.package_parts,fake_package)
        def contents(scene):
            return {f["filename"] for i in plan["scenes"][scene] for f in plan["packages"][i]["files"]}
        self.assertEqual(contents("Home") & contents("Level"),
                         {"/project/krom-project.json","/project/Assets/click.wav"})
        self.assertEqual(contents("Level")-contents("Home"),
                         {"/project/Assets/Scenes/Level.json","/project/Assets/item.glb","/project/ibl/test.iblcache"})
        self.assertNotEqual(graph["assets"]["item.glb"]["package"],graph["assets"]["click.wav"]["package"])

    def test_hosting(self):
        with self.assertRaisesRegex(ValueError,"index.html"):
            web_delivery.upload_zip(self.folder)
        (self.folder/"index.html").write_text("ok")
        web_delivery.upload_zip(self.folder)
        with zipfile.ZipFile(self.root/"Web.zip") as archive:
            self.assertEqual(archive.namelist(),["index.html"])
        large = self.folder/"too-large.data"
        with large.open("wb") as stream:
            stream.truncate(200000001)
        with self.assertRaisesRegex(ValueError,"200 MB"):
            web_delivery.upload_zip(self.folder)
        with zipfile.ZipFile(self.root/"Web.zip") as archive:
            self.assertEqual(archive.read("index.html"),b"ok")
        with self.assertRaisesRegex(ValueError,"source exceeds"):
            list(web_export.package_parts({Path("data"):large}))

    def test_hosting_total_limit(self):
        (self.folder/"index.html").touch()
        for i in range(3):
            with (self.folder/f"part{i}.data").open("wb") as stream:
                stream.truncate(166666667)
        with self.assertRaisesRegex(ValueError,"500 MB"):
            web_delivery.upload_zip(self.folder)
        self.assertFalse((self.root/"Web.zip").exists())

    def test_publish_and_rollback(self):
        # Actual Emscripten data layout, no CMake or graphics device required.
        if not (web_export.SDK/"upstream/emscripten/tools/file_packager.py").exists():
            self.skipTest("Local Emscripten packager unavailable")
        project = self.root/"project"
        stage = self.root/"stage"
        build = self.root/"build"
        for name in ("bin/krom.wasm","bin/krom.js","bin/krom.data","dxc.exe",
                     "dawn/Dawn-test/bin/tint.exe","dawn/LICENSE"):
            p = build/name
            p.parent.mkdir(parents=True,exist_ok=True)
            p.write_bytes(b"test")
        (build/"CMakeCache.txt").write_text(
            "dxc:FILEPATH=" + str(build/"dxc.exe") +
            "\nKROM_WEB_TINT:FILEPATH=" + str(build/"dawn/Dawn-test/bin/tint.exe"))
        (build/"bin/krom.html").write_text('<script>window.Module={}</script><script src="krom.js"></script>')
        (project/"Assets/Scenes").mkdir(parents=True)
        (project/"Assets/Scenes/Menu.json").write_text('{"image":"a.png"}')
        (project/"Assets/Scenes/Level.json").write_text('{"image":"b.png"}')
        (project/"Assets/a.png").write_bytes(b"menu")
        (project/"Assets/b.png").write_bytes(b"level")
        (project/"krom-project.json").write_text('{"sceneOrder":["Menu","Level"]}')
        stage.mkdir()
        resources, report = {}, {}
        web_export.stage(project,stage,None,resources,report)
        with mock.patch.object(web_export,"BUILD",build), mock.patch.object(web_export,"OUT",build), \
                mock.patch.object(web_export,"shader_manifest",return_value={}):
            def publish():
                return web_export.publish(project,None,False,3,stage,resources,[],[],report,True,
                                          time.perf_counter(),True)
            result = publish()
            html = (result/"index.html").read_text(encoding="utf-8")
            self.assertIn("installKromPackages(Module,",html)
            self.assertIn('src="krom.js?v=',html)
            self.assertNotIn(".data.js",html)
            self.assertEqual(len(list(result.glob("g-*.data"))),3)
            previous = (result/"manifest.json").read_bytes()
            previous_zip = result.with_suffix(".zip").read_bytes()
            with mock.patch.object(web_delivery,"upload_zip",side_effect=ValueError("test rejection")):
                with self.assertRaisesRegex(ValueError,"test rejection"):
                    publish()
            self.assertEqual(previous,(result/"manifest.json").read_bytes())
            self.assertEqual(previous_zip,result.with_suffix(".zip").read_bytes())

    def test_bad_metadata(self):
        path = self.folder/"file"
        path.write_bytes(b"hello")
        with self.assertRaisesRegex(ValueError,"Incorrect package"):
            web_delivery.verify_part(path,[dict(filename="/project/test",start=0,end=3)],{Path("test"):path})


if __name__ == "__main__":
    unittest.main()
