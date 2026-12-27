#include "platform/AssetMetrics.hpp"
#include "platform/AssetFile.hpp"
#include "core/PathUtf8.hpp"
#include "core/Debug.hpp"
#include "jobs/JobSystem.hpp"
#include <algorithm>
#include <array>
#include <cstring>
#include <list>
#include <map>
#include <shared_mutex>
#include <unordered_map>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
extern "C" size_t ZSTD_decompress(void*, size_t, const void*, size_t);
#endif

namespace engine::platform {
namespace fs = std::filesystem;
#ifdef _WIN32
namespace {
using Bytes = std::vector<uint8_t>;
using Data = std::shared_ptr<const Bytes>;

uint32_t Crc(const uint8_t* bytes, size_t count, uint32_t previous = 0)
{
    static constexpr auto table = [] {
        std::array<uint32_t,256> entries{};
        for (uint32_t i = 0; i < 256; ++i)
        {
            uint32_t v = i;
            for (int j = 0; j < 8; ++j) v = (v >> 1) ^ ((v & 1) ? 0xedb88320u : 0u);
            entries[i] = v;
        }
        return entries;
    }();
    uint32_t value = ~previous;
    for (size_t i = 0; i < count; ++i)
        value = table[(value ^ bytes[i]) & 255] ^ (value >> 8);
    return ~value;
}

#pragma pack(push,1)
struct Header
{
    char magic[8];
    uint32_t chunk, count;
    uint64_t index, size;
    uint32_t blocks, crc;
};
struct Entry { uint64_t start, size; uint16_t chars; };
struct Block { uint64_t offset; uint32_t stored, raw, codec, diskCrc, crc; };
#pragma pack(pop)
static_assert(sizeof(Header)==40 && sizeof(Entry)==18 && sizeof(Block)==28);

std::string Key(std::string s)
{
    // Match Windows' case-insensitive lookup for non-ASCII asset names as well.
    if (std::any_of(s.begin(),s.end(),[](unsigned char c) { return c >= 128; }))
    {
        const auto wide = WideFromUtf8(s);
        const int length = static_cast<int>(wide.size());
        const int n = LCMapStringEx(LOCALE_NAME_INVARIANT, LCMAP_LOWERCASE,
                                    wide.data(),length,nullptr,0,nullptr,nullptr,0);
        if (n > 0)
        {
            std::wstring folded(n,L' ');
            if (LCMapStringEx(LOCALE_NAME_INVARIANT, LCMAP_LOWERCASE,wide.data(),length,
                              folded.data(),n,nullptr,nullptr,0) == n)
                return PathToGenericUtf8(fs::path(folded));
        }
    }
    for (char& c : s) if (c >= 'A' && c <= 'Z') c += 'a'-'A';
    return s;
}

bool Valid(const std::string& path)
{
    if (path.empty() || path.back() == '/' || path.find_first_of("\\:*?\"<>|") != std::string::npos ||
        PathToGenericUtf8(PathFromUtf8(path)) != path) return false;
    size_t start = 0;
    for (size_t i = 0; i <= path.size(); ++i)
    {
        if (i == path.size() || path[i] == '/')
        {
            if (i == start || path[i-1] == '.' || path[i-1] == ' ') return false;
            start = i+1;
        }
        else if (static_cast<unsigned char>(path[i]) < 32) return false;
    }
    return true;
}

struct Archive
{
    fs::path path;
    uint32_t chunk;
    std::vector<Block> blocks;
};
struct File
{
    const Archive* archive = nullptr; // null for a directory
    std::string name;
    uint64_t start = 0, size = 0;
};

struct Mount
{
    fs::path root;
    std::list<Archive> archives;
    std::map<std::string, File> files;
    jobs::JobSystem jobs;

