"""KROM PAK v1. Export a staged desktop project, or verify its entire contents."""
import argparse
import ctypes
import functools
import hashlib
import json
import os
from pathlib import Path
import shutil
import struct
import tempfile
import time
from zlib import crc32

import web_assets

MAGIC = b"KROMPAK\x01"
HEADER = struct.Struct("<8sIIQQII")
FILE = struct.Struct("<QQH")
BLOCK = struct.Struct("<QIIIII")
LIMIT = 64 << 20
MAX_FILE = (1 << 31) - 1
SIZES = (262144, 1048576)


def check(valid, error):
    if not valid:
        raise ValueError(f"KROM PAK: {error}")


def validate(names):
    paths = set()
    folders = set()
    for name in names:
        parts = name.casefold().split("/")
        check(0 < len(name.encode()) <= 1024 and all(
            part and not part.endswith((".", " ")) and
            not any(c in '\\:*?"<>|' or ord(c) < 32 for c in part) for part in parts),
            f"unsafe path {name!r}")
        key = name.casefold()
        ancestors = {"/".join(parts[:i]) for i in range(1, len(parts))}
        check(key not in paths and key not in folders and paths.isdisjoint(ancestors),
              f"duplicate or conflicting path {name!r}")
        paths.add(key)
        folders.update(ancestors)


@functools.cache
def zstd():
    # Build host only. Python 3.14+, python-zstandard, or an installed libzstd.
    try:
        from compression import zstd as lib
        def decode(b, size):
            stream = lib.ZstdDecompressor(options={lib.DecompressionParameter.window_log_max: 20})
            try:
                data = stream.decompress(b, size+1)
            except lib.ZstdError as exc:
                raise ValueError("Invalid Zstd frame") from exc
            check(stream.eof and not stream.unused_data, "incomplete or oversized Zstd frame")
            return data
        return lambda b: lib.compress(b, level=3), decode, "python-"+str(lib.zstd_version)
    except ImportError:
        pass
    try:
        import zstandard as lib
        encoder = lib.ZstdCompressor(level=3)
        decoder = lib.ZstdDecompressor(max_window_size=1048576)

        def decode(b, size):
            try:
                params = lib.get_frame_parameters(b)
                check(params.content_size == size and params.window_size <= size, "Zstd frame bounds")
                return decoder.decompress(b, max_output_size=size, allow_extra_data=False)
            except lib.ZstdError as exc:
                raise ValueError("Invalid Zstd frame") from exc
        return encoder.compress, decode, str(lib.ZSTD_VERSION)
    except ImportError:
        pass
    dll = os.environ.get("KROM_ZSTD_LIBRARY") or (
        next((str(Path(d)/"libzstd.dll") for d in os.get_exec_path()
              if Path(d).is_absolute() and (Path(d)/"libzstd.dll").is_file()), None)
        if os.name == "nt" else "libzstd.so.1")
    if not dll:
        raise RuntimeError("Install zstandard on the export machine or use --codec raw")
    lib = ctypes.CDLL(dll)
    for fn in (lib.ZSTD_compress, lib.ZSTD_decompress):
        fn.restype = ctypes.c_size_t
        fn.argtypes = [ctypes.c_void_p, ctypes.c_size_t, ctypes.c_void_p, ctypes.c_size_t]
    lib.ZSTD_compress.argtypes = [*lib.ZSTD_compress.argtypes, ctypes.c_int]

    def call(fn, data, size, *args):
        buf = ctypes.create_string_buffer(size)
        n = fn(buf, size, data, len(data), *args)
        check(n <= size, "Zstd codec error")
        return buf.raw[:n]
    return (lambda b: call(lib.ZSTD_compress, b, len(b)+65536, 3),
            lambda b, size: call(lib.ZSTD_decompress, b, size), str(lib.ZSTD_versionNumber()))


