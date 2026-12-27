// Mounted files are immutable. Requests share a fetch until their last consumer cancels.
function installKromPackages(Module, plan) {
    const mounted = new Set(), active = new Map(), pending = new Map();
    let restarting = false;
    // The device request can pick a different adapter than the preflight.
    // Once BC files are in MEMFS they must never be mixed with the originals.
    Module.kromOriginalTextures = reason => {
        if (restarting) return true;
        if (!Module.kromBC) return false;
        const url = new URL(location.href);
        if (url.searchParams.has("originalTextures")) return false;
        url.searchParams.set("originalTextures","1");
        restarting = true;
        try {
            console.warn("KROM: restarting with original textures",reason);
            location.replace(url.href);
            return true;
        } catch {
            restarting = false;
            return false;
        }
    };
    function validBC(data) {
        if (data.length < 64 || ![75,82,79,77,66,67,1,0].every((v,i)=>data[i]===v)) return false;
        const view = new DataView(data.buffer,data.byteOffset,data.byteLength);
        const role=view.getUint32(8,true), w=view.getUint32(12,true), h=view.getUint32(16,true);
        const levels=view.getUint32(20,true);
        if (role<1 || role>3 || !w || !h || ((w|h)&3) || w>16384 || h>16384 ||
            levels!==32-Math.clz32(Math.max(w,h))) return false;
        let size=48;
        for (let i=0;i<levels;++i)
            size+=Math.ceil(Math.max(1,w>>i)/4)*Math.ceil(Math.max(1,h>>i)/4)*16;
        return size===data.length;
    }
    const sceneName = path => path.replaceAll("\\", "/").split("/").pop().replace(/\.json$/i, "");
    const sceneParts = path => {
        const name = sceneName(path);
        if (!Object.hasOwn(plan.scenes, name)) throw Error("Unbekannte Szene " + name);
        return plan.scenes[name].filter(id => {
            const mode = plan.packages[id].mode;
            return !mode || mode === (Module.kromBC ? "bc" : "original");
        });
    };
    const ready = path => sceneParts(path).every(id => mounted.has(id));
    const status = document.createElement("section");
    status.style.cssText = "position:fixed;left:1rem;bottom:1rem;max-width:90vw;background:#10131a;color:white;padding:.7rem;z-index:10";
    status.setAttribute("aria-live", "polite");
    document.body.append(status);
    function button(text, fn) {
        const element = document.createElement("button");
        element.textContent = text;
        element.style.marginLeft = ".7rem";
        element.onclick = fn;
        return element;
    }
    function update() {
        status.replaceChildren();
        for (const [name, request] of pending) {
            const line = document.createElement("div");
            const progress = api.progress(name);
            line.textContent = request.error ? name + " · " + request.error :
                name + " · " + Math.floor(100 * progress.loaded / Math.max(1, progress.total)) + " %";
            if (request.error) line.append(button("Wiederholen", () => api.retry(name)));
            if (!request.startup) line.append(button("Abbrechen", () => api.cancel(name)));
            status.append(line);
        }
        status.hidden = !pending.size;
    }
    async function download(id, job) {
        const part = plan.packages[id];
        function invalid(reason) {
            if (part.mode==="bc" && !job.controller.signal.aborted) Module.kromOriginalTextures(reason);
            throw Error(reason);
        }
        const response = await fetch(part.url + "?v=" + part.sha256, {signal: job.controller.signal});
        if (!response.ok) throw Error("HTTP " + response.status);
        const data = new Uint8Array(part.bytes);
        const reader = response.body.getReader();
        try {
            for (;;) {
                const {done, value} = await reader.read();
                if (done) break;
                if (job.loaded + value.length > part.bytes) invalid("Ungültige Paketgröße");
                data.set(value, job.loaded);
                job.loaded += value.length;
                update();
            }
        } finally {
            reader.releaseLock();
        }
        if (job.loaded !== part.bytes) invalid("Unvollständiges Paket");
        if (globalThis.crypto?.subtle) {
            const hash = new Uint8Array(await crypto.subtle.digest("SHA-256", data));
            if (Array.from(hash, x => x.toString(16).padStart(2, "0")).join("") !== part.sha256)
                invalid("Prüfsumme falsch");
        }
        job.controller.signal.throwIfAborted();
        if (part.mode==="bc" && part.files.some(f=>!validBC(data.subarray(f.start,f.end))))
            invalid("Ungültige GPU-Textur");
        const fs = Module.FS;
        for (const {filename, start, end} of part.files) {
            fs.mkdirTree(filename.slice(0, filename.lastIndexOf("/")));
            fs.writeFile(filename, data.subarray(start, end), {canOwn: true});
        }
        mounted.add(id);
    }
    async function acquire(id, request) {
        if (mounted.has(id)) return;
        let job = active.get(id);
        if (!job) {
            job = {controller: new AbortController(), loaded: 0, consumers: new Set()};
            active.set(id, job);
            job.promise = download(id, job).finally(() => {
                if (active.get(id) === job) active.delete(id);
            });
        }
        job.consumers.add(request);
        await job.promise;
    }
    async function run(name, request) {
        request.error = "";
        update();
        try {
            // One part at a time bounds transient allocations for large scenes.
            for (const id of sceneParts(name)) {
                if (pending.get(name) !== request) return;
                await acquire(id, request);
            }
            if (pending.get(name) !== request) return;
            pending.delete(name);
            request.resolve(true);
        } catch (e) {
            if (pending.get(name) === request) request.error = e.message || String(e);
        }
        update();
    }
    const api = Module.kromPacks = {
        ready,
        progress(path) {
            let loaded = 0, total = 0;
            for (const id of sceneParts(path)) {
                total += plan.packages[id].bytes;
                loaded += mounted.has(id) ? plan.packages[id].bytes : active.get(id)?.loaded || 0;
            }
            return {loaded, total};
        },
        preload(path, startup = false) {
            if (ready(path)) return Promise.resolve(true);
            const name = sceneName(path);
            if (pending.has(name)) return pending.get(name).promise;
            const request = {startup};
            request.promise = new Promise(resolve => { request.resolve = resolve; });
            pending.set(name, request);
            run(name, request);
            return request.promise;
        },
        retry(path) {
            const name = sceneName(path), request = pending.get(name);
            if (request?.error) run(name, request);
        },
        cancel(path) {
            const name = sceneName(path), request = pending.get(name);
            if (!request || request.startup) return;
            pending.delete(name);
            for (const [id, job] of active) {
                if (job.consumers.delete(request) && !job.consumers.size) {
                    active.delete(id);
                    job.controller.abort();
                }
            }
            request.resolve(false);
            update();
        },
        // 1 ready, 0 loading or waiting for retry, -1 cancelled/unknown, -2 not requested.
        state(path) {
            const name = sceneName(path);
            if (!Object.hasOwn(plan.scenes, name)) return -1;
            return ready(name) ? 1 : pending.has(name) ? 0 : -2;
        }
    };
    update();
    (Module.preRun ||= []).push(() => {
        Module.addRunDependency("krom-start-scene");
        async function start() {
            Module.kromBC = false;
            if (plan.gpu && globalThis.crypto?.subtle && !Module.kromForceOriginal && !new URLSearchParams(location.search).has("originalTextures")) {
                try {
                    const adapter = await navigator.gpu?.requestAdapter();
                    Module.kromBC = !!adapter?.features.has("texture-compression-bc");
                } catch { /* Original images are the portable path. */ }
            }
            await api.preload(plan.start, true);
            Module.removeRunDependency("krom-start-scene");
        }
        start();
    });
}
