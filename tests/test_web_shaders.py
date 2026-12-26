"""Check offline DXC -> Tint conversion. Run after configuring out/web."""
from pathlib import Path
import hashlib
import json
import re
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
OUT = ROOT / "out"
cache = (OUT/"web/CMakeCache.txt").read_text(encoding="utf-8")
dxc = Path(re.search(r"^dxc:FILEPATH=(.*)$",cache,re.M)[1])
dawn = Path(re.search(r"^KROM_DAWN_ROOT:PATH=(.*)$",cache,re.M)[1])
tint, = dawn.glob("Dawn-*/bin/tint.exe")


def sha(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def compile_shader(src, folder):
    name = src.stem
    stage = name.split(".")[-1]
    spv = folder/(name+".spv")
    wgsl = folder/(name+".wgsl")
    subprocess.run([dxc,"-spirv","-E","main","-T",stage+"_6_0","-I",ROOT/"shaders",
                    "-fvk-t-shift","16","0","-fvk-s-shift","40","0",
                    "-fvk-u-shift","48","0","-Fo",spv,src],check=True)
    subprocess.run([tint,spv,"-o",wgsl],check=True)
    text = wgsl.read_text()
    bindings = re.findall(r"@group\((\d+)u?\)\s+@binding\((\d+)u?\)",text)
    if len(set(bindings)) != len(bindings) or any(g!="0" for g,b in bindings):
        raise ValueError(f"{name}: ambiguous shader bindings {bindings}")
    print(name, bindings)
    return dict(hlsl=sha(src),wgsl=sha(wgsl),bindings=bindings)


def main():
    report = {"dxc":sha(dxc),"tint":sha(tint),"shaders":{}}
    with tempfile.TemporaryDirectory(dir=OUT) as work:
        folder = Path(work)
        files = [ROOT / "shaders" / (name+".hlsl") for name in
                 ("quad_unlit.vs","quad_unlit.ps","fullscreen.vs","passthrough.ps",
                  "web_forward.vs","web_forward.ps")]
        # Keep the canonical sprite source in one place.
        sprite = (ROOT/"addons/sprite2d/SpriteRenderer.cpp").read_text(encoding="utf-8")
        for stage, var in (("vs","kVertexShader"),("ps","kFragmentShader")):
            source = sprite.split(var+' = R"(',1)[1].split(')";',1)[0]
            filename = folder/f"sprite.{stage}.hlsl"
            filename.write_text(source,encoding="utf-8")
            files.append(filename)
        for src in files:
            report["shaders"][src.stem] = compile_shader(src,folder)
        for variant in ("shadow", "surface"):
            for stage in ("vs","ps"):
                name = f"web_{variant}.{stage}"
                flags = ("#define VERTEX\n" if stage=="vs" else "") + ("#define SHADOW\n" if variant=="shadow" else "")
                src = folder/(name+".hlsl")
                src.write_text(flags+(ROOT/"shaders/web_surface.hlsl").read_text())
                report["shaders"][name] = compile_shader(src,folder)
        post = ROOT/"shaders/web_lighting.wgsl"
        subprocess.run([tint,post,"-o",folder/"lighting.wgsl"],check=True)
        report["shaders"][post.stem] = {"wgsl": sha(post)}
    (OUT/"web/shader-tests.json").write_text(json.dumps(report,indent=2))


if __name__ == "__main__":
    main()
