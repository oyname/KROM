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
const server = http.createServer((req, res) => {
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
    for(let i=0;i<count;i++) {
        const previous = await page.evaluate(frame=>{
            Module.galleryFrame=frame;
            return Module.galleryPresented;
        },i);
        await page.waitForFunction(before=>Module.galleryPresented>=before+2,previous);
        const t = await page.evaluate(()=>[performance.now(),Module.galleryPresented]);
        csv.push([i,t[0],.6*Math.min(1,Math.max(0,(i-119)/120)),-.75+1.5*Math.max(0,(i-359)/120),t[1]].join(","));
        await page.screenshot({path:path.join(output,String(i).padStart(3,"0")+".png")});
        if(errors.length) throw Error(errors[0]);
    }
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
