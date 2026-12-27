#include "platform/AssetFile.hpp"
#include "addons/ui/UiImageLibrary.hpp"

#include "assets/ImageDecoder.hpp"
#include "core/Debug.hpp"
#include "core/PathUtf8.hpp"

#include <algorithm>
#include <fstream>
#include <iterator>

namespace engine::addons::ui {
namespace {

// Never repeated, also not by another library: renderers compare it.
uint64_t NextVersion()
{
    static uint64_t version = 0u;
    return ++version;
}

std::filesystem::file_time_type WrittenAt(const std::filesystem::path& path)
{
    std::error_code ec;
    const auto written = engine::platform::AssetTime(path, ec);
    return ec ? std::filesystem::file_time_type{} : written;
}

std::vector<uint8_t> HalfSize(const std::vector<uint8_t>& source, uint32_t width, uint32_t height)
{
    const uint32_t outWidth = std::max(width / 2u, 1u), outHeight = std::max(height / 2u, 1u);
    std::vector<uint8_t> out(size_t(outWidth) * outHeight * 4u);
    for (uint32_t y = 0u; y < outHeight; ++y)
        for (uint32_t x = 0u; x < outWidth; ++x)
        {
            const uint32_t x0 = std::min(x * 2u, width - 1u), x1 = std::min(x * 2u + 1u, width - 1u);
            const uint32_t y0 = std::min(y * 2u, height - 1u), y1 = std::min(y * 2u + 1u, height - 1u);
            for (uint32_t c = 0u; c < 4u; ++c)
            {
                const auto at = [&](uint32_t px, uint32_t py) { return uint32_t(source[(size_t(py) * width + px) * 4u + c]); };
                out[(size_t(y) * outWidth + x) * 4u + c] =
                    static_cast<uint8_t>((at(x0, y0) + at(x1, y0) + at(x0, y1) + at(x1, y1) + 2u) / 4u);
            }
        }
    return out;
}

} // namespace

void UiImageLibrary::SetAssetRoot(const std::filesystem::path& root)
{
    if (root == m_root)
        return;
    m_root = root;
    m_entries.clear();
    ++m_generation;
}

std::filesystem::path UiImageLibrary::PathOf(const std::string& assetPath) const
{
    const std::filesystem::path path = PathFromUtf8(assetPath);
    return path.is_relative() ? m_root / path : path;
}

void UiImageLibrary::Read(const std::string& assetPath, Entry& entry)
{
    const std::filesystem::path path = PathOf(assetPath);
    entry.written = WrittenAt(path);
    engine::platform::AssetInput stream(path, std::ios::binary);
    const std::vector<uint8_t> bytes{std::istreambuf_iterator<char>(stream), std::istreambuf_iterator<char>()};
    assets::DecodedImage decoded;
    if (!assets::ImageDecoder::DecodeFromMemory(bytes.data(), bytes.size(), decoded) ||
        decoded.format != assets::DecodedImageFormat::RGBA8)
    {
        // A picture that worked before stays on screen (the file may be half written).
        Debug::LogWarning("UI: picture '%s' is missing or not usable", assetPath.c_str());
        return;
    }
    auto image = std::make_unique<UiImage>();
    image->width = decoded.width;
    image->height = decoded.height;
    image->version = NextVersion();
    for (size_t i = 0; i + 3u < decoded.bytes.size(); i += 4u)
        for (size_t c = 0; c < 3u; ++c)
            decoded.bytes[i + c] = static_cast<uint8_t>((decoded.bytes[i + c] * decoded.bytes[i + 3u] + 127) / 255);
    image->mips.push_back(std::move(decoded.bytes));
    for (uint32_t width = image->width, height = image->height; width > 1u || height > 1u;
         width = std::max(width / 2u, 1u), height = std::max(height / 2u, 1u))
        image->mips.push_back(HalfSize(image->mips.back(), width, height));
    entry.image = std::move(image);
}

const UiImage* UiImageLibrary::Get(const std::string& assetPath)
{
    if (assetPath.empty())
        return nullptr;
    const auto [it, isNew] = m_entries.try_emplace(assetPath);
    if (isNew)
        Read(assetPath, it->second);
    return it->second.image.get();
}

void UiImageLibrary::Refresh()
{
    for (auto& [path, entry] : m_entries)
        if (WrittenAt(PathOf(path)) != entry.written)
        {
            Read(path, entry);
            ++m_generation;
        }
}

} // namespace engine::addons::ui
