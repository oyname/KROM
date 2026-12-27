// =============================================================================
// KROM Engine - src/platform/StdFilesystem.cpp
// Implementierung von StdFilesystem - fstream + std::filesystem.
// Einzige Translation Unit die std::filesystem includiert (by design).
// =============================================================================
#include "platform/StdFilesystem.hpp"
#include "platform/AssetMetrics.hpp"
#include "platform/AssetFile.hpp"
#include "core/PathUtf8.hpp"
#include <fstream>
#include <filesystem>

namespace engine::platform {

bool StdFilesystem::ReadFile(const char* path, std::vector<uint8_t>& out)
{
#ifdef _WIN32
    metrics::ReadSample sample;
#endif
    if (auto result = ReadPacked(PathFromUtf8(path),out)) return *result;
    std::ifstream f(PathFromUtf8(path), std::ios::binary | std::ios::ate);
    if (!f) return false;
    const auto size = f.tellg();
    if (size < 0) return false;
    f.seekg(0);
    out.resize(static_cast<size_t>(size));
    f.read(reinterpret_cast<char*>(out.data()), size);
    return static_cast<bool>(f);
}

bool StdFilesystem::ReadText(const char* path, std::string& out)
{
    AssetInput f(PathFromUtf8(path));
    if (!f) return false;
    out.assign(std::istreambuf_iterator<char>(f), {});
    return static_cast<bool>(f);
}

bool StdFilesystem::WriteFile(const char* path, const void* data, size_t size)
{
    if (IsPackedPath(PathFromUtf8(path))) return false;
    std::ofstream f(PathFromUtf8(path), std::ios::binary);
    if (!f) return false;
    f.write(static_cast<const char*>(data), static_cast<std::streamsize>(size));
    return static_cast<bool>(f);
}

bool StdFilesystem::WriteText(const char* path, const std::string& text)
{
    return WriteFile(path, text.data(), text.size());
}

bool StdFilesystem::FileExists(const char* path) const
{
    return AssetExists(PathFromUtf8(path));
}

FileStats StdFilesystem::GetFileStats(const char* path) const
{
    std::error_code ec;
    const std::filesystem::path p = PathFromUtf8(path);
    if (auto stats = PackedStats(p)) return *stats;
    const auto s = std::filesystem::status(p, ec);
    if (ec || !std::filesystem::exists(s)) return {};

    FileStats fs;
    fs.exists      = true;
    fs.isDirectory = std::filesystem::is_directory(s);

    if (!fs.isDirectory)
        fs.sizeBytes = std::filesystem::file_size(p, ec);

    const auto wt = std::filesystem::last_write_time(p, ec);
    if (!ec)
        fs.lastModifiedTimestamp = static_cast<uint64_t>(wt.time_since_epoch().count());

    return fs;
}

std::string StdFilesystem::ResolveAssetPath(const char* relativePath) const
{
    return PathToUtf8(PathFromUtf8(m_root) / PathFromUtf8(relativePath));
}

void StdFilesystem::SetAssetRoot(const char* rootPath)
{
    m_root = rootPath ? rootPath : "";
}

bool StdFilesystem::CreateDirectories(const char* path)
{
    std::error_code ec;
    if (IsPackedPath(PathFromUtf8(path))) return false;
    return std::filesystem::create_directories(PathFromUtf8(path), ec);
}

void StdFilesystem::ListFiles(const char* directory, const char* filter,
                               std::vector<std::string>& outPaths)
{
    std::error_code ec;
    if (ListPacked(PathFromUtf8(directory),filter,outPaths)) return;
    for (const auto& entry : std::filesystem::directory_iterator(PathFromUtf8(directory), ec))
    {
        if (!entry.is_regular_file()) continue;
        const auto p = PathToUtf8(entry.path());
        if (!filter || p.find(filter) != std::string::npos)
            outPaths.push_back(p);
    }
}

AssetInput::AssetInput(const std::filesystem::path& path, std::ios::openmode mode)
    : std::istream(nullptr)
{
    std::vector<uint8_t> bytes;
    if (auto result = ReadPacked(path,bytes))
    {
        if (!*result) return;
        if (!bytes.empty()) m_memory.str(std::string(reinterpret_cast<const char*>(bytes.data()),bytes.size()));
        rdbuf(&m_memory);
        if ((mode & std::ios::ate) != 0) seekg(0, std::ios::end);
    }
    else if (m_disk.open(path,mode | std::ios::in))
        rdbuf(&m_disk);
}

bool AssetExists(const std::filesystem::path& path)
{
    if (auto stats = PackedStats(path)) return stats->exists;
    return std::filesystem::exists(path);
}

bool IsAssetFile(const std::filesystem::path& path, std::error_code& ec)
{
    if (auto stats = PackedStats(path))
    {
        ec.clear();
        return stats->exists && !stats->isDirectory;
    }
    return std::filesystem::is_regular_file(path,ec);
}

std::uintmax_t AssetSize(const std::filesystem::path& path, std::error_code& ec)
{
    if (auto stats = PackedStats(path))
    {
        ec.clear();
        if (!stats->exists || stats->isDirectory) ec = std::make_error_code(std::errc::no_such_file_or_directory);
        return stats->sizeBytes;
    }
    return std::filesystem::file_size(path,ec);
}

std::filesystem::file_time_type AssetTime(const std::filesystem::path& path, std::error_code& ec)
{
    if (auto stats = PackedStats(path))
    {
        ec.clear();
        if (!stats->exists) ec = std::make_error_code(std::errc::no_such_file_or_directory);
        return std::filesystem::file_time_type{std::filesystem::file_time_type::duration{1}};
    }
    return std::filesystem::last_write_time(path,ec);
}

} // namespace engine::platform
