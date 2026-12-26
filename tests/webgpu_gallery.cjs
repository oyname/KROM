// node tests/webgpu_gallery.cjs <export directory> <output> [mask,...] [frames]
const assert = require("node:assert/strict");
const fs = require("node:fs");
const http = require("node:http");
const path = require("node:path");
const { chromium } = require("playwright");

const dir = path.resolve(process.argv[2] || "projects/WebGallery/Build/Web");
const out = path.resolve(process.argv[3] || "out/gallery/web");
const masks = (process.argv[4] || "0,1,2,3,4,5,6,7").split(",").map(Number);
const count = Number(process.argv[5] || 1);
const token = require("node:crypto").randomUUID();
let sink;
const server = http.createServer((req, res) => {
    if(req.method==="POST" && req.url==="/"+token && sink &&
       req.headers.origin==="http://127.0.0.1:"+server.address().port &&
       Number(req.headers["content-length"])>0 && Number(req.headers["content-length"])<=8*960*540*4 &&
       Number(req.headers["content-length"])%(960*540*4)===0) {
        const parts=[];
        req.on("data",chunk=>parts.push(chunk));
        req.on("end",()=>sink.write(Buffer.concat(parts),()=>res.writeHead(204).end()));
        return;
    }
    const file = path.basename(req.url.split("?")[0]);
    const src = path.join(dir, file);
    if (!/^[\w-]+\.(?:html|wasm|js|data)$/.test(file) || !fs.existsSync(src)) {
        res.writeHead(404).end();
        return;
    }
    const mime = {wasm: "application/wasm", html: "text/html", js: "application/javascript"};
    res.setHeader("Content-Type", mime[file.split(".").pop()] || "application/octet-stream");
    fs.createReadStream(src).pipe(res);
});

async function capture(browser, mask) {
    const page = await browser.newPage({viewport: {width:960,height:540}});
    const errors = [];
    let quality = false;
    page.on("pageerror", e => errors.push(String(e)));
    page.on("console", msg => {
        if(msg.text().includes("KROM quality:")) quality=true;
        if(msg.type()==="error") errors.push(msg.text());
        if(errors.length<4) console.log(msg.text().slice(0,800));
    });
    const output = path.join(out,mask.toString(2).padStart(3,"0"));
    fs.mkdirSync(output,{recursive:true});
    const entry = fs.existsSync(path.join(dir,"index.html")) ? "index.html" : "krom.html";
    const debug = Number(process.env.GALLERY_DEBUG || 0);
    const url = "http://127.0.0.1:"+server.address().port+"/"+entry+
        "?quality=1&effects="+(mask&7)+"&cascades="+(mask>>3)+"&debug="+debug;
    await page.goto(url);
    await page.evaluate(()=> { Module.galleryFrame=0; });
    await page.waitForFunction(()=>window.Module?.galleryPresented!==undefined ||
        document.querySelector("#status")?.textContent.includes("WebGPU error"),null,{timeout:15000})
        .catch(()=>{console.log(errors.slice(0,3));});
    await page.waitForTimeout(500);
    assert.deepEqual(errors.slice(0,3),[]);
    assert.ok(quality,"Quality renderer not active");
    const info = await page.evaluate(async () => {
        const a = await navigator.gpu.requestAdapter();
        return [a.info.vendor,a.info.architecture,a.info.isFallbackAdapter,Module.canvas.width,Module.canvas.height];
    });
    assert.equal(info[2],false);
    assert.deepEqual(info.slice(-2),[960,540]);
    fs.writeFileSync(path.join(output,"run.json"), JSON.stringify({info,mask,debug,count,url},null,2));
    const csv = ["frame,time_ms,camera_x,cube_x,submitted"];
    sink=fs.createWriteStream(path.join(output,"960x540.rgba"));
    const records=await page.evaluate(async ({count,token})=>{
        const ctx=new OffscreenCanvas(960,540).getContext("2d",{willReadFrequently:true});
        const records=[];
        const pending=[];
        let next=0;
        const start=Module.galleryPresented;
        try {
            await new Promise((resolve,reject)=>{
                Module.galleryStep=async (frame,x)=>{
                    try {
                        if(frame!==next || Module.galleryPresented!==start+frame+1)
                            throw Error("Unexpected submission at frame "+frame);
                        const t=performance.now();
                        ctx.drawImage(Module.canvas,0,0);
                        const data=ctx.getImageData(0,0,960,540).data;
                        if(frame===0 && data[4*(260*960+320)]===data[4*(260*960+660)])
                            throw Error("Missing geometry in WebGPU readback");
                        pending.push(data);
                        if(pending.length===8 || frame+1===count) {
                            const result=await fetch("/"+token,{method:"POST",body:new Blob(pending)});
                            pending.length=0;
                            if(!result.ok) throw Error("Readback failed");
                        }
                        records.push([frame,t,x,-.75+1.5*Math.max(0,(frame-359)/120),Module.galleryPresented]);
                        if(++next===count) resolve();
                        else {
                            Module.galleryFrame=next;
                            Module.galleryHold=false;
                        }
                    } catch(e) { reject(e); }
                };
                Module.galleryFrame=0;
                Module.galleryHold=false;
            });
        } finally {
            delete Module.galleryStep;
            Module.galleryHold=false;
        }
        return records;
    },{count,token}).finally(async()=>{
        await new Promise(resolve=>sink.end(resolve));
        sink=undefined;
    });
    for (const row of records) {
        const expected=.6*Math.min(1,Math.max(0,(row[0]-119)/120));
        assert.ok(Math.abs(row[2]-expected)<.0001,"Camera mismatch "+row);
        csv.push(row.join(","));
    }
    assert.equal(fs.statSync(path.join(output,"960x540.rgba")).size,960*540*4*count);
    await page.screenshot({path:path.join(output,"sample.png")});
    fs.writeFileSync(path.join(output,"frames.csv"),csv.join("\n")+"\n");
    await page.setViewportSize({width:540,height:960});
    await page.waitForFunction(()=>Module.canvas.width===540 && Module.canvas.height===960);
    await page.waitForTimeout(250);
    await page.screenshot({path:path.join(output,"portrait.png")});
    assert.deepEqual(errors.slice(0,3),[]);
    console.log("WebGPU Gallery OK",info,mask,count);
    await page.close();
}
server.listen(0,"127.0.0.1",async()=>{
    let browser;
    try {
        browser = await chromium.launch({channel:"chrome",headless:true,args:["--enable-gpu"]});
        for (const mask of masks) await capture(browser,mask);
    } catch (e) {
        console.error(e);
        process.exitCode = 1;
    } finally {
        if (browser) await browser.close();
        server.close();
    }
});
