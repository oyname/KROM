// Run with Node and Playwright installed. Only serve files in the exported folder.
const assert = require("node:assert/strict");
const fs = require("node:fs");
const http = require("node:http");
const path = require("node:path");
const { chromium } = require("playwright");

const dir = path.resolve(process.argv[2] || "projects/WebOrbit/Build/Web");
const entry = process.argv[3] || "index.html";
const bounce = process.argv[4]==="bounce";
const speed = Number(process.argv[4] || 90);
const reverseScript = process.argv[5] === "--reverse";
const server = http.createServer((request, response) => {
    const file = path.basename(request.url.split("?")[0]);
    const src = path.join(dir, file);
    if ((file !== "manifest.json" && !/^[\w-]+\.(?:html|wasm|js|data)$/.test(file)) || !fs.existsSync(src)) {
        response.writeHead(404).end();
        return;
    }
    const mime = {json: "application/json", wasm: "application/wasm", html: "text/html", js: "application/javascript"};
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
        let distinct = 0, ballY=0, ballCount=0, title=0, hint=0, bestText=0;
        for (let i=0; i<pixels.length; i+=4) {
            const r=pixels[i], g=pixels[i+1], b=pixels[i+2];
            if (r!==pixels[0] || g!==pixels[1] || b!==pixels[2]) distinct++;
            const x=(i/4)%w-w/2+.5, y=Math.floor(i/4/w)-h/2+.5;
            const radius=Math.hypot(x,y);
            if (r>225 && g>80 && g<211 && b<135 && y> -h/2+65) { ballY += y; ballCount++; }
            if (r>130 && g>140 && b>150 && y< -h/2+62) title++;
            if (r>130 && g>140 && b>150 && y> h/2-40) hint++;
            if (r>165 && g>120 && b<145 && y< -h/2+62 && x>50) bestText++;
            const dot = r>210 && g>80 && b<135 ? amber :
                radius>80 && radius<120 && g>210 && r<150 && b>110 ? mint : null;
            if (dot) {
                dot[0] += x;
                dot[1] += y;
                dot[2]++;
            }
        }
        return {distinct, ball:ballY/Math.max(1,ballCount),ballCount,title,hint,bestText,dots:[amber,mint].map(([x,y,count])=>({angle: Math.atan2(y,x)*180/Math.PI,count}))};
    }, image.toString("base64"));
}

async function test(browser) {
    const page = await browser.newPage({viewport:{width:640,height:480},hasTouch:true});
    const errors=[];
    let computeChecked=false;
    const offscreen = new Set();
    page.on("pageerror", e=>errors.push(String(e)));
    page.on("console", m=>{
        if(m.text().includes("verified compute result 2 9 20 35")) computeChecked=true;
        const probe = /verified offscreen (color|depth) (64|128)/.exec(m.text());
        if(probe) offscreen.add(probe[1]+probe[2]);
        if(m.type()==="error") errors.push(m.text());
        else console.log(m.text().slice(0,200));
    });
    const url = "http://127.0.0.1:" + server.address().port + "/game/" + entry;
    if (bounce) await page.addInitScript(()=>{
        // Tap the live graph before the destination. Test signal amplitude without
        // changing system volume or requiring a physical audio output.
        const connect = AudioNode.prototype.connect;
        window.peak = 0;
        AudioNode.prototype.connect = function(target,...args) {
            if (target instanceof AudioDestinationNode) {
                const analyser = this.context.createAnalyser();
                analyser.fftSize=4096;
                connect.call(this,analyser);
                const data = new Float32Array(analyser.fftSize);
                setInterval(()=>{
                    analyser.getFloatTimeDomainData(data);
                    for (const sample of data) window.peak=Math.max(window.peak,Math.abs(sample));
                },20);
            }
            return connect.call(this,target,...args);
        };
    });
    const startNavigation=Date.now();
    await page.goto(url);
    await page.waitForFunction(()=>document.querySelector("#status")?.textContent==="",null,{timeout:30000});
    console.log("Status cleared after",Date.now()-startNavigation,"ms");
    console.log(browser.version(), await page.evaluate(async()=>{
        const adapter=await navigator.gpu?.requestAdapter();
        return [adapter?.info.vendor, adapter?.info.architecture, {software:adapter?.info.isFallbackAdapter}];
    }));
    await page.waitForTimeout(1800);
    if (process.env.KROM_PERF_WEB) {
        console.log("Frame metrics",await page.evaluate(async()=>{
            const ticks=[];
            for(let i=0;i<121;i++)
                ticks.push(await new Promise(resolve=>requestAnimationFrame(resolve)));
            const deltas=ticks.slice(1).map((t,i)=>t-ticks[i]).sort((a,b)=>a-b);
            return {
                intervalMedianMs:deltas[59],
                interval95Ms:deltas[113],
                decodedBytes:performance.getEntriesByType("resource").reduce((n,r)=>n+r.decodedBodySize,0),
                jsHeapBytes:performance.memory?.usedJSHeapSize,
            };
        }));
    }
    const startTime=Date.now();
    const start=await frame(page);
    console.log(start, errors);
    assert.ok(start.distinct>5000, "Empty canvas");
    if (bounce) {
        assert.ok(start.title>50 && start.hint>50, "UI label or immediate text absent");
        assert.ok(start.ballCount>50 && start.ball>120, "Missing ball");
        await page.touchscreen.tap(310,220);
        await page.waitForTimeout(500);
        const mid = await frame(page);
        console.log("Ball vertical displacement",mid.ball-start.ball);
        assert.ok(mid.ball < start.ball-140, "Jolt impulse failed");
        await page.waitForTimeout(360);
        const best = () => page.evaluate(()=>localStorage.getItem(JSON.stringify(["KROM","/game/","WebBounce","best"])));
        for(let i=0; i<10 && !await best(); ++i) {
            await page.keyboard.press("Space");
            await page.waitForTimeout(65);
        }
        const peak = await page.evaluate(()=>window.peak);
        console.log("Best",await best(),"Web Audio peak",peak);
        assert.equal(await best(),"1","No saved bounce");
        assert.ok(peak>.0001, "Silent audio graph");
        await page.reload();
        await page.waitForTimeout(1400);
        assert.equal(await best(),"1");
        const reloaded = await frame(page);
        assert.ok(reloaded.ball>120 && reloaded.ball<154, "Ground collision failed");
        console.log("Scoreboard pixels",start.bestText,reloaded.bestText);
        assert.ok(reloaded.bestText>0 && reloaded.bestText!==start.bestText, "Saved score missing from UI");
    } else if (entry==="index.html") {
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
    if (entry === "webgpu_contract_quad.html") assert.ok(computeChecked,"Compute verification not received");
    if (entry === "webgpu_contract_quad.html") assert.equal(offscreen.size,4,"Missing offscreen color/depth readback after resize");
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
        const args = process.env.KROM_SWIFTSHADER === "1" ?
            ["--enable-features=Vulkan","--use-vulkan=swiftshader","--enable-unsafe-webgpu",
             "--use-angle=swiftshader","--enable-unsafe-swiftshader"] : ["--enable-gpu"];
        browser=await chromium.launch({channel:"chrome",headless:true,args});
        await test(browser);
    } catch (error) {
        console.error(error);
        process.exitCode=1;
    } finally {
        if(browser) await browser.close();
        server.close();
    }
});
