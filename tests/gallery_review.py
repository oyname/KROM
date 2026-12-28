"""Create an offline, synchronized, lossless WebGallery comparison."""
import argparse
import base64
import csv
from contextlib import ExitStack
from io import BytesIO
import json
from pathlib import Path
import zipfile

from PIL import Image

PAGE = """<!doctype html>
<html lang="de"><meta charset="utf-8"><meta name="viewport" content="width=device-width,initial-scale=1">
<title>KROM · Bildvergleich</title>
<style>
*{box-sizing:border-box}body{margin:0 auto;background:#101319;color:#f4f6fb;font:15px system-ui;max-width:1984px;padding:3vw}
h1{font-size:clamp(23px,3vw,40px);margin:8px 0 24px}header{color:#8edfc9;letter-spacing:2px;font-weight:650;font-size:13px}
main{display:grid;grid-template-columns:1fr 1fr;gap:12px}figure{margin:0}figcaption{padding:10px 0;font-weight:600}
canvas{display:block;width:100%;height:auto;background:black}
nav{display:flex;flex-wrap:wrap;gap:9px;align-items:center;margin-top:12px}
button,select{background:#242b36;border:1px solid #48505c;color:inherit;border-radius:6px;font:inherit;padding:8px 12px;cursor:pointer}
#play{background:#8edfc9;color:#101319;border-color:transparent;min-width:100px}
input{width:100%;accent-color:#8edfc9;margin:18px 0 8px}output{font-variant-numeric:tabular-nums;margin-left:auto}
p{color:#abb9c8;line-height:1.55}button:hover{border-color:#8edfc9}button[aria-current=true]{color:#8edfc9}
@media(max-width:750px){main{grid-template-columns:1fr}body{font-size:13px}}
</style>
<header>KROM &nbsp; / &nbsp; 3D-VERGLEICH</header><h1 id="title"></h1>
<main><figure><figcaption id="label"></figcaption><canvas width="960" height="540"></canvas></figure>
<figure><figcaption id="right">Chrome · WebGPU</figcaption><canvas width="960" height="540"></canvas></figure></main>
<input type="range" min="0" max="479" value="0" id="slider" aria-label="Bildnummer">
<nav><button id="play">Abspielen</button><button id="back" aria-label="Ein Bild zurück">−1</button>
<button id="next" aria-label="Ein Bild weiter">+1</button>
<select id="speed" aria-label="Abspieltempo"><option>6</option><option>12</option><option selected>24</option><option>30</option></select> Bilder/s
<select id="mode" aria-label="Rechtes Bild"><option>WebGPU</option><option>Differenz ×4</option></select>
<output id="counter"></output></nav>
<nav id="phases"></nav><p>Die Pfeiltasten wechseln das Bild. Die Leertaste startet und pausiert die Wiedergabe.
Die Differenz zeigt den absoluten Abstand der Farbkanäle mit vierfacher Verstärkung.
Die Wiedergabe wartet auf beide Bilder und misst keine Renderleistung.</p>
<script>
const data="""

