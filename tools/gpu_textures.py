"""Prepare optional per-material GPU payloads. Originals always stay available on desktop."""
import collections
import hashlib
import json
import os
import re
from pathlib import Path
import shlex
import struct
import subprocess
import tempfile
import zlib

from web_assets import sha

HEADER = struct.Struct("<8s6I4f")
ROLES = ("color","linear","normal")
SLOTS = {"baseColorTexture":"color","emissiveTexture":"color","normalTexture":"normal",
         "metallicRoughnessTexture":"linear","occlusionTexture":"linear"}
ROOT = Path(__file__).resolve().parents[1]


def material_slots(source):
    nodes, outputs = {}, []
    for line in source.splitlines():
        key, _, value = line.strip().partition(" ")
        if key in SLOTS and value.strip():
            yield value.strip().strip('"'), SLOTS[key]
        elif key == "graphOutputs":
            outputs = [int(x) for x in value.split()]
        elif key == "graphNode":
            parts = shlex.split(value)
            if len(parts)>=10:
                nodes[int(parts[0])] = (int(parts[1]),parts[9],
                    [int(parts[2]),int(parts[3]),int(parts[10]) if len(parts)>10 else 0])
    # A computed normal (e.g. RNM) uses a separate shader path. Leave its inputs RGB.
    seen = set()
    def visit(i, role):
        if not i or (i,role) in seen or i not in nodes:
            return
        seen.add((i,role))
        kind,path,inputs = nodes[i]
        if kind == 0:
            yield path,role
            return
        for n,child in enumerate(inputs):
            child_role = "original" if role=="normal" or kind==18 else role
            if (kind==22 and n==1) or (kind==5 and n==2):
                child_role="original"
            yield from visit(child,child_role)
    for i,role in enumerate(("color","color","normal","linear","linear","linear",
                             "original","linear","original","original","original","original","linear")):
        if i<len(outputs) and i!=9:
            yield from visit(outputs[i],role)


def roles(root, records, overrides):
    uses = collections.defaultdict(set)
    keys = {k.casefold():k for k in records}
    for key,record in records.items():
        if {"dynamic SetUiImage","dynamic SetSpriteImage"} & set(record.get("reasons",())):
            uses[key].add("original")
        if key.lower().endswith((".mat",".material",".kmat")):
            source=(root/key).read_text(encoding="utf-8-sig")
            # Mode 6 endpoint p-bits can round 255 alpha down to 254 even in
            # completely opaque images. A cutoff of 1 would then discard pixels.
            alpha=bool(re.search(r"(?m)^\s*alphaMode\s+(mask|blend)\b",source))
            for name,role in material_slots(source):
                canonical=keys.get(name.replace("\\","/").casefold())
                if canonical:
                    uses[canonical].add("original" if alpha and role=="color" else role)
        elif key.lower().endswith((".sprite",".kui",".ui",".font",".atlas",".tileset",".tilemap")):
            for dep in record["dependencies"]:
                uses[dep].add("original")
        elif key.lower().endswith(".gltf"):
            gltf=json.loads((root/key).read_text(encoding="utf-8-sig"))
            for mat in gltf.get("materials",[]):
                for slot,role in SLOTS.items():
                    entry=mat.get("pbrMetallicRoughness",{}).get(slot,mat.get(slot))
                    if not entry:
                        continue
                    image=gltf["images"][gltf["textures"][entry["index"]]["source"]]
                    if "uri" in image and not image["uri"].startswith("data:"):
                        path=(root/key).parent/image["uri"]
                        if path.resolve().is_relative_to(root):
                            name=keys.get(path.resolve().relative_to(root).as_posix().casefold())
                            if name:
                                mask=slot=="baseColorTexture" and mat.get("alphaMode","OPAQUE")!="OPAQUE"
                                uses[name].add("original" if mask else role)
    for name,value in overrides.items():
        if name not in records:
            continue
        if value not in (*ROLES,"original"):
            raise ValueError(f"Unknown texture import mode for {name}: {value}")
        if "original" not in uses[name]:
            uses[name]={value}
    return uses


