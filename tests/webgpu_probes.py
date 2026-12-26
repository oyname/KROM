"""Generate and validate the WebGallery transition fixtures in an isolated folder."""
import argparse
import copy
import json
from pathlib import Path
import shutil
import struct
import uuid

from webgpu_gallery_cases import SOURCE, component

NAMES = ["Switch", "Sweep", "Skin", "Divider", "Chart", "Mirror", "Spot", "Point"]
GREYS = [0, .018, .18, .5, 1, 2, 8]


def skin_model(path, fixed=False):
    original=path.read_bytes()
    size=struct.unpack_from("<I",original,12)[0]
    model=json.loads(original[20:20+size])
    buffer=bytearray(original[28+size:])
    mesh=model["meshes"][0]["primitives"][0]
    position=model["accessors"][mesh["attributes"]["POSITION"]]
    start=model["bufferViews"][position["bufferView"]]["byteOffset"]
    count=position["count"]
    top=[struct.unpack_from("<f",buffer,start+i*12+4)[0]>0 for i in range(count)]
    if fixed:
        # Move only the upper-left edge inward. The bottom corners and
        # stationary top-right edge keep all six AABB extrema unchanged.
        top=[upper and struct.unpack_from("<f",buffer,start+i*12)[0]<0 for i,upper in enumerate(top)]
    for name,kind,values in (
            ("JOINTS_0",5121,b"".join(bytes((int(upper),0,0,0)) for upper in top)),
            ("WEIGHTS_0",5126,struct.pack("<4f",1,0,0,0)*count)):
        model["bufferViews"].append(dict(buffer=0,byteOffset=len(buffer),byteLength=len(values)))
        buffer.extend(values)
        mesh["attributes"][name]=len(model["accessors"])
        model["accessors"].append(dict(bufferView=len(model["bufferViews"])-1,
                                       componentType=kind,count=count,type="VEC4"))
    model["buffers"][0]["byteLength"]=len(buffer)
    model["nodes"][0]["skin"]=0
    model["nodes"].extend([dict(name="Lower",children=[2]),dict(name="Upper")])
    model["scenes"][0]["nodes"].append(1)
    model["skins"]=[dict(joints=[1,2],skeleton=1)]
    data=json.dumps(model).encode()
    data+=b" "*(-len(data)%4)
    path.with_name("Fixed.glb" if fixed else "Skin.glb").write_bytes(struct.pack("<4sIII4s",b"glTF",2,28+len(data)+len(buffer),
        len(data),b"JSON")+data+struct.pack("<I4s",len(buffer),b"BIN\0")+buffer)


def dense_model(path, count):
    """Split longest edges of the gallery box without changing its surface."""
    from collections import deque
    raw=path.read_bytes()
    size=struct.unpack_from("<I",raw,12)[0]
    model=json.loads(raw[20:20+size])
    formats=("<3f","<3f","<2f","<I")
    arrays=[]
    for view,fmt in zip(model["bufferViews"],formats):
        begin=28+size+view["byteOffset"]
        arrays.append(list(struct.iter_unpack(fmt,raw[begin:begin+view["byteLength"]])))
    tris=deque(zip(*[iter(v[0] for v in arrays.pop())]*3))
    vertices=arrays[0]
    while len(tris)<count:
        t=tris.popleft()
        def distance(i):
            return sum((a-b)**2 for a,b in zip(vertices[t[i]],vertices[t[(i+1)%3]]))
        i=max(range(3),key=distance)
        a,b,c=t[i:]+t[:i]
        mid=len(vertices)
        for arr in arrays:
            arr.append(tuple((p+q)*.5 for p,q in zip(arr[a],arr[b])))
        tris.extend(((a,mid,c),(mid,b,c)))
    arrays.append([(v,) for tri in tris for v in tri])
    buffer=bytearray()
    for arr,fmt,view,acc in zip(arrays,formats,model["bufferViews"],model["accessors"]):
        view.update(byteOffset=len(buffer),byteLength=len(arr)*struct.calcsize(fmt))
        acc["count"]=len(arr)
        for item in arr:
            buffer.extend(struct.pack(fmt,*item))
    model["buffers"][0]["byteLength"]=len(buffer)
    data=json.dumps(model).encode()
    data+=b" "*(-len(data)%4)
    path.with_name(f"Dense{count}.glb").write_bytes(struct.pack("<4sIII4s",b"glTF",2,28+len(data)+len(buffer),
        len(data),b"JSON")+data+struct.pack("<I4s",len(buffer),b"BIN\0")+buffer)