def encode(stream, files, size, codec):
    check(size in SIZES and codec in {"raw", "zstd"}, "unsupported profile")
    validate(files)
    check(len(files) <= 500000, "file count")
    stream.write(bytes(HEADER.size))
    index = bytearray()
    blocks = bytearray()
    pending = bytearray()
    offset = 0

    def flush():
        raw = bytes(pending)
        pending.clear()
        data = zstd()[0](raw) if codec == "zstd" else raw
        if len(data)*100 > len(raw)*95:
            data = raw
        blocks.extend(BLOCK.pack(stream.tell(), len(data), len(raw), int(data is not raw),
                                 crc32(data), crc32(raw)))
        stream.write(data)

    for name, source in sorted(files.items()):
        length = source.stat().st_size
        check(length <= MAX_FILE, f"file too large: {name}")
        encoded = name.encode()
        index.extend(FILE.pack(offset, length, len(encoded)) + encoded)
        offset += length
        check(len(index) + ((offset+size-1)//size)*BLOCK.size <= LIMIT, "index too large")
        with source.open("rb") as f:
            while data := f.read(size-len(pending)):
                pending.extend(data)
                if len(pending) == size:
                    flush()
    if pending:
        flush()
    index.extend(blocks)
    header = HEADER.pack(MAGIC, size, len(files), stream.tell(), len(index), len(blocks)//BLOCK.size, 0)
    stream.write(index)
    stream.seek(0)
    stream.write(header[:-4] + struct.pack("<I", crc32(index, crc32(header[:-4]))))


def verify(path, expected=None, sources=None):
    """Stream every block exactly once. Compare per-file hashes and optionally every source byte."""
    with path.open("rb") as f:
        header = f.read(HEADER.size)
        check(len(header) == HEADER.size, "truncated header")
        magic, size, count, pos, n, blocks, checksum = HEADER.unpack(header)
        check(magic == MAGIC and size in SIZES and count <= 500000, "invalid header")
        check(pos >= HEADER.size and blocks*BLOCK.size <= n <= LIMIT and pos+n == path.stat().st_size,
              "index bounds")
        f.seek(pos)
        index = f.read(n)
        check(len(index) == n and crc32(index, crc32(header[:-4])) == checksum, "index checksum")
        files = {}
        compact = {}
        cursor = offset = 0
        end = n-blocks*BLOCK.size
        for _ in range(count):
            check(cursor+FILE.size <= end, "file entry")
            start, length, chars = FILE.unpack_from(index, cursor)
            cursor += FILE.size
            check(start == offset and length <= MAX_FILE and cursor+chars <= end, "file bounds")
            name = index[cursor:cursor+chars].decode()
            cursor += chars
            check(name not in files, "duplicate")
            files[name] = length
            compact[name] = 0
            offset += length
        validate(files)
        check(cursor == end and blocks == (offset+size-1)//size, "index layout")
        if expected is not None:
            check(files.keys() == expected.keys(), "unexpected files")
        f.seek(HEADER.size)
        remaining = 0
        disk = 0
        decoded = 0.0
        reads = []
        for name, length in files.items():
            digest = hashlib.sha256()
            src = sources[name].open("rb") if sources else None
            try:
                while length:
                    if not remaining:
                        start_time = time.perf_counter()
                        start, disk, raw, codec, stored_crc, raw_crc = BLOCK.unpack_from(index, cursor)
                        cursor += BLOCK.size
                        check(start == f.tell() and 0 < disk <= raw == min(size, offset)
                              and start+disk <= pos and codec in (0, 1)
                              and (disk == raw) == (codec == 0), "block bounds")
                        data = f.read(disk)
                        check(len(data) == disk and crc32(data) == stored_crc, "stored block checksum")
                        if codec:
                            t = time.process_time()
                            data = zstd()[1](data, raw)
                            decoded += time.process_time()-t
                        check(len(data) == raw and crc32(data) == raw_crc, "raw block checksum")
                        reads.append((time.perf_counter()-start_time)*1000)
                        remaining = raw
                        offset -= raw
                    take = min(length, remaining)
                    part = memoryview(data)[raw-remaining:raw-remaining+take]
                    digest.update(part)
                    if src:
                        check(src.read(take) == part, f"byte mismatch: {name}")
                    compact[name] += disk*remaining//raw - disk*(remaining-take)//raw
                    remaining -= take
                    length -= take
                if src:
                    check(not src.read(1), f"size mismatch: {name}")
                if expected is not None:
                    check(digest.hexdigest() == expected[name]["sha256"], f"hash mismatch: {name}")
            finally:
                if src:
                    src.close()
        check(f.tell() == pos, "unexpected trailing data")
        return compact, decoded*1000, reads


def build(path, files, records, size, codec):
    with tempfile.TemporaryDirectory(dir=path.parent) as tmp:
        product = Path(tmp)/"new.pak"
        with product.open("wb") as stream:
            encode(stream, files, size, codec)
        result = verify(product, records, files)
        product.replace(path)
        return result


def export(project, stage, previous=None, size=262144, codec="zstd", gpu=None, encoder=None):
    begin = time.perf_counter()
    config = json.loads((project/"krom-project.json").read_text(encoding="utf-8-sig"))
    if codec == "auto":
        try:
            zstd()
            codec = "zstd"
        except (RuntimeError, OSError):
            print("No Zstd library on build host. Using raw PAK blocks.")
            codec = "raw"
    print("[0/1] KROM PAK: scanning project", flush=True)
    report = web_assets.inventory(project, config)
    root = (project/config.get("assetRoot", "Assets")).resolve()
    check(stage.resolve() != project and not stage.resolve().is_relative_to(root),
          "use a separate staging directory")
    dest = stage/"Content"
    check(dest.resolve().parent == stage.resolve(), "invalid Content directory")
    dest.mkdir(parents=True, exist_ok=True)
    records = report["assets"]
    if gpu is None:
        gpu=config.get("settings",{}).get("gpuTextures") is True
    generated={}
    if gpu:
        import gpu_textures
        generated=gpu_textures.prepare(project,root,report,encoder)
    report["gpuTextures"]=gpu
    validate(records)
    tool = [web_assets.sha(Path(__file__)), web_assets.sha(Path(web_assets.__file__))]
    profile = [report["profile"], size, codec, zstd()[2] if codec == "zstd" else None]
    groups = {}
    for key, record in records.items():
        if codec == "loose":
            output = dest/key
            output.parent.mkdir(exist_ok=True, parents=True)
            check(output.resolve().is_relative_to(dest.resolve()), "invalid output path")
            shutil.copyfile(generated.get(key,root/key), output)
            check(web_assets.sha(output) == record["sha256"], f"copy mismatch: {key}")
        else:
            groups.setdefault(record["group"], {})[key] = record
    packages = []
    for group, items in sorted(groups.items()):
        deps = {dep: records[dep]["sha256"] for entry in items.values() for dep in entry["dependencies"]}
        payload = json.dumps([tool, profile, items, deps], sort_keys=True).encode()
        name = hashlib.sha256(payload).hexdigest()+".pak"
        path = dest/name
        sources = {key: generated.get(key,root/key) for key in items}
        result = None
        if previous and (previous/name).is_file():
            shutil.copyfile(previous/name, path)
            try:
                result = verify(path, items, sources)
            except (OSError, ValueError):
                path.unlink()
        hit = result is not None
        sizes, decode_ms, reads = result or build(path, sources, items, size, codec)
        for key in items:
            items[key].update(exportBytes=sizes[key], package=name)
        print(f"[{len(packages)+1}/{len(groups)}] KROM PAK: verified {len(items)} files", flush=True)
        packages.append(dict(name=name, group=group, cacheHit=hit, bytes=path.stat().st_size,
                             sha256=web_assets.sha(path), verifyDecodeCpuMs=decode_ms,
                             verifyReadMs=reads))
    report.update(packages=packages, codec=codec, blockBytes=size, tool=tool,
                  exportMs=(time.perf_counter()-begin)*1000)
    (stage/"asset-report.json").write_text(json.dumps(report, indent=2), encoding="utf-8")
    config_path = stage/"krom-project.json"
    cfg = json.loads(config_path.read_text(encoding="utf-8-sig")) if config_path.exists() else config
    cfg.update(assetRoot="Content", sceneOrder=report["sceneOrder"], buildExclude=report["buildExclude"],
               editorScene="Scenes/"+report["sceneOrder"][0]+".json")
    cfg.setdefault("settings",{})["gpuTextures"]=gpu
    if packages:
        cfg["assetPackages"] = [p["name"] for p in packages]
    else:
        cfg.pop("assetPackages",None)
    tmp = stage/"krom-project.json.tmp"
    tmp.write_text(json.dumps(cfg, ensure_ascii=False, indent=2), encoding="utf-8")
    tmp.replace(config_path)
    return report


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("project", type=Path)
    parser.add_argument("--stage", type=Path)
    parser.add_argument("--loose", action="store_true", help="Export verified loose reference files")
    parser.add_argument("--previous", type=Path, help="previous Content directory")
    parser.add_argument("--block", type=int, choices=SIZES, default=SIZES[0])
    parser.add_argument("--codec", choices=["raw", "zstd", "auto"], default="auto")
    parser.add_argument("--gpu-textures", action=argparse.BooleanOptionalAction, default=None)
    parser.add_argument("--texture-encoder", type=Path)
    args = parser.parse_args()
    if args.stage:
        project = args.project.resolve()
        dest = args.stage.resolve()
        check(dest != project and not dest.is_relative_to(project/"Assets"), "use a separate staging directory")
        result = export(project, dest, args.previous, args.block, "loose" if args.loose else args.codec, args.gpu_textures, args.texture_encoder)
        print(f'{len(result["assets"])} files, {len(result["packages"])} packages, {result["exportMs"]:.1f} ms')
    else:
        print(len(verify(args.project)[0]), "files verified")
