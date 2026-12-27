// node tests/webgpu_rendergraph.cjs <web build>/bin [baseline bin]
// Install Playwright and Chrome. KROM_SWIFTSHADER=1 enables software rendering.
const assert = require("node:assert/strict");
const http = require("node:http");
const fs = require("node:fs");
const path = require("node:path");
const { chromium } = require("playwright");

function instrument(captures) {
    window.samples = [];
    const request = GPUAdapter.prototype.requestDevice;
    GPUAdapter.prototype.requestDevice = async function(...args) {
        window.testDevice = await request.apply(this,args);
        return testDevice;
    };
    let counts = {};
    for (const [type, methods] of [
        [GPUQueue, ["submit"]],
        [GPUDevice, ["createBindGroup", "createRenderPipeline", "createComputePipeline"]],
        [GPUTexture, ["createView"]],
        [GPURenderPassEncoder, ["draw", "drawIndexed"]],
        [GPUComputePassEncoder, ["dispatchWorkgroups"]],
    ]) {
        for (const name of methods) {
            const original = type.prototype[name];
            type.prototype[name] = function(...args) {
                counts[name] = (counts[name] || 0) + 1;
                return original.apply(this, args);
            };
        }
    }
    // Drive simulation time by submitted frames. A missed animation tick
    // leaves the pose unchanged even on a slow software adapter.
    performance.now = () => 1000 + samples.length * (1000 / 60);
    const start = Date.now();
    Date.now = () => start + Math.round(samples.length * (1000 / 60));
    // Pace the game loop for comparisons only. Both implementations must
    // see the same number of game updates even when the GPU falls behind.
    const schedule = requestAnimationFrame.bind(window);
    let submitted = Promise.resolve();
    window.requestAnimationFrame = callback => schedule(async t => {
        await submitted;
        // A gallery hold normally stops only rendering. Stop simulation ticks
        // as well, since FrameClock smooths even zero-duration ticks.
        while (window.Module?.galleryHold) await new Promise(resolve => setTimeout(resolve,10));
        callback(t);
    });
    window.kromMeasure = {
        next: () => 0,
        frame() {
            submitted = testDevice.queue.onSubmittedWorkDone();
            samples.push(counts);
            counts = {};
            if (captures.includes(samples.length)) {
                Module.galleryHold = true;
                // Read the submitted texture before the browser recycles it.
                // A desktop screenshot may still contain the prior presentation.
                const image = document.createElement("canvas");
                image.width = Module.canvas.width;
                image.height = Module.canvas.height;
                const ctx = image.getContext("2d");
                ctx.drawImage(Module.canvas,0,0);
                const pixels = new Uint32Array(ctx.getImageData(0,0,image.width,image.height).data.buffer);
                if (!pixels.some(pixel => pixel !== pixels[0])) throw Error("Uniform WebGPU readback");
                window.captured = image.toDataURL();
            }
        }
    };
}