def extra_cases(folder):
    assets=folder/"Assets"
    box=assets/"Models/Box.glb"
    skin_model(box,True)
    config=json.loads((folder/"krom-project.json").read_text())
    config["sceneOrder"]=NAMES+["Fixed","Dense4096","Dense4097"]
    (folder/"krom-project.json").write_text(json.dumps(config,indent=2))
    for i,name in enumerate(config["sceneOrder"][len(NAMES):],len(NAMES)):
        base="Skin" if name=="Fixed" else "Switch"
        data=json.loads((assets/f"Scenes/{base}.json").read_text())
        objects={component(e,"Name")["name"]:e for e in data["entities"]}
        script=next(c for c in objects["Camera"]["components"] if c["type"]=="ScriptList")
        script["scripts"][0]["fields"]["scene"]=i
        if name!="Fixed":
            dense_model(box,int(name[5:]))
        mesh=component(objects["Cube" if name=="Fixed" else "Floor"],"Mesh")
        mesh["meshAssetPath"]=f"Models/{name}.glb#mesh/0"
        data["scene"]=name
        (assets/f"Scenes/{name}.json").write_text(json.dumps(data,indent=2))


def prepare(folder):
    folder.mkdir(parents=True,exist_ok=False)
    assets=folder/"Assets"
    for part in ("Models","Materials"):
        shutil.copytree(SOURCE/"Assets"/part,assets/part)
    shutil.copytree(Path(__file__).parent/"fixtures/webgpu",assets/"Scripts")
    (assets/"Scenes").mkdir()
    (assets/"Textures").mkdir()
    shutil.copyfile(SOURCE.parent/"DemoProject/Assets/Textures/sky2.hdr",assets/"Textures/sky2.hdr")
    skin_model(assets/"Models/Box.glb")
    config=json.loads((SOURCE/"krom-project.json").read_text())
    config.update(name="WebProbes",runtimeTarget="WebProbes",editorScene="Assets/Scenes/Switch.json",sceneOrder=NAMES)
    (folder/"krom-project.json").write_text(json.dumps(config,indent=2))
    source=json.loads((SOURCE/"Assets/Scenes/Gallery.json").read_text())
    for i,name in enumerate(NAMES):
        data=copy.deepcopy(source)
        objects={component(e,"Name")["name"]:e for e in data["entities"]}
        camera=objects["Camera"]
        sun=component(objects["Sun"],"Light")
        cube=objects["Cube"]
        cube["components"]=[c for c in cube["components"] if c["type"]!="ScriptList"]
        next(c for c in camera["components"] if c["type"]=="ScriptList")["scripts"]=[
            {"class":"ProbeMotion","fields":{"scene":i}}]
        component(camera,"Camera").update(backgroundMode=0,clearColor=[0,0,0,1])
        data["environment"]=dict(enableIBL=False,ambientIntensity=0,ambientColor=[0,0,0],
                                 exposureMode="fixed",exposureEv=0)
        if name=="Sweep":
            sun.update(shadowMaxDistance=18,shadowCascadeCount=4,shadowCascadeLambda=0)
            component(camera,"Transform")["localPosition"]=[0,2.4,3.8]
        if name=="Skin":
            component(cube,"Mesh")["meshAssetPath"]="Models/Skin.glb#mesh/0"
        if name in ("Divider","Chart"):
            sun["intensity"]=0
            keep=["Sun","Camera"]
            if name=="Chart":
                component(camera,"Transform").update(localPosition=[0,0,6],localRotation=[0,0,0,1])
            else:
                keep.extend(["Wall","Floor"])
                component(objects["Wall"],"Transform").update(localScale=[80,80,.2])
            for k,grey in enumerate(GREYS if name=="Chart" else [5]):
                entity=copy.deepcopy(cube)
                key=name+str(k)
                keep.append(key)
                objects[key]=entity
                entity.update(entityIndex=20+k,entityId=(20+k)*256+1)
                component(entity,"Name")["name"]=key
                component(entity,"Guid")["guid"]=str(uuid.uuid5(uuid.NAMESPACE_URL,"gallery/"+key))
                pos,scale=([(k-3)*1.2,0,0],[1.1,2,.1]) if name=="Chart" else ([0,2,-4],[6,4,.1])
                component(entity,"Transform").update(localPosition=pos,localScale=scale)
                component(entity,"Material")["slots"][0]["materialAssetPath"]="Materials/"+key+".mat"
                (assets/"Materials"/(key+".mat")).write_text(
                    "template pbr-lit\nbaseColorFactor 0 0 0 1\nmetallicFactor 0\nroughnessFactor 1\n"
                    f"emissiveFactor 1 1 1\nemissiveStrength {grey}\n")
            data["entities"]=[objects[k] for k in keep]
        if name=="Mirror":
            data["environment"].update(enableIBL=True,texturePath="Textures/sky2.hdr",
                                       removeSunFromLighting=True,iblIntensity=1)
            component(cube,"Transform").update(localPosition=[1.25,1,1],localScale=[1,2,1])
        if name in ("Spot","Point"):
            sun.update(lightType=2 if name=="Spot" else 1,intensity=26,range=12,
                       spotInnerDeg=20,spotOuterDeg=35,shadowResolution=1024)
            component(objects["Sun"],"Transform").update(localPosition=[0,4,2],
                                                      localRotation=[-.5,0,0,.866025404])
        data.update(scene=name,entityCount=len(data["entities"]))
        (assets/"Scenes"/(name+".json")).write_text(json.dumps(data,indent=2))
    extra_cases(folder)