def inspect(path, role):
    with path.open("rb") as f:
        tag,kind,w,h,levels,_,crc,*mean=HEADER.unpack(f.read(HEADER.size))
        if (tag!=b"KROMBC\x01\x00" or kind!=ROLES.index(role)+1 or
                not 0<w<=16384 or not 0<h<=16384 or levels!=max(w,h).bit_length()):
            raise ValueError("Invalid GPU texture header")
        size=raw=0
        for i in range(levels):
            x,y=max(1,w>>i),max(1,h>>i)
            size+=((x+3)//4)*((y+3)//4)*16
            raw+=x*y*4
        if path.stat().st_size!=HEADER.size+size or zlib.crc32(f.read())!=crc:
            raise ValueError("Invalid GPU texture payload")
    return dict(width=w,height=h,levels=levels,sourceGpuBytes=raw,gpuBytes=size,
                format={"color":"BC7_SRGB","normal":"BC5_UNORM","linear":"BC7_UNORM"}[role])


def prepare(project, root, report, encoder=None, cache=None, web=False):
    default = "out/desktop/bin/krom_texture_encoder.exe" if os.name == "nt" else "out/linux/bin/krom_texture_encoder"
    encoder = Path(encoder or os.environ.get("KROM_TEXTURE_ENCODER") or ROOT/default).resolve()
    if not encoder.is_file():
        raise ValueError("Build krom_texture_encoder or pass --texture-encoder <path>")
    cache = Path(cache or os.environ.get("KROM_TEXTURE_CACHE") or Path(os.environ.get("LOCALAPPDATA",tempfile.gettempdir()))/"KROM"/"texture-cache")
    cache.mkdir(parents=True,exist_ok=True)
    records=report["assets"]
    options=project/"texture-import.json"
    overrides=json.loads(options.read_text(encoding="utf-8-sig")) if options.is_file() else {}
    encoder_id=sha(encoder)
    generated={}
    report["textureEncoder"]=dict(sha256=encoder_id,quality="bc7-p32-bc5-hq",mips="krom-v1")
    for name,uses in sorted(roles(root,records,overrides).items()):
        entry=records[name]
        entry["textureRoles"]=sorted(uses)
        if "original" in uses or (web and len(uses)>1) or Path(name).suffix.lower() not in (".png",".jpg",".jpeg",".tga",".bmp"):
            entry["textureFallback"]="protected or ambiguous use"
            continue
        for role in sorted(uses):
            identity=[entry["sha256"],role,report["textureEncoder"],report["profile"],sha(Path(__file__))]
            key=hashlib.sha256(json.dumps(identity,sort_keys=True).encode()).hexdigest()
            target=cache/(key+".kbc")
            info=None
            if target.is_file():
                try:
                    info=inspect(target,role)
                except (ValueError,struct.error):
                    pass
            if not info:
                with tempfile.TemporaryDirectory(dir=cache) as tmp:
                    staged=Path(tmp)/"texture.kbc"
                    print(f"KROM GPU: {name} ({role})",flush=True)
                    result=subprocess.run([encoder,role,root/name,staged],stdout=subprocess.PIPE)
                    if result.returncode==2:
                        entry["textureFallback"]=result.stdout.decode(errors="replace").strip().splitlines()[-1]
                        continue
                    result.check_returncode()
                    info=inspect(staged,role)
                    if sha(root/name)!=entry["sha256"]:
                        raise ValueError("Texture changed during export: "+name)
                    staged.replace(target)
            if info["gpuBytes"]>=info["sourceGpuBytes"] or (web and (info["width"]%4 or info["height"]%4)):
                entry["textureFallback"]="no saving or unaligned WebGPU dimensions"
                continue
            variant=name+"."+role+".kbc"
            if variant in records:
                raise ValueError("GPU texture output collision: "+variant)
            entry["variants"].append(variant)
            generated[variant]=target
            records[variant]=dict(sha256=sha(target),sourceBytes=0,exportBytes=target.stat().st_size,
                role=role,variants=[info["format"]],dependencies=[name],scenes=entry["scenes"],
                group=entry["group"],package="loose",reasons=["prepared GPU texture"],cacheKey=key,**info)
    return generated
