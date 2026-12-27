"""CPU encoder and real archive integration, no graphics device or build required."""
from pathlib import Path
import json
import os
import struct
import subprocess
import sys
import tempfile
import unittest
from unittest import mock

ROOT=Path(__file__).resolve().parents[1]
sys.path.insert(0,str(ROOT/"tools"))
import asset_pack
import gpu_textures as gpu
import web_delivery
import web_export

TOOL=Path(os.environ.get("KROM_TEXTURE_ENCODER",ROOT/"out/desktop/bin/krom_texture_encoder.exe"))


def tga(width,height,rgba):
    header=struct.pack("<BBB5xHHHHBB",0,0,2,0,0,width,height,32,40)
    return header+bytes([rgba[2],rgba[1],rgba[0],rgba[3]])*(width*height)


class TextureTest(unittest.TestCase):
    def setUp(self):
        temp=tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.root=Path(temp.name)
        self.project=self.root/"project"
        self.assets=self.project/"Assets"
        (self.assets/"Scenes").mkdir(parents=True)
        (self.assets/"Scenes"/"A.json").write_text('{"material":"surface.mat"}')
        (self.assets/"surface.mat").write_text("baseColorTexture surface.tga\nnormalTexture bump.tga\n")
        (self.assets/"surface.tga").write_bytes(tga(8,8,[50,100,150,255]))
        (self.assets/"bump.tga").write_bytes(tga(8,8,[128,128,255,255]))
        (self.project/"krom-project.json").write_text('{"sceneOrder":["A"]}')
        env=mock.patch.dict(os.environ,KROM_TEXTURE_CACHE=str(self.root/"cache"))
        env.start()
        self.addCleanup(env.stop)

    def test_protect_alpha_slots_and_sprite_uses(self):
        for mode in ("mask","blend"):
            (self.assets/"surface.mat").write_text(f"alphaMode {mode}\nalphaCutoff 1\nbaseColorTexture surface.tga\n")
            uses=gpu.roles(self.assets,{"surface.mat":{},"surface.tga":{}},{"surface.tga":"color"})
            self.assertEqual(uses["surface.tga"],{"original"})
        (self.assets/"surface.mat").write_text("baseColorTexture surface.tga\n")
        uses=gpu.roles(self.assets,{"surface.mat":{},"surface.tga":{},
                      "hud.ui":{"dependencies":["surface.tga"]}}, {})
        self.assertIn("original",uses["surface.tga"])

    def test_graph(self):
        slots=list(gpu.material_slots('graphOutputs 1 0 2 3\n'
            'graphNode 1 0 0 0 1 1 1 0 0 "a b.png" 0\n'
            'graphNode 2 0 0 0 1 1 1 0 0 "n.png" 0\n'
            'graphNode 3 0 0 0 1 1 1 0 0 "a b.png" 0\n'))
        self.assertEqual(slots,[("a b.png","color"),("n.png","normal"),("a b.png","linear")])

    @unittest.skipUnless(TOOL.exists(),"Build krom_texture_encoder for native integration")
    def test_four_profiles(self):
        for codec in ("raw","loose"):
            for enable in (False,True):
                stage=self.root/(codec+str(enable))
                report=asset_pack.export(self.project,stage,codec=codec,gpu=enable,encoder=TOOL)
                prepared=[f for f in report["assets"].values() if "gpuBytes" in f]
                self.assertEqual(sorted(f["format"] for f in prepared),["BC5_UNORM","BC7_SRGB"] if enable else [])
                self.assertEqual(len(report["packages"])>0,codec=="raw")
                if codec=="loose":
                    self.assertEqual((stage/"Content/surface.tga").read_bytes(),(self.assets/"surface.tga").read_bytes())
                for item in prepared:
                    self.assertEqual(item["gpuBytes"],112)
                    self.assertEqual(item["sourceGpuBytes"],340)
        (self.project/"texture-import.json").write_text('{"surface.tga":"original"}')
        report=asset_pack.export(self.project,self.root/"optout",codec="loose",gpu=True,encoder=TOOL)
        self.assertEqual(report["assets"]["surface.tga"]["variants"],["original"])

    @unittest.skipUnless(TOOL.exists(),"Build krom_texture_encoder for native integration")
    def test_mips_and_rejection(self):
        out=self.root/"image.kbc"
        src=self.root/"image.tga"
        for w,h,size in ((1,1,16),(3,5,64),(9,7,144),(8,8,112)):
            src.write_bytes(tga(w,h,[128,128,255,255]))
            for role in gpu.ROLES:
                command=[TOOL,role,src,out]
                subprocess.run(command,check=True)
                self.assertEqual(gpu.inspect(out,role)["gpuBytes"],size)
                first=out.read_bytes()
                subprocess.run(command,check=True)
                self.assertEqual(first,out.read_bytes())
                out.write_bytes(first[:-1])
                with self.assertRaises(ValueError):
                    gpu.inspect(out,role)
        for rgba in ([128,128,0,255],[128,128,255,0],[0,0,255,255]):
            src.write_bytes(tga(8,8,rgba))
            self.assertEqual(subprocess.run([TOOL,"normal",src,out]).returncode,2)

    @unittest.skipUnless(TOOL.exists(),"Build krom_texture_encoder for native integration")
    def test_alternatives(self):
        report=asset_pack.export(self.project,self.root/"stage",codec="loose",gpu=True,encoder=TOOL)
        folder=self.root/"stage/Content"
        def package(name,part,folder,**kwargs):
            return dict(url=name,files=[key.as_posix() for key in part])
        for eager in (True,False):
            files={Path("Assets")/key:folder/key for key in report["assets"]}
            plan=web_delivery.scene_packages(folder,files,report,[],web_export.package_parts,package,eager)
            self.assertTrue(plan["gpu"])
            modes={p.get("mode"):p["files"] for p in plan["packages"]}
            self.assertEqual(modes["bc"],modes["original"])
            self.assertNotIn("Assets/surface.tga",modes[None])


if __name__=="__main__":
    unittest.main()
