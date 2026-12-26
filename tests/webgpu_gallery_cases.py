"""Generate controlled WebGallery variants outside the source projects.

Use 'prepare out/gallery/cases' once, followed by 'capture' and 'measure'
with the same directory. Capture needs Chrome, Node and Playwright. The
measurement step needs NumPy.
"""
from pathlib import Path
import argparse
import copy
import json
import os
import shutil
import struct
import subprocess
import sys
import uuid
import zlib

SOURCE = Path(__file__).resolve().parents[1]/"projects/WebGallery"
CASES = {"open": ("1",2), "opaque": ("1",2), "cutout": ("1",2),
         "dark": ("7",8), "miss": ("0,2",0), "slope": ("1",2)}


def room(source, target):
    """Make a browser-only copy of the desktop fixture with the same local animation."""
    scene=Path("Assets/Scenes/Room 2.json")
    data=json.loads((source/scene).read_text(encoding="utf-8-sig"))
    actors={}
    for entity in data["entities"]:
        components=entity["components"]
        if any(c["type"]=="ScriptList" for c in components):
            raise ValueError("Expected the isolated template from prepare_room_gallery.py")
        name=next((c["name"] for c in components if c["type"]=="NameComponent"),None)
        if name in ("Camera","Cube"):
            actors[name]=actors.get(name,0)+1
            components.append({"type":"ScriptList","scripts":[
                {"class":"GalleryMotion","fields":{"camera":name=="Camera"}}]})
    if actors!={"Camera":1,"Cube":1}:
        raise ValueError(f"Unexpected motion targets {actors}")
    target.mkdir(parents=True,exist_ok=False)
    shutil.copyfile(source/"krom-project.json",target/"krom-project.json")
    shutil.copytree(source/"Assets",target/"Assets")
    shutil.copytree(SOURCE/"Assets/Scripts",target/"Assets/Scripts")
    (target/scene).write_text(json.dumps(data,indent=2),encoding="utf-8")


def capture(root):
    env=dict(os.environ,_CL_="/MP1",EMCC_CORES="2",BINARYEN_CORES="2",CMAKE_BUILD_PARALLEL_LEVEL="2",
             GALLERY_RAYS="1",GALLERY_CAMERA_X="0",GALLERY_CUBE_X="0")
    env.pop("GALLERY_EMBEDDED",None)
    for mode,(masks,debug) in CASES.items():
        folder=root/mode
        env["GALLERY_DEBUG"]=str(debug)
        subprocess.run([sys.executable,SOURCE.parents[1]/"tools/web_export.py",folder,
                        "--quality","--effects","7"],check=True,env=env)
        subprocess.run(["node",Path(__file__).with_name("webgpu_gallery.cjs"),folder/"Build/Web",
                        folder/"capture",masks,"1"],check=True,env=env)


