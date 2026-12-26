// node tests/webgpu_gallery.cjs <export directory> <output> [mask,...] [frames]
const assert = require("node:assert/strict");
const fs = require("node:fs");
const http = require("node:http");
const path = require("node:path");
const { chromium } = require("playwright");

const dir = path.resolve(process.argv[2] || "projects/WebGallery/Build/Web");
const out = path.resolve(process.argv[3] || "out/gallery/web");
const masks = (process.argv[4] || "0,1,2,3,4,5,6,7").split(",").map(Number);
const frameCount = Number(process.argv[5] || 1);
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

async function capture(browser, mask,probe=null) {
    const count=probe?.count ?? frameCount;
    const page = await browser.newPage({viewport: {width:960,height:540}});
    const profile=process.env.GALLERY_PERF==="1";
    if(process.env.GALLERY_GPU_TIMING==="1")
        await page.addInitScript(require("./webgpu_timing.cjs"));
    if(profile) await page.addInitScript(()=>{
        const stats={buffers:0,allocated:0,uploaded:0,groups:0,compute:0};
        window.profileStats=stats;
        const intercept=(proto,key,before)=>{
            const original=proto[key];
            proto[key]=function(...args) {
                before(...args);
                return Reflect.apply(original,this,args);
            };
        };
        intercept(GPUDevice.prototype,"createBuffer",desc=>{stats.buffers++;stats.allocated+=desc.size;});
        intercept(GPUDevice.prototype,"createBindGroup",()=>stats.groups++);
        intercept(GPUComputePassEncoder.prototype,"dispatchWorkgroups",()=>stats.compute++);
        intercept(GPUQueue.prototype,"writeBuffer",(buffer,offset,data,start=0,size)=>{
            const bytes=data.BYTES_PER_ELEMENT||1;
            stats.uploaded+=size==null ? data.byteLength-start*bytes : size*bytes;
        });
    });
    const errors = [];
    let quality = false, verified = false;
    page.on("pageerror", e => errors.push(String(e)));
    page.on("console", msg => {
        if(msg.text().includes("KROM quality:")) quality=true;
        if(msg.text().includes("verified 8 BVH rays")) verified=true;
        if(msg.type()==="error") errors.push(msg.text());
        if(errors.length<4) console.log(msg.text().slice(0,800));
    });
    const output = path.join(out,probe?.key ?? mask.toString(2).padStart(3,"0"));
    fs.mkdirSync(output,{recursive:true});
    const entry = fs.existsSync(path.join(dir,"index.html")) ? "index.html" : "krom.html";
    const debug = probe?.debug ?? Number(process.env.GALLERY_DEBUG || 0);
    const checkRays = !!(mask&4) && process.env.GALLERY_RAYS==="1";
    const url = "http://127.0.0.1:"+server.address().port+"/"+entry+
        (process.env.GALLERY_EMBEDDED ? "" :
         "?quality=1&effects="+(mask&7)+"&cascades="+(mask>>3)+"&debug="+debug+"&checkRays="+Number(checkRays));
    const navigation=Date.now();
    await page.goto(url);
    await page.evaluate(()=> { Module.galleryFrame=0; });
    await page.waitForFunction(()=>window.Module?.galleryPresented!==undefined ||
        document.querySelector("#status")?.textContent.includes("WebGPU error"),null,{timeout:60000})
        .catch(()=>{console.log(errors.slice(0,3));});
    const readyMs=Date.now()-navigation;
    if(probe) {
        for(const target of probe.route) {
            const first=await page.evaluate(({scene,moving})=>{
                Module.movingCaster=moving;
                Module.probeScene=scene;
                return Module.galleryPresented;
            },{scene:target,moving:probe.key.startsWith("moving")});
            await page.waitForFunction(({target,first})=>Module.probeReady===target &&
                Module.galleryPresented>first+5,{target,first},{timeout:20000})
                .catch(e=>{ console.log("Scene",target,errors); throw e; });
        }
    }
    await page.waitForTimeout(500);
    assert.deepEqual(errors.slice(0,3),[]);
    assert.ok(quality,"Quality renderer not active");
    const info = await page.evaluate(async () => {
        const a = await navigator.gpu.requestAdapter();
        return [a.info.vendor,a.info.architecture,a.info.isFallbackAdapter,Module.canvas.width,Module.canvas.height];
    });
    assert.equal(info[2],false);
    assert.deepEqual(info.slice(-2),[960,540]);
    const metrics=await page.evaluate(async () => {
        let last=Module.galleryPresented, t=performance.now();
        const dt=[];
        while(dt.length<120) {
            await new Promise(resolve=>requestAnimationFrame(resolve));
            const now=performance.now();
            if(Module.galleryPresented!==last) {
                last=Module.galleryPresented;
                dt.push(now-t);
                t=now;
            } else if(now-t>10000) throw Error("Renderer stopped submitting frames");
        }
        dt.sort((a,b)=>a-b);
        return {submitMedianMs:dt[59],submit95Ms:dt[113],heapBytes:performance.memory?.usedJSHeapSize,
            resourceBytes:performance.getEntriesByType("resource").reduce((n,r)=>n+r.decodedBodySize,0)};
    });
    fs.writeFileSync(path.join(output,"run.json"), JSON.stringify({
        info,mask,debug,count,url,readyMs,metrics,probe,
        format:"RGBA8",colorSpace:"sRGB",captureTime:new Date().toISOString()
    },null,2));
    const csv = ["frame,time_ms,camera_x,cube_x,submitted"];
    if(process.env.GALLERY_GPU_TIMING==="1") {
        const samples=await page.evaluate(()=>window.gpuTimings);
        fs.writeFileSync(path.join(output,"passes.json"),JSON.stringify(samples,null,2));
    }
    sink=fs.createWriteStream(path.join(output,"960x540.rgba"));
    if(checkRays) assert.ok(verified,"GPU BVH rays were not verified");
    const records=await page.evaluate(async ({count,token,debug,probe})=>{
        const ctx=new OffscreenCanvas(960,540).getContext("2d",{willReadFrequently:true});
        const records=[];
        const pending=[];
        let next=0;
        const start=Module.galleryPresented;
        try {
            await new Promise((resolve,reject)=>{
                let watchdog;
                const watch=(timeout=15000)=>{
                    clearTimeout(watchdog);
                    watchdog=setTimeout(()=>reject(Error("Timed out waiting for frame "+next)),timeout);
                };
                watch();
                Module.galleryStep=async (frame,x)=>{
                    try {
                        if(frame!==next || Module.galleryPresented!==start+frame+1)
                            throw Error("Unexpected submission at frame "+frame);
                        const t=performance.now();
                        ctx.drawImage(Module.canvas,0,0);
                        const data=ctx.getImageData(0,0,960,540).data;
                        if(frame===0 && !debug && !probe) {
                            const pixels=new Uint32Array(data.buffer,data.byteOffset,data.length/4);
                            if(!pixels.some((pixel,i)=>i%101===0 && pixel!==pixels[0]))
                                throw Error("Uniform WebGPU readback");
                        }
                        pending.push(data);
                        if(pending.length===8 || frame+1===count) {
                            // A 16 MB batch can block on local disk activity.
                            // Keep the normal render timeout between uploads.
                            watch(90000);
                            const result=await fetch("/"+token,{method:"POST",body:new Blob(pending)});
                            pending.length=0;
                            if(!result.ok) throw Error("Readback failed");
                        }
                        records.push([frame,t,x,-.75+1.5*Math.max(0,(frame-359)/120),Module.galleryPresented]);
                        if(++next===count) {clearTimeout(watchdog);resolve();}
                        else {
                            watch();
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
    },{count,token,debug,probe}).finally(async()=>{
        await new Promise(resolve=>sink.end(resolve));
        sink=undefined;
    });
    for (const row of records) {
        const expected=probe ? 0 : Number(process.env.GALLERY_CAMERA_X||0)+.6*Math.min(1,Math.max(0,(row[0]-119)/120));
        row[3]+=Number(process.env.GALLERY_CUBE_X||0);
        if(probe) {
            const scene=probe.route.at(-1), frame=row[0];
            if(scene===0 && frame>=20 || scene===3 || scene===4 || scene===5 && frame>=8) row[3]="";
            else if(scene===5) row[3]=1.25;
            else if(probe.key.startsWith("moving")) row[3]=-.75+1.5*Math.min(frame,240-frame)/120;
        }
        assert.ok(Math.abs(row[2]-expected)<.0001,"Camera mismatch "+row);
        csv.push(row.join(","));
    }
    assert.equal(fs.statSync(path.join(output,"960x540.rgba")).size,960*540*4*count);
    await page.screenshot({path:path.join(output,"sample.png")});
    fs.writeFileSync(path.join(output,"frames.csv"),csv.join("\n")+"\n");
    if(profile) {
        const rows=await page.evaluate(async ()=>{
            // Repeat exactly the same motion without readback or filesystem traffic.
            // First warm up the reset pose to avoid counting the camera cut.
            Module.galleryFrame=0;
            const records=[];
            let id=Module.galleryPresented, t=performance.now(), step=-30;
            const reset=()=>{ for(const k in window.profileStats) window.profileStats[k]=0; };
            try {
                await new Promise((resolve,reject)=>{
                    const timeout=setTimeout(()=>reject(Error("Timing stalled at "+step)),180000);
                    Module.galleryStep=(frame,x)=>{
                        const now=performance.now();
                        if(++id!==Module.galleryPresented || frame!==Math.max(0,step)){
                            clearTimeout(timeout);
                            reject(Error("Unexpected timed submission "+frame+" at "+step));
                            return;
                        }
                        if(step>=0) records.push([step,now-t,x,id,...Object.values(window.profileStats)]);
                        t=now;
                        reset();
                        if(++step===480){clearTimeout(timeout);resolve();return;}
                        Module.galleryFrame=Math.max(0,step);
                        Module.galleryHold=false;
                    };
                });
            } finally {
                delete Module.galleryStep;
                Module.galleryHold=false;
            }
            return records;
        });
        for(const [i,ms,x] of rows){
            const expected=Number(process.env.GALLERY_CAMERA_X||0)+.6*Math.min(1,Math.max(0,(i-119)/120));
            assert.ok(ms>0 && Math.abs(x-expected)<.0001,"Timing camera mismatch "+i);
        }
        fs.writeFileSync(path.join(output,"motion.csv"),
            "frame,ms,camera_x,submitted,buffers,allocated,uploaded,groups,compute\n"+
            rows.map(row=>row.join(",")).join("\n")+"\n");
    }
    await page.setViewportSize({width:540,height:960});
    await page.waitForFunction(()=>Module.canvas.width===540 && Module.canvas.height===960);
    await page.waitForTimeout(250);
    await page.screenshot({path:path.join(output,"portrait.png")});
    const portrait=await page.evaluate(()=>Module.galleryPresented);
    await page.setViewportSize({width:959,height:539});
    await page.waitForFunction(last=>Module.canvas.width===959 && Module.canvas.height===539 &&
        Module.galleryPresented>last+2,portrait);
    await page.screenshot({path:path.join(output,"odd.png")});
    assert.deepEqual(errors.slice(0,3),[]);
    console.log("WebGPU Gallery OK",info,mask,count);
    await page.close();
}
server.listen(0,"127.0.0.1",async()=>{
    let browser;
    try {
        browser = await chromium.launch({channel:"chrome",headless:true,args:["--enable-gpu"]});
        if(process.env.GALLERY_PROBES) {
            const cases=[
                ["switch",15,0,40,[0]],
                ["chart",1,0,3,[4]],
                ["reload",15,0,3,[5,4,0]],
                ["divider",15,8,24,[3]],
                ["dividerSingle",7,8,24,[3]],
                ["pose",1,0,33,[2]],
                ["silhouette",1,2,33,[2]],
                ["fixed",15,8,33,[8]],
                ["dense4096",15,8,2,[9]],
                ["dense4097",15,8,2,[10]],
                ["mirror",3,6,16,[5]],
                ["reflected",3,0,16,[5]],
                ["plain",1,0,16,[5]],
                ["splits",1,3,241,[1]],
                ["crossing",1,2,241,[1]],
                ["movingSplits",1,3,241,[1]],
                ["movingShadows",1,2,241,[1]],
                ["point",1,0,4,[7]],
                ["pointUnshadowed",0,0,4,[7]],
                ["spot",1,0,4,[6]],
                ["spotUnshadowed",0,0,4,[6]],
            ];
            for(const [key,mask,debug,count,route] of cases)
                if(process.env.GALLERY_PROBES==="all" || process.env.GALLERY_PROBES.split(",").includes(key))
                    await capture(browser,mask,{key,debug,count,route});
        } else for (const mask of masks) await capture(browser,mask);
    } catch (e) {
        console.error(e);
        process.exitCode = 1;
    } finally {
        if (browser) await browser.close();
        server.close();
    }
});
