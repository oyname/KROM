// Host-only Node/Emscripten utility. It runs the engine's CPU baker once per
// source and settings combination. No environment convolution in the browser.
#include "assets/TextureImporter.hpp"
#include "renderer/IBLBaker.hpp"
#include "renderer/IBLCacheSerializer.hpp"
#include <fstream>
#include <cstdlib>

int main(int argc, char **argv)
{
    if (argc != 6) return 2;
    using namespace engine;
    std::ifstream input(argv[1],std::ios::binary|std::ios::ate);
    if (!input || input.tellg()<=0 || input.tellg()>256*1024*1024) return 3;
    assets::TextureImportRequest request;
    request.sourcePath = argv[1];
    request.fileBytes.resize(size_t(input.tellg()));
    input.seekg(0);
    if (!input.read(reinterpret_cast<char *>(request.fileBytes.data()),request.fileBytes.size())) return 4;
    assets::TextureAsset asset;
    if (!assets::TextureImporter::Import(request,asset)) return 5;
    renderer::IBLBakeParams params;
    float intensity = std::strtof(argv[3],nullptr);
    params.removeSunFromLighting = std::atoi(argv[4])!=0;
    params.rotationDeg = std::strtof(argv[5],nullptr);
    if (!std::isfinite(intensity) || !std::isfinite(params.rotationDeg) || intensity<0) return 6;
    auto hash = renderer::IBLBaker::HashTextureSource(asset,intensity,params.removeSunFromLighting,params.rotationDeg);
    renderer::IBLCacheKey key{hash,params.environmentSize,params.irradianceSize,
                              params.prefilterBaseSize,params.prefilterMipCount};
    if (renderer::IBLCacheSerializer::IsValid(argv[2],key)) return 0;
    auto data = renderer::IBLBaker::BakeFromTexture(asset,intensity,params);
    return data.IsValid() && renderer::IBLCacheSerializer::Write(argv[2],data,key) ? 0 : 7;
}
