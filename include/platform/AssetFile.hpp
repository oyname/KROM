#pragma once
#include "platform/IFilesystem.hpp"
#include <filesystem>
#include <fstream>
#include <sstream>
#include <optional>

namespace engine::platform {

// One active project, as in Krom::SetAssetRoot. Empty package list restores loose I/O.
// Replacement waits for readers. Invalid archives leave the previous mount intact.
bool MountAssetPackages(const std::filesystem::path& root, const std::vector<std::string>& names);
bool IsPackedPath(const std::filesystem::path& path);
std::optional<bool> ReadPacked(const std::filesystem::path& path, std::vector<uint8_t>& out);
std::optional<FileStats> PackedStats(const std::filesystem::path& path);
bool ListPacked(const std::filesystem::path& directory, const char* filter,
                std::vector<std::string>& out, bool recursive = false);

class AssetInput final : public std::istream
{
public:
    explicit AssetInput(const std::filesystem::path& path, std::ios::openmode mode = std::ios::in);
private:
    std::filebuf m_disk;
    std::stringbuf m_memory;
};

bool AssetExists(const std::filesystem::path& path);
bool IsAssetFile(const std::filesystem::path& path, std::error_code& ec);
std::uintmax_t AssetSize(const std::filesystem::path& path, std::error_code& ec);
std::filesystem::file_time_type AssetTime(const std::filesystem::path& path, std::error_code& ec);

} // namespace engine::platform