def measure(folder):
    import numpy as np

    def frames(name,count):
        path=folder/name/"960x540.rgba"
        assert path.stat().st_size==count*960*540*4, name
        return np.memmap(path,"uint8","r",shape=(count,540,960,4))[:,:,:,:3]

    fixed=frames("fixed",33)
    assert np.count_nonzero(fixed[0]!=fixed[16])>1000, "Fixed-bounds pose did not change indirect lighting"
    assert np.abs(fixed[0].astype(int)-fixed[-1]).mean()<1, "Fixed-bounds pose failed to return"
    dense=frames("dense4096",2)[0]
    error=np.abs(dense.astype(int)-frames("dense4097",2)[0]).mean()
    print("4096 to 4097 triangle GI mean delta",error)
    assert dense.mean()>1 and error<.5, "Losing secondary light on a detailed surface"
    switch=frames("switch",40)
    assert switch[0].mean()>10 and switch[4:12].max()==0, "Sun or GI history persisted"
    assert np.array_equal(switch[0],switch[12]), "Light restoration changed the scene"
    assert not np.array_equal(switch[19],switch[20]), "Removing cube had no effect"
    assert np.array_equal(switch[20],switch[-1]), "Light imprint after removal"
    reload=frames("reload",3)
    print("Scene round trip, differing channels",int((switch[0]!=reload[-1]).sum()))
    assert np.array_equal(switch[0],reload[-1]), "History or environment survived scene change"

    chart=frames("chart",3)
    pixels=(480+np.arange(-3,4)*1.2*270/(5.95*np.tan(np.deg2rad(25)))).astype(int)
    levels=chart[0,270,pixels,:]
    # The AgX matrices preserve neutral values to within half precision.
    x=np.clip((np.log2(np.maximum(1e-10,GREYS))+12.47393)/16.5,0,1)
    y=15.5*x**6-40.14*x**5+31.96*x**4-6.868*x**3+.4298*x**2+.1191*x-.00232
    linear=np.clip(y,0,1)**2.2
    reference=255*np.where(linear>.0031308,1.055*linear**(1/2.4)-.055,12.92*linear)
    print("Grey ramp",levels[:,0],"expected",np.rint(reference))
    assert np.max(np.abs(levels-reference[:,None]))<2
    assert np.all(np.diff(levels[:,0].astype(int))>0), "HDR highlight clipping"
    label=chart[0,190:250,780:900]
    assert np.count_nonzero((label[:,:,0]<10)&(label[:,:,1]>245)&(label[:,:,2]>245))>25, "UI tone mapped"



    for name in ("divider","dividerSingle"):
        wall=frames(name,24)
        print(name,"closed peak",wall[:8].max(),"open mean",wall[8].mean())
        assert wall[:8].max()==0, "Indirect light passed through a closed wall"
        assert wall[8].mean()>10 and np.array_equal(wall[8],wall[-1]), "Missing or stale bounce"

    for name,n in (("pose",33),("silhouette",33),("splits",241),("crossing",241),
                   ("movingSplits",241),("movingShadows",241)):
        a=frames(name,n)
        for i in range(n//2):
            assert np.array_equal(a[i],a[-1-i]), (name,"different on return path",i)
        if n==33:
            changes=np.array([np.count_nonzero(a[0]!=image) for image in a])
            print(name,"changed channels at full joint displacement",changes[16])
            assert changes[16]>1000 and changes.argmax()==16
        if name=="silhouette":
            # At row 385 the top edge of the sheared box casts onto the floor.
            # Sun x/y = -.25/.45, height = 1.1 and the camera height is 2.4.
            tilt=np.deg2rad(12)
            focal=270/np.tan(np.deg2rad(25))
            scale=(focal*np.sin(tilt)+115.5*np.cos(tilt))/2.4
            for i,image in enumerate(a):
                last=420+np.flatnonzero(image[385,420:630,0]<128).max()
                predicted=479.5+scale*(-.2+1.1*(.25/.45+.05*min(i,32-i)))
                assert abs(last-predicted)<1.6, (i,last,predicted)
        if name in ("splits","movingSplits"):
            # Project the cube center across the sweep, including the final shadow fade.
            z=3.8+np.arange(121)*16/120-.8
            theta=np.deg2rad(12)
            scale=270/np.tan(np.deg2rad(25))/(np.cos(theta)*z+1.85*np.sin(theta))
            y=(270-scale*(np.sin(theta)*z-1.85*np.cos(theta))).astype(int)
            dx=1.5*np.arange(121)/120 if name=="movingSplits" else 0
            x=(480+(dx-.75)*scale).astype(int)
            bands=np.rint(a[np.arange(121),y,x,0]/63.75).astype(int)
            transitions=bands[np.r_[True,np.diff(bands)!=0]]
            print("Cascade sequence",transitions)
            assert np.array_equal(transitions,[1,2,3,4,0])
        if name in ("crossing","movingShadows"):
            # Follow three receiver points on the floor, off the projected
            # silhouette. They must stay shaded across each internal split.
            f=np.arange(121)
            tilt=np.deg2rad(12)
            z=3.8+16*f/120-.32
            depth=np.cos(tilt)*z+2.4*np.sin(tilt)
            scale=270/np.tan(np.deg2rad(25))/depth
            y=(270-scale*(np.sin(tilt)*z-2.4*np.cos(tilt))).astype(int)
            dx=1.5*f/120 if name=="movingShadows" else 0
            for x0 in (.05,.13,.20):
                x=(480+scale*(x0+dx)).astype(int)
                visibility=a[f,y,x,0]
                assert visibility[depth<16.2].max()==0, "Gap at internal split"
                assert visibility[depth>18.3].min()==255, "Shadow outside range"
                assert np.count_nonzero((visibility>0)&(visibility<255))>=10

    for name in ("spot","point"):
        shadow=frames(name,4)
        plain=frames(name+"Unshadowed",4)
        assert np.array_equal(shadow[0],shadow[-1])
        delta=plain[0].astype(int)-shadow[0]
        print(name,"shadowed pixels",np.count_nonzero(delta[:,:,0]>10))
        assert np.count_nonzero(delta[:,:,0]>10)>100 and delta.min()>=-1
    assert frames("spot",4)[0].mean()<frames("point",4)[0].mean()

    confidence=frames("mirror",16)[:,320:450,575:691,0]
    reflected=frames("reflected",16)
    reference=frames("plain",16)
    assert np.array_equal(reflected[0],reflected[7]) and np.array_equal(reflected[8],reflected[-1])
    print("SSR confidence before/after removal",confidence[7].mean(),confidence[8].mean())
    assert confidence[8].mean()>confidence[7].mean()+50
    for i in (0,8):
        changed=np.count_nonzero(reflected[i]!=reference[i])
        assert changed>1000, "No reflections"
        assert np.array_equal(reflected[i,:8],reference[i,:8]), "Screen edge SSR leak"


if __name__=="__main__":
    parser=argparse.ArgumentParser(description=__doc__)
    parser.add_argument("command",choices=["prepare","measure"])
    parser.add_argument("folder",type=Path)
    args=parser.parse_args()
    (prepare if args.command=="prepare" else measure)(args.folder)