    bool Add(const fs::path& path)
    {
        std::ifstream in(path, std::ios::binary | std::ios::ate);
        if (!in) return false;
        const auto length = static_cast<uint64_t>(in.tellg());
        Header h{};
        in.seekg(0);
        if (!in.read(reinterpret_cast<char*>(&h), sizeof h) || std::memcmp(h.magic,"KROMPAK\1",8)
            || (h.chunk != 262144 && h.chunk != 1048576) || h.count > 500000
            || h.index < sizeof h || h.index > length || h.size != length-h.index
            || h.size > (64u<<20) || h.blocks > h.size/sizeof(Block)) return false;
        Bytes index(static_cast<size_t>(h.size));
        in.seekg(h.index);
        if (h.size && !in.read(reinterpret_cast<char*>(index.data()), h.size)) return false;
        if (Crc(index.data(),index.size(),Crc(reinterpret_cast<uint8_t*>(&h),36)) != h.crc) return false;

        auto& archive = archives.emplace_back();
        archive.path = path;
        archive.chunk = h.chunk;
        size_t cursor = 0;
        uint64_t offset = 0;
        const size_t end = index.size()-h.blocks*sizeof(Block);
        for (uint32_t i = 0; i < h.count; ++i)
        {
            Entry e{};
            if (end-cursor < sizeof e) return false;
            std::memcpy(&e, index.data()+cursor, sizeof e);
            cursor += sizeof e;
            if (e.start != offset || e.size > 0x7fffffffu || !e.chars || e.chars > 1024 ||
                end-cursor < e.chars) return false;
            std::string name(reinterpret_cast<char*>(index.data()+cursor), e.chars);
            if (!Valid(name)) return false;
            cursor += e.chars;
            offset += e.size;
            const auto key = Key(name);
            if (!files.emplace(key, File{&archive,name,e.start,e.size}).second) return false;
            for (auto k = key.find('/'); k != key.npos; k = key.find('/', k+1))
            {
                if (files.try_emplace(key.substr(0,k),File{nullptr,name.substr(0,k)}).first->second.archive)
                    return false;
            }
        }
        if (cursor != end || (offset+h.chunk-1)/h.chunk != h.blocks) return false;
        archive.blocks.resize(h.blocks);
        if (h.blocks) std::memcpy(archive.blocks.data(),index.data()+end,h.blocks*sizeof(Block));
        uint64_t pos = sizeof h;
        for (const Block& b : archive.blocks)
        {
            if (b.offset != pos || !b.stored || b.stored > b.raw || b.codec > 1 ||
                (b.codec == 0) != (b.stored == b.raw) || b.raw != std::min<uint64_t>(offset,h.chunk))
                return false;
            pos += b.stored;
            offset -= b.raw;
        }
        return pos == h.index;
    }

    static uint64_t ThreadCpu100ns()
    {
        FILETIME created{}, exited{}, kernel{}, user{};
        if (!GetThreadTimes(GetCurrentThread(), &created, &exited, &kernel, &user)) return 0;
        return (uint64_t(kernel.dwHighDateTime) << 32) + kernel.dwLowDateTime +
               (uint64_t(user.dwHighDateTime) << 32) + user.dwLowDateTime;
    }

    static Data Decode(std::ifstream& in, const Block& b)
    {
        Bytes disk(b.stored);
        in.seekg(b.offset);
        if (!in.read(reinterpret_cast<char*>(disk.data()),b.stored) || Crc(disk.data(),disk.size()) != b.diskCrc)
            return {};
        if (!b.codec) return b.diskCrc == b.crc ? std::make_shared<Bytes>(std::move(disk)) : Data{};
#ifdef _WIN32
        auto raw = std::make_shared<Bytes>(b.raw);
        const auto start = metrics::enabled ? ThreadCpu100ns() : 0;
        const auto result = ZSTD_decompress(raw->data(),raw->size(),disk.data(),disk.size());
        if (metrics::enabled)
        {
            const auto end = ThreadCpu100ns();
            if (end >= start) metrics::decodeCpu100ns += end-start;
        }
        if (result == raw->size() && Crc(raw->data(),raw->size()) == b.crc) return raw;
#endif
        return {};
    }

    // Only the first reader of a block performs I/O. Other requests can wait
    // without holding the cache lock. Cache keys point into immutable archives.
    std::mutex mutex;
    std::list<const Block*> recent;
    struct Cached { Data data; std::list<const Block*>::iterator position; };
    std::unordered_map<const Block*,Cached> cache;
    std::unordered_map<const Block*,std::shared_future<Data>> pending;
    size_t used = 0;

    Data Get(const Archive& archive, const Block& b, std::ifstream& in)
    {
        std::unique_lock lock(mutex);
        if (auto hit = cache.find(&b); hit != cache.end())
        {
            recent.splice(recent.begin(),recent,hit->second.position);
            return hit->second.data;
        }
        if (auto it = pending.find(&b); it != pending.end())
        {
            auto future = it->second;
            lock.unlock();
            return future.get();
        }
        std::promise<Data> promise;
        pending.emplace(&b,promise.get_future().share());
        lock.unlock();
        Data data;
        try
        {
            if (!in.is_open()) in.open(archive.path, std::ios::binary);
            data = Decode(in,b);
        }
        catch (...) {}
        promise.set_value(data);
        lock.lock();
        pending.erase(&b);
        if (data)
        {
            recent.push_front(&b);
            cache.emplace(&b,Cached{data,recent.begin()});
            used += b.raw;
            while (used > (32u<<20))
            {
                used -= recent.back()->raw;
                cache.erase(recent.back());
                recent.pop_back();
            }
        }
        return data;
    }

