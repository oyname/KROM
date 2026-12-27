import unittest.mock
from pathlib import Path
import random
import struct
import sys
import tempfile
import unittest
from zlib import crc32

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT/"tools"))
import asset_pack as pak


class Pack(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.root = Path(temp.name)
        self.path = self.root/"pack.pak"
        self.files = {}
        for name, data in [("a", b""), ("img/Ä天空.bin", b"xyz"*400000),
                           ("z", random.Random(42).randbytes(300000))]:
            source = self.root/name
            source.parent.mkdir(exist_ok=True)
            source.write_bytes(data)
            self.files[name] = source

    def write(self, files=None, codec="raw", size=262144):
        with self.path.open("wb") as stream:
            pak.encode(stream, self.files if files is None else files, size, codec)
        return self.path.read_bytes()

    def compare(self, codec):
        for size in pak.SIZES:
            data = self.write(codec=codec, size=size)
            sizes, _, reads = pak.verify(self.path, sources=self.files)
            self.assertEqual(len(reads), (1500000+size-1)//size)
            self.assertEqual(sum(sizes.values()), pak.HEADER.unpack_from(data)[3]-pak.HEADER.size)
            self.assertEqual(data, self.write(dict(reversed(self.files.items())), codec, size))
            if codec == "zstd":
                self.assertLess(len(data), 400000)

    def test_raw(self):
        self.compare("raw")
        self.write({})
        self.assertEqual(pak.verify(self.path)[0], {})

    def test_zstd(self):
        try:
            pak.zstd()
        except (RuntimeError, OSError):
            self.skipTest("Zstd unavailable")
        self.compare("zstd")

    def test_conflicts(self):
        for names in (["a", "a"], ["A", "a"], ["Ä", "ä"], ["b/c", "B"], ["x", "x/y"], ["/evil"],
                      ["../p"], ["a\\b"], ["C:/windows"], ["a/."], ["a"*1025], [""]):
            with self.assertRaises(ValueError):
                pak.validate(names)
        with unittest.mock.patch.object(pak, "MAX_FILE", 1), self.assertRaises(ValueError):
            self.write()

    def test_corruption(self):
        data = self.write()
        for i in [0, 8, 24, 42, -1, -30]:
            bad = bytearray(data)
            bad[i] ^= 0x20
            self.path.write_bytes(bad)
            with self.assertRaises(ValueError):
                pak.verify(self.path)
        for end in [0, 12, 32600, len(data)-1]:
            self.path.write_bytes(data[:end])
            with self.assertRaises(ValueError):
                pak.verify(self.path)
        # Recompute the index checksum to exercise structural checks too.
        pos = pak.HEADER.unpack_from(data)[3]
        for index in (pos, pos+8, len(data)-pak.BLOCK.size):
            bad = bytearray(data)
            struct.pack_into("<Q", bad, index, (1<<64)-1)
            struct.pack_into("<I", bad, 36, crc32(bad[pos:], crc32(bad[:36])))
            self.path.write_bytes(bad)
            with self.assertRaises(ValueError):
                pak.verify(self.path)

    def test_loose_reference(self):
        import json
        src = ROOT/"projects/WebOrbit"
        loose = self.root/"reference"
        report = pak.export(src, loose, codec="loose")
        config = json.loads((loose/"krom-project.json").read_text())
        self.assertNotIn("assetPackages",config)
        self.assertEqual(config["assetRoot"],"Content")
        self.assertEqual(report["packages"],[])
        for name, item in report["assets"].items():
            self.assertEqual((loose/"Content"/name).read_bytes(),(src/"Assets"/name).read_bytes())
            self.assertEqual(item["package"],"loose")

    def test_verified_cache(self):
        src = ROOT/"projects/WebOrbit"
        first, second = self.root/"one", self.root/"two"
        report = pak.export(src, first, codec="raw")
        packages = list((first/"Content").glob("*.pak"))
        self.assertEqual(len(packages), 1)
        old = packages[0].read_bytes()
        cached = pak.export(src, second, first/"Content", codec="raw")
        self.assertTrue(cached["packages"][0]["cacheHit"])
        packages[0].write_bytes(b"bad")
        repaired = pak.export(src, second, first/"Content", codec="raw")
        self.assertFalse(repaired["packages"][0]["cacheHit"])
        self.assertEqual(old, (second/"Content"/packages[0].name).read_bytes())
        self.assertEqual(report["assets"], repaired["assets"])


if __name__ == "__main__":
    unittest.main()
