#pragma once
// =============================================================================
// KROM Engine - addons/mcp/McpImage.hpp
// PNG encoding (zlib stored blocks, no compression library) and base64 for
// screenshots handed to MCP clients.
// =============================================================================
#include <cstdint>
#include <string>
#include <vector>

namespace engine::mcp {

// Box-filters an RGBA8 image so its width is at most maxWidth (aspect kept).
// Returns the input unchanged when it is already small enough.
void DownscaleRgba(const std::vector<uint8_t>& rgba, uint32_t width, uint32_t height, uint32_t maxWidth,
                   std::vector<uint8_t>& outRgba, uint32_t& outWidth, uint32_t& outHeight);

// Encodes RGBA8 (rows top to bottom) as an RGB PNG; alpha is dropped.
[[nodiscard]] std::vector<uint8_t> EncodePngRgb(const std::vector<uint8_t>& rgba, uint32_t width, uint32_t height);

[[nodiscard]] std::string Base64Encode(const std::vector<uint8_t>& data);

} // namespace engine::mcp