async function run(browser, dir, file, baseline) {
    const server = http.createServer((req, res) => {
        const name = req.url.slice(1).split("?")[0];
        const src = path.join(dir,name);
        if (!/^[\w-]+\.(html|js|wasm|data)$/.test(name) || !fs.existsSync(src))
            return res.writeHead(404).end();
        const types = { wasm:"application/wasm", html:"text/html", js:"application/javascript" };
        res.setHeader("Content-Type", types[name.split(".")[1]] || "application/octet-stream");
        fs.createReadStream(src).pipe(res);
    });
    await new Promise(resolve => server.listen(0, "127.0.0.1", resolve));
    const page = await browser.newPage({viewport:{width:480,height:300}});
    const errors = [], messages = [], images = [];
    page.on("pageerror", e => errors.push(e.message));
    page.on("console", m => {
        messages.push(m.text());
        if (m.type() === "error" || /validation|Device lost|frame failed|Unsupported WebGPU/i.test(m.text()))
            errors.push(m.text());
    });
    try {
        const quad = file.startsWith("webgpu_contract");
        const smoke = file.startsWith("webgpu_smoke");
        if (smoke) await page.addInitScript(() => {
            window.draws = 0;
            const draw = GPURenderPassEncoder.prototype.draw;
            GPURenderPassEncoder.prototype.draw = function(...args) {
                ++window.draws;
                return draw.apply(this,args);
            };
        });
        const room = file.startsWith("webgpu_room");
        const captures = room ? [4,8,12,14,16,18,20,22,24,26,28,30,32,34,36,38] : [4,9,14];
        if (!quad && !smoke) await page.addInitScript(instrument,captures);
        await page.goto("http://127.0.0.1:" + server.address().port + "/" + file);
        if (smoke) {
            await page.waitForFunction(() => window.draws >= 5);
            assert.deepEqual(errors, []);
            return;
        }
        if (quad) {
            for (const size of [64,128]) {
                if (size === 128) await page.setViewportSize({width:512,height:320});
                for (let i=0; i<200 && !errors.length && !messages.includes("KROM: verified offscreen depth "+size); ++i)
                    await page.waitForTimeout(100);
                assert.deepEqual(errors, []);
                for (const kind of ["color","depth"])
                    assert(messages.includes("KROM: verified offscreen "+kind+" "+size), messages.join("\n"));
            }
            assert(messages.includes("KROM: verified compute result 2 9 20 35"));
            assert(messages.includes("KROM: verified multiple bindings and indirect dispatch"));
            return;
        }
        for (const n of captures) {
            if (!room && n === 14) await page.setViewportSize({width:512,height:320});
            if (n > 4) await page.evaluate(() => { Module.galleryHold = false; });
            await page.waitForFunction(n => samples.length >= n, n, {timeout:90000,polling:50});
            assert.deepEqual(errors, []);
            const frame = await page.evaluate(() => samples.at(-1));
            console.log(file, n, frame);
            assert(frame.drawIndexed > 0);
            if (!room && file.includes("effects=15")) assert(frame.dispatchWorkgroups >= 8 && frame.draw === 4);
            if (!baseline) {
                assert.equal(frame.submit, 1);
                if (!file.includes("quality")) {
                    assert.equal(frame.createView, 1);
                    assert.equal(frame.createBindGroup || 0, 0);
                }
            }
            const encoded = await page.evaluate(() => window.captured.split(",")[1]);
            images.push(Buffer.from(encoded, "base64"));
            if (room && process.env.KROM_CAPTURE_DIR)
                fs.writeFileSync(path.join(process.env.KROM_CAPTURE_DIR, (baseline ? "before-" : "after-")+n+".png"),images.at(-1));
        }
        if (file === "textured_cube_webgpu.html" && !baseline) {
            // A validation error must allow the next frame. Destroying the
            // active device must stop the loop instead of submitting again.
            await page.evaluate(() => {
                testDevice.createBuffer({size:4,usage:0});
                Module.galleryHold = false;
            });
            await page.waitForFunction(() => samples.length >= 18);
            assert(messages.some(m => m.includes("WebGPU validation")),messages.join("\n"));
            await page.evaluate(() => testDevice.destroy());
            await page.waitForFunction(() => document.body.innerText.includes("Device lost"));
            const stopped = await page.evaluate(() => samples.length);
            await page.waitForTimeout(200);
            assert.equal(await page.evaluate(() => samples.length),stopped);
        }
        if (room) {
            assert(images[0].equals(images[3]), "stationary camera changed");
            assert(!images[3].equals(images[7]), "camera never moved");
            assert(!images[10].equals(images.at(-1)), "occluder never moved");
        }
        return images;
    } catch (e) {
        console.error(messages.slice(-12));
        throw e;
    } finally {
        await page.close();
        server.close();
    }
}

(async () => {
    const args = process.env.KROM_SWIFTSHADER === "1" ?
        ["--enable-features=Vulkan","--use-vulkan=swiftshader","--enable-unsafe-webgpu",
         "--use-angle=swiftshader","--enable-unsafe-swiftshader"] : ["--enable-gpu"];
    const browser = await chromium.launch({channel:"chrome", headless:true, args});
    try {
        const roomOnly = process.argv.includes("--room");
        if (!roomOnly) {
            await run(browser, process.argv[2], "webgpu_smoke.html");
            await run(browser, process.argv[2], "webgpu_contract_quad.html");
        }
        for (const file of roomOnly ? ["webgpu_room_test.html?quality=1&effects=15"] : ["textured_cube_webgpu.html", "sprite_2d_webgpu.html",
                            "textured_cube_webgpu.html?quality=1&effects=0",
                            "textured_cube_webgpu.html?quality=1&effects=15"]) {
            const actual = await run(browser, process.argv[2], file, false);
            if (process.argv[3] && process.argv[3] !== "--room") {
                const expected = await run(browser, process.argv[3], file, true);
                for (let i=0; i<actual.length; ++i) {
                    if (actual[i].equals(expected[i])) continue;
                    const out = fs.mkdtempSync(path.join(require("node:os").tmpdir(),"krom-diff-"));
                    fs.writeFileSync(path.join(out,"before.png"),expected[i]);
                    fs.writeFileSync(path.join(out,"after.png"),actual[i]);
                    assert.fail(file+" screenshot mismatch "+i+" in "+out);
                }
            }
        }
    } finally { await browser.close(); }
})().catch(e => { console.error(e); process.exitCode = 1; });
