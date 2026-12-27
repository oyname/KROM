// Usage: node tests/asset_web_benchmark.cjs http://127.0.0.1:PORT/ report.json commit device driver
// Run against an isolated export. The player supplies scene activation and submission events.
const fs = require("node:fs");


function install(order) {
    performance.setResourceTimingBufferSize(4000);
    const http = () => [...performance.getEntriesByType("navigation"), ...performance.getEntriesByType("resource")]
        .filter(e=>e.name.startsWith(location.origin+"/"));
    const bytes = () => http().reduce((n,e)=>n+e.transferSize,0);
    const sample = {loadMs:[],frameMs:[],textureUploadBytes:0,peakTexturePayloadBytes:0,uploadByFormat:{},createdByFormat:{},
        peakJsHeapBytes:0,sampledLocalVideoBytes:null,decodeCpuMs:null,peakWorkingSetBytes:null};
    const sizes = new WeakMap();
    let live = 0;
    const create = GPUDevice.prototype.createTexture, destroy = GPUTexture.prototype.destroy;
    const upload = GPUQueue.prototype.writeTexture;
    const bpp = {r8unorm:1,rg8unorm:2,rgba8unorm:4,"rgba8unorm-srgb":4,bgra8unorm:4,
        "bgra8unorm-srgb":4,rgba16float:8,rgba32float:16,r16float:2,rg16float:4,r32float:4};
    const sizeOf = (format,w,h,layers) => {
        if (["bc5-rg-unorm","bc7-rgba-unorm","bc7-rgba-unorm-srgb"].includes(format))
            return Math.ceil(w/4)*Math.ceil(h/4)*16*layers;
        return (bpp[format]||0)*w*h*layers;
    };
    GPUDevice.prototype.createTexture = function(desc) {
        const texture = create.call(this,desc);
        if ((texture.usage & GPUTextureUsage.TEXTURE_BINDING) && (texture.usage & GPUTextureUsage.COPY_DST)) {
            if (sizeOf(texture.format,1,1,1)) {
                let size = 0;
                for(let i=0;i<texture.mipLevelCount;i++)
                    size += sizeOf(texture.format,Math.max(1,texture.width>>i),Math.max(1,texture.height>>i),texture.depthOrArrayLayers);
                sample.createdByFormat[texture.format]=(sample.createdByFormat[texture.format]||0)+size;
                live += size;
                sizes.set(texture,size);
                sample.peakTexturePayloadBytes = Math.max(live,sample.peakTexturePayloadBytes);
            } else (sample.unmeasuredFormats ||= {})[texture.format] = true;
        }
        return texture;
    };
    GPUTexture.prototype.destroy = function() {
        live -= sizes.get(this)||0;
        sizes.delete(this);
        return destroy.call(this);
    };
    GPUQueue.prototype.writeTexture = function(dest,source,layout,size) {
        const result = upload.call(this,dest,source,layout,size);
        const bytes = sizeOf(dest.texture.format,size.width??size[0],size.height??size[1]??1,
            size.depthOrArrayLayers??size[2]??1);
        sample.textureUploadBytes += bytes;
        const format = dest.texture.format;
        sample.uploadByFormat[format]=(sample.uploadByFormat[format]||0)+bytes;
        return result;
    };
    let start = 0, last = 0, frames = 0, next = 0, active = false;
    window.kromMeasure = {
        sample,
        next() {
            if (!next) return 0;
            const index = next;
            next = 0;
            start = performance.now();
            return index;
        },
        scene(path) {
            const name = path.replaceAll("\\","/").split("/").pop().replace(/\.json$/i,"");
            if (name !== order[sample.loadMs.length%order.length]) throw Error("Unexpected scene "+name);
            active = true;
            frames = 0;
        },
        frame() {
            if (!active) return;
            const now = performance.now();
            sample.peakJsHeapBytes = Math.max(sample.peakJsHeapBytes,performance.memory?.usedJSHeapSize||0);
            if (frames === 0) {
                sample.loadMs.push(now-start);
                if (sample.loadMs.length===1) sample.httpFirstBytes=bytes();
            } else if (frames>5) sample.frameMs.push(now-last);
            last = now;
            if (++frames < 126) return;
            active = false;
            if (sample.loadMs.length===11) {
                sample.httpTotalBytes = bytes();
                sample.requests = http().map(e=>({url:e.name,ms:e.duration,transfer:e.transferSize,encoded:e.encodedBodySize}));
                sample.readMs = sample.requests.filter(e=>/\.data(\?|$)/.test(e.url)).map(e=>e.ms);
                sample.done = true;
            } else next = sample.loadMs.length%order.length+1;
        }
    };
}

module.exports = {install};
if (require.main===module) (async()=>{
    const {chromium} = require("playwright");
    const [url,output,commit,device,driver] = process.argv.slice(2);
    if (!driver) throw Error("Expected URL, output, commit, device and driver");
    const report = await (await fetch(new URL("asset-report.json",url))).json();
    if (report.sceneOrder.length<2) throw Error("Benchmark needs two or more scenes");
    const result = {commit,device,driver,url,profile:report.profile,sceneOrder:report.sceneOrder,
        projectHash:require("node:crypto").createHash("sha256").update(JSON.stringify(report.assets)).digest("hex"),
        exportMs:report.exportMs,assetPacks:report.assetPacks,gpuTextures:report.gpuTextures,samples:[]};
    const browser = await chromium.launch({channel:"chrome",headless:true,args:["--enable-gpu"]});
    try {
        result.browser = browser.version();
        for (let run=0;run<5;run++) {
            const context = await browser.newContext({viewport:{width:1280,height:720}});
            for (const cache of ["cold","warm"]) {
                const page = await context.newPage();
                await page.addInitScript(install,report.sceneOrder);
                await page.goto(url);
                await page.waitForFunction(()=>window.kromMeasure?.sample.done,null,{timeout:600000});
                const sample = await page.evaluate(()=>window.kromMeasure.sample);
                const selectedBC = await page.evaluate(()=>!!window.Module?.kromBC);
                if (sample.loadMs.length!==11 || sample.frameMs.length!==1320)
                    throw Error("Incomplete web benchmark");
                result.samples.push({...sample,cache,run,selectedBC,finalUrl:page.url()});
                await page.close();
                fs.writeFileSync(output,JSON.stringify(result,null,2));
            }
            await context.close();
        }
    } finally { await browser.close(); }
})().catch(err=>{console.error(err);process.exitCode=1});
