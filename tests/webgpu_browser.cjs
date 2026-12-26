// Run with Node and Playwright installed. Only serve files in the exported folder.
const assert = require("node:assert/strict");
const fs = require("node:fs");
const http = require("node:http");
const path = require("node:path");
const { chromium } = require("playwright");

const dir = path.resolve(process.argv[2] || "projects/WebOrbit/Build/Web");
const entry = process.argv[3] || "index.html";
const speed = Number(process.argv[4] || 90);
const reverseScript = process.argv[5] === "--reverse";
const server = http.createServer((request, response) => {
    const file = path.basename(request.url.split("?")[0]);
    const src = path.join(dir, file);
    if (!/^[\w-]+\.(?:html|wasm|js|data)$/.test(file) || !fs.existsSync(src)) {
        response.writeHead(404).end();
        return;
    }
    const mime = {wasm: "application/wasm", html: "text/html", js: "application/javascript"};
    response.setHeader("Content-Type", mime[file.split(".").pop()] || "application/octet-stream");
    fs.createReadStream(src).pipe(response);
});

async function frame(page) {
    const image = await page.screenshot();
    return page.evaluate(async data => {
        const bitmap = await createImageBitmap(await (await fetch("data:image/png;base64," + data)).blob());
        const {width: w,height: h} = bitmap;
        const ctx = new OffscreenCanvas(w,h).getContext("2d");
        ctx.drawImage(bitmap,0,0);
        const pixels = ctx.getImageData(0,0,w,h).data;
        const amber = [0,0,0], mint = [0,0,0];
        let distinct = 0;
        for (let i=0; i<pixels.length; i+=4) {
            const r=pixels[i], g=pixels[i+1], b=pixels[i+2];
            if (r!==pixels[0] || g!==pixels[1] || b!==pixels[2]) distinct++;
            const x=(i/4)%w-w/2+.5, y=Math.floor(i/4/w)-h/2+.5;
            const radius=Math.hypot(x,y);
            const dot = r>210 && g>80 && b<135 ? amber :
                radius>80 && radius<120 && g>210 && r<150 && b>110 ? mint : null;
            if (dot) {
                dot[0] += x;
                dot[1] += y;
                dot[2]++;
            }
        }
        return {distinct, dots:[amber,mint].map(([x,y,count])=>({angle: Math.atan2(y,x)*180/Math.PI,count}))};
    }, image.toString("base64"));
}

async function test(browser) {
    const page = await browser.newPage({viewport:{width:640,height:480},hasTouch:true});
    const errors=[];
    page.on("pageerror", e=>errors.push(String(e)));
    page.on("console", m=>{
        if(m.type()==="error") errors.push(m.text());
        else console.log(m.text().slice(0,200));
    });
    const url = "http://127.0.0.1:" + server.address().port + "/game/" + entry;
    await page.goto(url);
    console.log(browser.version(), await page.evaluate(async()=>{
        const adapter=await navigator.gpu?.requestAdapter();
        return [adapter?.info.vendor, adapter?.info.architecture, {software:adapter?.info.isFallbackAdapter}];
    }));
    await page.waitForTimeout(1800);
    const startTime=Date.now();
    const start=await frame(page);
    console.log(start, errors);
    assert.ok(start.distinct>5000, "Empty canvas");
    if (entry==="index.html") {
        await page.waitForTimeout(850);
        const seconds = (Date.now()-startTime)/1000;
        const end=await frame(page);
        const [amber,mint]=end.dots.map((dot,i)=>{
            assert.ok(dot.count>30, "Orbit marker missing");
            return (dot.angle-start.dots[i].angle+540)%360-180;
        });
        console.log("Angular deltas in degrees",amber,mint);
        assert.ok(Math.abs(amber)>20 && Math.abs(amber+mint*speed/45)<5, "Check speedDegPerSecond fields");
        assert.ok(Math.sign(amber)===(reverseScript ? 1 : -1), "Check script direction");
        assert.ok(Math.abs(Math.abs(amber)/seconds-speed)<speed*0.25, "Check rotation speed");
        await page.touchscreen.tap(310,220);
        await page.waitForTimeout(200);
        const paused=await page.screenshot();
        await page.waitForTimeout(300);
        assert.ok(paused.equals(await page.screenshot()),"Touch did not pause");
        await page.keyboard.press("Space");
        await page.waitForTimeout(300);
        assert.ok(!paused.equals(await page.screenshot()),"Keyboard did not resume");
        await page.mouse.click(100,100);
        await page.waitForTimeout(200);
        const stopped=await page.screenshot();
        await page.waitForTimeout(300);
        assert.ok(stopped.equals(await page.screenshot()),"Mouse did not pause");
        const touch = await page.context().newCDPSession(page);
        await touch.send("Input.dispatchTouchEvent", {type:"touchStart",touchPoints:[
            {x:125,y:120,id:3}, {x:480,y:240,id:8}
        ]});
        await page.waitForTimeout(100);
        const reverse = await frame(page);
        await page.waitForTimeout(500);
        const next = await frame(page);
        const backwards = (next.dots[0].angle-reverse.dots[0].angle+540)%360-180;
        console.log("Two-finger delta",backwards);
        assert.ok(backwards*amber<0 && Math.abs(backwards)>10,"Two simultaneous contacts did not reverse motion");
        await touch.send("Input.dispatchTouchEvent",{type:"touchCancel",touchPoints:[]});
        await touch.detach();
    }
    for(let i=0;i<20;i++) {
        await page.setViewportSize({width:460-3*i,height:460+5*i});
        await page.waitForTimeout(45);
    }
    await page.waitForTimeout(300);
    assert.ok((await frame(page)).distinct>2500, "Resize failed");
    assert.deepEqual(errors,[]);
    if (entry === "webgpu_smoke.html") {
        const noGpu = await browser.newPage();
        await noGpu.addInitScript(()=>Object.defineProperty(navigator, "gpu", {value:undefined}));
        await noGpu.goto(url);
        await noGpu.getByText("WebGPU unavailable", {exact:false}).waitFor({timeout:5000});
        await noGpu.close();
    }
    console.log("PASS",entry);
}

server.listen(0,"127.0.0.1",async()=>{
    let browser;
    try {
        browser=await chromium.launch({channel:"chrome",headless:true,args:["--enable-gpu"]});
        await test(browser);
    } catch (error) {
        console.error(error);
        process.exitCode=1;
    } finally {
        if(browser) await browser.close();
        server.close();
    }
});
