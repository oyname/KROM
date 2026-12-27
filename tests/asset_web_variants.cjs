// Run against an isolated --quality --gpu-textures export with no scene automation.
// Each mode uses a new browser context. Simulated failures affect only this page.
const {chromium}=require("playwright");
const assert=require("node:assert/strict");
const [url,...modes]=process.argv.slice(2);

function instrument({mode,count}) {
    const original=new URLSearchParams(location.search).has("originalTextures");
    let calls=0,next=0,frames=0;
    const request=GPU.prototype.requestAdapter;
    const dev=GPUAdapter.prototype.requestDevice;
    const upload=GPUQueue.prototype.writeTexture;
    const record=window.probe={done:false,scenes:[],formats:[],requested:false};
    GPU.prototype.requestAdapter=async function(options) {
        ++calls;
        if (!original && mode==="adapter" && calls===2) return null;
        return request.call(this,options);
    };
    GPUAdapter.prototype.requestDevice=async function(desc) {
        record.requested=Array.from(desc?.requiredFeatures||[]).includes("texture-compression-bc");
        if (!original && mode==="device" && record.requested) throw Error("Test: BC device unavailable");
        return dev.call(this,desc);
    };
    GPUQueue.prototype.writeTexture=function(dst,...args) {
        if (dst.texture.format.startsWith("bc")) record.formats.push(dst.texture.format);
        return upload.call(this,dst,...args);
    };
    window.kromMeasure={
        scene(name){record.scenes.push(name);frames=0;},
        frame(){
            if (!record.scenes.length || ++frames!==12) return;
            if (record.scenes.length===count) record.done=true;
            else next=record.scenes.length+1;
        },
        next(){const value=next;next=0;return value;}
    };
}

(async()=>{
    const report=await (await fetch(new URL("asset-report.json",url))).json();
    assert(report.gpuTextures && report.packages.some(p=>p.mode==="bc"),"No BC variants in export");
    const browser=await chromium.launch({channel:"chrome",headless:true,args:["--enable-gpu"]});
    try {
        for (const mode of modes.length?modes:["bc","original","adapter","device","corrupt"]) {
            const page=await browser.newPage({viewport:{width:960,height:540}});
            const target=new URL(url);
            if (mode==="original") target.searchParams.set("originalTextures","1");
            const hits=[],pages=[];
            page.on("request",req=>{
                if (req.isNavigationRequest()) pages.push(req.url());
                const part=report.packages.find(p=>new URL(req.url()).pathname.endsWith("/"+p.url));
                if (part?.mode) hits.push(part.mode);
            });
            page.on("pageerror",error=>console.error(mode,error.message));
            if (mode==="corrupt") await page.route(/-bc-\d+\.data(\?|$)/,route=>
                route.fulfill({status:200,body:Buffer.from([1,2,3])}));
            await page.addInitScript(instrument,{mode,count:report.sceneOrder.length});
            await page.goto(target.href,{waitUntil:"commit"});
            await page.waitForFunction(()=>window.probe?.done,null,{timeout:120000});
            const data=await page.evaluate(()=>window.probe);
            const fallback=mode!=="bc";
            assert.equal(pages.length,["bc","original"].includes(mode)?1:2);
            assert.equal(new URL(page.url()).searchParams.has("originalTextures"),fallback);
            assert.equal(data.requested,!fallback);
            assert.equal(data.formats.length>0,!fallback);
            assert.equal(hits.includes("original"),fallback);
            if (mode==="original") assert(!hits.includes("bc"));
            if (mode==="corrupt" || mode==="bc") assert(hits.includes("bc"));
            assert.deepEqual(data.scenes.map(s=>s.split("/").pop().replace(/\.json$/i,"")),report.sceneOrder);
            console.log(JSON.stringify({mode,pages,hits,formats:[...new Set(data.formats)],scenes:data.scenes}));
            await page.close();
        }
    } finally {await browser.close();}
})().catch(err=>{console.error(err);process.exitCode=1;});
