// Network and MEMFS boundary test. Uses real Web Streams, AbortController and WebCrypto.
const assert = require("node:assert/strict");
const path = require("node:path");
const crypto = require("node:crypto");
const script = require("node:fs").readFileSync(path.join(__dirname, "../templates/web/packages.js"), "utf8");
const install = Function(script + "\nreturn installKromPackages")();
const mounted = new Map(), hits = [];
let offline = false, corrupt = false, delay = false, aborted = false;
function element() {
    return {style:{}, setAttribute(){}, append(){}, replaceChildren(){}};
}
global.document = {body:element(), createElement:element};
global.fetch = async (url, opts) => {
    const id = Number(url.split("?")[0]);
    hits.push(id);
    if (offline) return new Response(null,{status:503});
    if (delay) return new Promise((resolve,reject) => opts.signal.addEventListener("abort", () => {
        aborted = true;
        reject(new Error("cancelled"));
    }));
    return new Response(Uint8Array.of(corrupt ? 99 : id));
};
const plan = {
    start:"A", scenes:{A:[0,1],B:[0,2],C:[0,2,3],D:[4]},
    packages:[0,1,2,3,4].map(id=>({
        url:String(id), bytes:1, sha256:crypto.createHash("sha256").update(Buffer.from([id])).digest("hex"),
        files:[{filename:"/project/"+id,start:0,end:1}]
    }))
};
const tick = () => new Promise(resolve=>setTimeout(resolve,30));
(async()=>{
    let start;
    const started = new Promise(resolve=>{start=resolve});
    const Module = {FS:{mkdirTree(){},writeFile(file,data){mounted.set(file,data[0]);}},
        addRunDependency(){},removeRunDependency:start};
    install(Module, plan);
    const packs = Module.kromPacks;
    assert.deepEqual(hits,[]);
    Module.preRun[0]();
    await started;
    assert.deepEqual(hits,[0,1]);
    assert.equal(packs.state("Scenes/A.json"),1);
    assert.equal(packs.state("unknown"),-1);
    assert.equal(packs.state("B"),-2);
    offline = true;
    const req = packs.preload("B");
    await tick();
    assert.equal(packs.state("B"),0);
    assert.equal(packs.state("A"),1);
    assert.equal(mounted.size,2);
    offline = false;
    corrupt = true;
    packs.retry("B");
    await tick();
    assert.equal(mounted.size,2);
    corrupt = false;
    packs.retry("B");
    const more = packs.preload("C");
    assert.equal(await req,true);
    assert.equal(await more,true);
    assert.equal(await packs.preload("C"),true);
    assert.deepEqual(packs.progress("C"),{loaded:3,total:3});
    assert.deepEqual(hits,[0,1,2,2,2,3]);
    delay = true;
    const cancelled = packs.preload("D");
    packs.cancel("D");
    assert.equal(await cancelled,false);
    assert.equal(aborted,true);
    assert.equal(packs.state("D"),-2);
    delay = false;
    assert.equal(await packs.preload("D"),true);
    assert.equal(mounted.size,5);
    const redirects=[];
    global.location = {search:"?quality=1",href:"https://example.test/game/?quality=1#x",
                       replace:url=>redirects.push(url)};
    const payload = new Uint8Array(96); // three 16-byte mips for 4x4
    payload.set([75,82,79,77,66,67,1,0,1,0,0,0,4,0,0,0,4,0,0,0,3]);
    const bc={...plan.packages[1],mode:"bc",bytes:96,
              sha256:crypto.createHash("sha256").update(payload).digest("hex"),
              files:[{filename:"/project/1",start:0,end:96}]};
    const originalFetch=global.fetch;
    global.fetch=async (url,opts)=>{
        if (!url.startsWith("1?")) return originalFetch(url,opts);
        hits.push(1);
        return new Response(payload);
    };
    for (const [supported,forced,expected] of [[true,false,1],[false,false,2],[true,true,2]]) {
        const chosen=[];
        Object.defineProperty(global,"navigator",{configurable:true,value:{gpu:{
            requestAdapter:async()=>({features:new Set(supported?["texture-compression-bc"]:[])})
        }}});
        let done;
        const finished=new Promise(resolve=>{done=resolve});
        const mod={kromForceOriginal:forced,FS:{mkdirTree(){},writeFile(file,data){chosen.push(Number(file.split("/").pop()));}},
                   addRunDependency(){},removeRunDependency:done};
        install(mod,{gpu:true,start:"A",scenes:{A:[0,1,2]},
            packages:[plan.packages[0],bc,{...plan.packages[2],mode:"original"}]});
        const before=hits.length;
        mod.preRun[0]();
        await finished;
        assert.deepEqual(chosen,[0,expected]);
        assert.deepEqual(hits.slice(before),[0,expected]);
        assert.equal(mod.kromOriginalTextures("device failure"),expected===1);
        assert.equal(mod.kromOriginalTextures("second error"),expected===1);
    }
    assert.deepEqual(redirects,["https://example.test/game/?quality=1&originalTextures=1#x"]);
    const damaged={FS:{mkdirTree(){},writeFile(){throw Error("unexpected BC mount")}},
                   addRunDependency(){},removeRunDependency(){throw Error("unexpected startup")}};
    install(damaged,{gpu:true,start:"A",scenes:{A:[0]},packages:[bc]});
    payload[0]=0;
    damaged.preRun[0]();
    await tick();
    assert.equal(redirects.length,2);
    global.location.search="?originalTextures=1";
    const fallback={FS:{mkdirTree(){},writeFile(){}},addRunDependency(){},removeRunDependency(){}};
    install(fallback,{gpu:true,start:"A",scenes:{A:[0,1]},packages:[bc,{...plan.packages[2],mode:"original"}]});
    fallback.preRun[0]();
    await tick();
    assert.equal(fallback.kromBC,false);
    assert.equal(fallback.kromPacks.ready("A"),true);
    assert.equal(fallback.kromOriginalTextures("another failure"),false);
    assert.equal(redirects.length,2);
    // Exercise the same hooks supplied to Playwright without a GPU or a browser.
    global.window=global;
    global.GPUTextureUsage={TEXTURE_BINDING:1,COPY_DST:2};
    global.GPUDevice=class { createTexture(d){return Object.assign(new GPUTexture(),d);} };
    global.GPUTexture=class { destroy(){} };
    global.GPUQueue=class { writeTexture(){} };
    require("./asset_web_benchmark.cjs").install(["A","B"]);
    const device=new GPUDevice(),queue=new GPUQueue(),sample=kromMeasure.sample;
    for (const format of ["bc5-rg-unorm","bc7-rgba-unorm","bc7-rgba-unorm-srgb"]) {
        const texture=device.createTexture({usage:3,format,width:8,height:8,depthOrArrayLayers:2,mipLevelCount:4});
        for (const side of [8,4,2,1])
            queue.writeTexture({texture},null,null,{width:side,height:side,depthOrArrayLayers:2});
        assert.equal(sample.createdByFormat[format],224);
        assert.equal(sample.uploadByFormat[format],224);
        texture.destroy();
    }
    assert.equal(sample.peakTexturePayloadBytes,224);
    assert.equal(sample.textureUploadBytes,672);
    console.log("Web scene loader passed");
})().catch(err=>{console.error(err);process.exitCode=1});