def holes(path):
    # Synthetic test texture with exact transparent holes, no color conversion.
    def chunk(tag, data):
        return struct.pack(">I",len(data))+tag+data+struct.pack(">I",zlib.crc32(tag+data))
    # Opposite faces of the thin box have mirrored UVs. Both sides of a
    # physical hole must be transparent along the same ray.
    pixels = b"".join(b"\0"+b"".join(bytes((255,255,255,255*((min(x,63-x)//8+min(y,63-y)//8)%2)))
                        for x in range(64)) for y in range(64))
    path.write_bytes(b"\x89PNG\r\n\x1a\n" +
        chunk(b"IHDR",struct.pack(">IIBBBBB",64,64,8,6,0,0,0)) +
        chunk(b"IDAT",zlib.compress(pixels)) + chunk(b"IEND",b""))


def component(entity, name):
    return next(c for c in entity["components"] if c["type"]==name+"Component")


def variant(folder, mode):
    folder.mkdir(parents=True,exist_ok=False)
    shutil.copyfile(SOURCE/"krom-project.json",folder/"krom-project.json")
    shutil.copytree(SOURCE/"Assets",folder/"Assets")
    path=folder/"Assets/Scenes/Gallery.json"
    data=json.loads(path.read_text())
    entities={component(e,"Name")["name"]:e for e in data["entities"]}
    if mode in ("open","opaque","cutout"):
        # All three see exactly the same receiver. The screen is above the
        # camera's field of view, but shades the visible wall and floor.
        plate=copy.deepcopy(entities["Post"])
        plate.update(entityId=2561,entityIndex=10)
        component(plate,"Name")["name"]="Overhead"
        component(plate,"Guid")["guid"]=str(uuid.uuid5(uuid.NAMESPACE_URL,"gallery/overhead"))
        component(plate,"EditorHierarchy")["order"]=9
        component(plate,"Transform").update(localPosition=[-1.6,4.8,.4],localScale=[2.5,.02,2.5])
        component(plate,"Mesh")["castShadows"]=mode!="open"
        component(plate,"Material")["slots"][0]["materialAssetPath"]="Materials/Overhead.mat"
        material="template pbr-lit\ncastShadows true\nbaseColorFactor 1 1 1 1\n"
        if mode=="cutout":
            holes(folder/"Assets/Materials/Holes.png")
            material+="alphaMode mask\nalphaCutoff 0.5\nbaseColorTexture Materials/Holes.png\n"
        (folder/"Assets/Materials/Overhead.mat").write_text(material)
        data["entities"].append(plate)
        data["entityCount"]=len(data["entities"])
    elif mode=="dark":
        component(entities["Sun"],"Light")["intensity"]=0
        data["environment"]=dict(enableIBL=False,ambientIntensity=0,ambientColor=[0,0,0],exposureEv=0)
        component(entities["Camera"],"Camera").update(backgroundMode=0,clearColor=[0,0,0,1])
    elif mode=="slope":
        component(entities["Floor"],"Transform")["localRotation"]=[.052335956,0,0,.998629535]
        component(entities["Sun"],"Light").update(shadowMaxDistance=13,shadowCascadeLambda=.08)
    elif mode=="miss":
        # No valid SSR receivers. The whole canvas must match with SSR on/off.
        # Ensure a nonzero specular environment, otherwise this test is vacuous.
        env=folder/"Assets/Textures/sky2.hdr"
        env.parent.mkdir(exist_ok=True)
        shutil.copyfile(SOURCE.parent/"DemoProject/Assets/Textures/sky2.hdr",env)
        data["environment"]=dict(enableIBL=True,texturePath="Textures/sky2.hdr",showSkybox=False,
                                 removeSunFromLighting=True,exposureMode="fixed",exposureEv=0,iblIntensity=1)
        for mat in (folder/"Assets/Materials").glob("*.mat"):
            lines=mat.read_text().splitlines()
            mat.write_text("\n".join("roughnessFactor 1" if x.startswith("roughnessFactor") else x for x in lines)+"\n")
    path.write_text(json.dumps(data,indent=2)+"\n")


def measure(root):
    import numpy as np
    def rgb(name,mask):
        file=root/name/"capture"/mask/"960x540.rgba"
        return np.memmap(file,dtype=np.uint8,mode="r",shape=(540,960,4))[:,:,:3]
    open_mask=rgb("open","001")[:,:,0].astype(int)
    opaque=rgb("opaque","001")[:,:,0].astype(int)
    cutout=rgb("cutout","001")[:,:,0].astype(int)
    shadowed=open_mask-opaque>200
    print("Off-camera shadow pixels",int(shadowed.sum()))
    assert shadowed.sum()>500, "Off-camera caster was culled"
    fraction=float((cutout[shadowed]>128).mean())
    print("Cutout open fraction",fraction)
    assert .25<fraction<.75, "Cutout and silhouette disagree"
    assert np.array_equal(rgb("miss","000"),rgb("miss","010")), "SSR miss changed scene color"
    assert rgb("dark","111")[80:500,220:740].max()<3, "Light in dark room"
    plane=rgb("slope","001")[475:,455:580,0]
    assert np.mean(plane>250)>.9, "Self-shadowing on inclined receiver"


if __name__=="__main__":
    parser=argparse.ArgumentParser(description=__doc__)
    parser.add_argument("command",choices=["prepare","capture","measure","room"])
    parser.add_argument("root",type=Path)
    parser.add_argument("--source",type=Path,help="Prepared desktop Room 2 template")
    args=parser.parse_args()
    if args.command=="room":
        if not args.source:
            parser.error("room requires --source")
        room(args.source,args.root)
    elif args.command=="prepare":
        for name in CASES:
            variant(args.root/name,name)
    elif args.command=="capture":
        capture(args.root)
    else:
        measure(args.root)