    bool Read(const File& file, Bytes& out)
    {
        if (!file.archive) return false;
        const auto& archive = *file.archive;
        out.resize(static_cast<size_t>(file.size));
        if (out.empty()) return true;
        const auto first = file.start/archive.chunk;
        const auto last = (file.start+file.size-1)/archive.chunk;
        const auto result = jobs.ParallelFor(static_cast<size_t>(last-first+1), [&](size_t begin, size_t end) {
            std::ifstream in;
            for (size_t i = begin; i < end; ++i)
            {
                const auto block = first+i;
                const auto base = block*archive.chunk;
                const auto data = Get(archive,archive.blocks[block],in);
                if (!data) return jobs::TaskResult::Fail("invalid PAK block");
                const auto start = std::max(base,file.start);
                const auto limit = std::min(base+data->size(),file.start+file.size);
                std::memcpy(out.data()+(start-file.start),data->data()+(start-base),limit-start);
            }
            return jobs::TaskResult::Ok();
        },1);
        if (result.Failed())
        {
            Debug::LogError("KROM PAK: damaged or missing block for '%s' in %s",
                            file.name.c_str(),PathToUtf8(archive.path).c_str());
            out.clear();
            return false;
        }
        return true;
    }
};

std::shared_mutex mountLock;
std::unique_ptr<Mount> mounted;

std::optional<std::string> Relative(const fs::path& path)
{
    if (!mounted || path.empty()) return {};
    std::error_code ec;
    const auto full = fs::absolute(path,ec).lexically_normal();
    if (ec) return {};
    const std::string key = Key(PathToGenericUtf8(full));
    const std::string root = Key(PathToGenericUtf8(mounted->root));
    if (key == root) return "";
    if (!key.starts_with(root+"/")) return {};
    auto rel = key.substr(root.size()+1);
    if (!rel.empty() && rel.back() == '/') rel.pop_back();
    return rel;
}
} // namespace

bool MountAssetPackages(const fs::path& root, const std::vector<std::string>& names)
{
    std::unique_ptr<Mount> next;
    if (!names.empty())
    {
        next = std::make_unique<Mount>();
        next->root = fs::absolute(root).lexically_normal();
        next->files.emplace("",File{});
        for (const auto& name : names)
        {
            if (name.size()!=68 || !name.ends_with(".pak") ||
                name.find_first_not_of("0123456789abcdef") != 64 || !next->Add(next->root/PathFromUtf8(name)))
            {
                Debug::LogError("KROM PAK: missing or invalid package/index '%s'",name.c_str());
                return false;
            }
        }
        next->jobs.Initialize(2u);
    }
    std::unique_lock lock(mountLock);
    mounted.swap(next);
    return true;
}

bool IsPackedPath(const fs::path& path)
{
    std::shared_lock lock(mountLock);
    return Relative(path).has_value();
}

std::optional<bool> ReadPacked(const fs::path& path, Bytes& out)
{
    std::shared_lock lock(mountLock);
    auto key = Relative(path);
    if (!key) return {};
    const auto it = mounted->files.find(*key);
    return it != mounted->files.end() && mounted->Read(it->second,out);
}

std::optional<FileStats> PackedStats(const fs::path& path)
{
    std::shared_lock lock(mountLock);
    auto key = Relative(path);
    if (!key) return {};
    const auto it = mounted->files.find(*key);
    if (it == mounted->files.end()) return FileStats{};
    return FileStats{it->second.size,1u,true,!it->second.archive};
}

bool ListPacked(const fs::path& path, const char* filter, std::vector<std::string>& out, bool recursive)
{
    std::shared_lock lock(mountLock);
    auto key = Relative(path);
    if (!key) return false;
    const auto prefix = key->empty() ? "" : *key+"/";
    for (const auto& [name,file] : mounted->files)
    {
        if (!file.archive || !name.starts_with(prefix) ||
            (!recursive && name.find('/',prefix.size()) != name.npos)) continue;
        auto full = PathToUtf8(mounted->root/PathFromUtf8(file.name));
        if (!filter || full.find(filter) != full.npos) out.push_back(std::move(full));
    }
    return true;
}
#else
bool MountAssetPackages(const fs::path&, const std::vector<std::string>& names) { return names.empty(); }
bool IsPackedPath(const fs::path&) { return false; }
std::optional<bool> ReadPacked(const fs::path&, std::vector<uint8_t>&) { return {}; }
std::optional<FileStats> PackedStats(const fs::path&) { return {}; }
bool ListPacked(const fs::path&, const char*, std::vector<std::string>&, bool) { return false; }
#endif
} // namespace engine::platform
