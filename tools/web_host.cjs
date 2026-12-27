// Local benchmark host. Plain hosting uses exactly the same files without --brotli.
const fs = require("node:fs");
const path = require("node:path");
const http = require("node:http");
const zlib = require("node:zlib");
const {pipeline} = require("node:stream");
const root = fs.realpathSync(process.argv[2]);
const br = process.argv.includes("--brotli");
const types = {".html":"text/html; charset=utf-8", ".js":"application/javascript",
    ".wasm":"application/wasm", ".data":"application/octet-stream", ".json":"application/json"};
if (!fs.existsSync(path.join(root, "index.html"))) throw Error("Missing index.html");
const server = http.createServer((req,res)=>{
    let file, url, stat;
    try {
        url = new URL(req.url,"http://localhost");
        const rel = decodeURIComponent(url.pathname).slice(1) || "index.html";
        file = fs.realpathSync(path.resolve(root,rel));
        if (!file.startsWith(root+path.sep)) throw Error("outside root");
        stat = fs.statSync(file);
        if (!stat.isFile() || !["GET","HEAD"].includes(req.method)) throw Error("invalid file");
    } catch {
        res.writeHead(404).end();
        return;
    }
    const ext = path.extname(file);
    const versioned = /^[a-f0-9]{64}$/.test(url.searchParams.get("v") || "");
    const compress = br && ext in types && (req.headers["accept-encoding"] || "").split(",")
        .some(entry=>/^br(?:\s*;\s*q=(?:1(?:\.0*)?|0?\.\d*[1-9]\d*))?$/i.test(entry.trim()));
    const headers = {"Content-Type":types[ext] || "application/octet-stream",
        "Cache-Control": versioned ? "private, max-age=86400, immutable" : "no-cache",
        Vary:"Accept-Encoding"};
    // Unversioned exports must also benefit from the browser's warm cache.
    const tag = [stat.ino,stat.size,stat.mtimeMs,stat.ctimeMs,compress?"br":"plain"].join("-");
    headers.ETag = 'W/"'+tag+'"';
    if ((req.headers["if-none-match"] || "").split(",").some(value=>{
        const item = value.trim();
        return item==="*" || item===headers.ETag || item===headers.ETag.slice(2);
    })) {
        res.writeHead(304,headers).end();
        return;
    }
    if (compress) headers["Content-Encoding"]="br";
    else headers["Content-Length"]=stat.size;
    res.writeHead(200,headers);
    if (req.method==="HEAD") return res.end();
    const streams = [fs.createReadStream(file)];
    if (compress) streams.push(zlib.createBrotliCompress({params:{[zlib.constants.BROTLI_PARAM_QUALITY]:4}}));
    pipeline(...streams,res,()=>{});
});
server.listen(Number(process.env.PORT || 0),"127.0.0.1",()=>{
    console.log("http://127.0.0.1:"+server.address().port+"/");
});