SCRIPT = """
const el = id=>document.getElementById(id);
el('title').textContent=data.title;
el('label').textContent=data.label;
el('mode').options[0].textContent=data.candidate;
const contexts=Array.from(document.querySelectorAll('canvas'),c=>c.getContext('2d',{willReadFrequently:true}));
const phases=['Ruhe','Kamerafahrt','Stopp','Würfelbewegung'];
let frame=0,playing=false,timer,serial=0;
function pause(){playing=false;clearTimeout(timer);el('play').textContent='Abspielen'}
async function show(i){
  const seq=++serial, start=performance.now();
  frame=(i+480)%480;
  const images=data.frames[frame].map(key=>{const img=new Image();img.src='data:image/png;base64,'+data.images[key];return img});
  await Promise.all(images.map(img=>img.decode()));
  if(seq!==serial)return;
  contexts.forEach((ctx,index)=>ctx.drawImage(images[index],0,0));
  const diff=el('mode').selectedIndex===1;
  if(diff){
    const [a,b]=contexts.map(ctx=>ctx.getImageData(0,0,960,540));
    for(let n=0;n<a.data.length;n++)if(n%4!==3)b.data[n]=4*Math.abs(a.data[n]-b.data[n]);
    contexts[1].putImageData(b,0,0);
  }
  el('right').textContent=diff?'Differenz ×4':data.candidate;
  el('counter').textContent='Bild '+String(frame).padStart(3,'0')+' / 479';
  el('slider').value=frame;
  [...el('phases').children].forEach((b,k)=>b.setAttribute('aria-current',String(k===Math.floor(frame/120))));
  if(playing)timer=setTimeout(()=>show(frame+1),Math.max(0,1000/Number(el('speed').value)-performance.now()+start));
}
function jump(i){pause();show(i)}
phases.forEach((text,k)=>{const b=document.createElement('button');b.textContent=text;b.onclick=()=>jump(k*120);el('phases').append(b)});
el('play').onclick=()=>{if(playing)return pause();playing=true;el('play').textContent='Pause';show(frame)};
el('back').onclick=()=>jump(frame-1);
el('next').onclick=()=>jump(frame+1);
el('slider').oninput=e=>jump(Number(e.target.value));
el('mode').onchange=()=>jump(frame);
document.onkeydown=e=>{
  if(e.target.tagName==='SELECT')return;
  if(e.code==='Space'){e.preventDefault();el('play').click()}
  if(e.code==='ArrowRight'||e.code==='ArrowLeft'){e.preventDefault();jump(frame+(e.code==='ArrowRight'?1:-1))}
};
show(0);
</script></html>"""


def recording(stack, folder):
    with (folder / "frames.csv").open() as stream:
        rows = list(csv.DictReader(stream))
    if len(rows) != 480:
        raise ValueError(f"{folder} has {len(rows)} frames")
    column = "submitted" if "submitted" in rows[0] else "render_frame"
    for i, row in enumerate(rows):
        if int(row["frame"]) != i or int(row[column]) != int(rows[0][column]) + i:
            raise ValueError(f"{folder} dropped a frame at {i}")
        for field, offset in (("camera_x", .005*min(120, max(i-119, 0))), ("cube_x", .0125*max(i-359, 0))):
            if abs(float(row[field])-float(rows[0][field])-offset) > 1e-4:
                raise ValueError(f"{folder} unexpected {field} at {i}")
    raw = folder / "960x540.rgba"
    if raw.exists():
        return stack.enter_context(raw.open("rb"))
    archive = stack.enter_context(zipfile.ZipFile(folder / "960x540.rgba.zip"))
    return stack.enter_context(archive.open(raw.name))


def generate(args):
    with ExitStack() as stack:
        sources = [recording(stack, p) for p in (args.desktop, args.browser)]
        frames, images = [], []
        previous = [None, None]
        for _ in range(480):
            pair = []
            for side, stream in enumerate(sources):
                rgba = stream.read(960*540*4)
                if previous[side] == rgba:
                    pair.append(frames[-1][side])
                    continue
                previous[side] = rgba
                rgb = Image.frombytes("RGBA", (960, 540), rgba).convert("RGB")
                encoded = BytesIO()
                rgb.save(encoded, format="PNG", compress_level=1)
                pair.append(len(images))
                images.append(base64.b64encode(encoded.getvalue()).decode("ascii"))
            frames.append(pair)
    with args.output.open("x", encoding="utf-8") as out:
        out.write(PAGE)
        header = json.dumps(dict(title=args.title, label=args.label, candidate=args.candidate, frames=frames))
        out.write(header[:-1].replace("<", "\\u003c") + ', "images":')
        json.dump(images, out)
        out.write("};" + SCRIPT)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("desktop", type=Path)
    parser.add_argument("browser", type=Path)
    parser.add_argument("output", type=Path)
    parser.add_argument("--title", default="WebGallery · Sonnenschatten")
    parser.add_argument("--label", default="Windows · Vulkan")
    parser.add_argument("--candidate", default="Chrome · WebGPU")
    generate(parser.parse_args())
