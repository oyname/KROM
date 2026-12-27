"""Generate disposable cross-language fixtures for the Windows reader."""
from pathlib import Path
import subprocess
import sys
import tempfile

sys.path.insert(0,str(Path(__file__).resolve().parents[1]/"tools"))
import asset_pack as pak

exe = Path(sys.argv[1]).resolve()
with tempfile.TemporaryDirectory() as tmp:
    codecs = ["raw"]
    try:
        pak.zstd()
        codecs.append("zstd")
    except (RuntimeError, OSError):
        pass
    for codec in codecs:
        for size in pak.SIZES:
            # Save files live beside Content, so each process needs its own project root.
            folder = Path(tmp)/f"{codec}-{size}"/"Content"
            folder.mkdir(parents=True)
            (folder/"shadow").touch()
            (folder/"source").write_bytes(b"abc"*700000)
            (folder/"empty-source").touch()
            files = {"data/Ä天空.bin": folder/"source", "empty": folder/"empty-source"}
            package = folder/("a"*64+".pak")
            with package.open("wb") as stream:
                pak.encode(stream,files,size,codec)
            for letter, index in [("c",-1), ("d",42)]:
                data = bytearray(package.read_bytes())
                data[index] ^= 32
                (folder/(letter*64+".pak")).write_bytes(data)
            subprocess.run([exe],cwd=folder,check=True)
