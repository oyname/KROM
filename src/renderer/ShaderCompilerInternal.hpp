#pragma once
#include "renderer/ShaderCompiler.hpp"
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

// Forward declaration of the namespace-safe API resolver defined in
// ShaderCompiler.cpp (outer engine::renderer namespace).
// Visible to internal:: sub-namespace via enclosing namespace lookup.
namespace engine::renderer {
    ShaderTargetApi ResolveTargetApiNameSpaceSafe(assets::ShaderTargetProfile profile) noexcept;
}

namespace engine::renderer::internal {

struct SourceBundle
{
    std::filesystem::path canonicalSourcePath;
    std::string preprocessedSource;
    std::vector<assets::ShaderDependencyRecord> dependencies;
};

struct GlslSourceSections
{
    std::string preVersionTrivia;
    std::string versionLine;
    std::string body;
};

void SetError(std::string* outError, const std::string& msg);
uint64_t HashBytes(const void* data, size_t size) noexcept;
uint64_t HashString(std::string_view value) noexcept;
uint64_t HashCombine(uint64_t seed, uint64_t value) noexcept;
std::string Hex64(uint64_t value);
// Eindeutiger Dateiname-Stamm fuer temporaere Compiler-Dateien: contentKey + Prozess + Zaehler.
// Parallele Kompilierungen (auch identischer Shader) duerfen sich nie eine Datei teilen.
std::string MakeUniqueTempStem(const std::string& contentKey);
// Writes a file through a handle that child processes do not inherit. A process started
// by another thread would otherwise keep the temporary file open ("used by another process").
bool WriteFileNoInherit(const std::filesystem::path& path, const std::string& content);
#ifdef _WIN32
// Runs a shader tool without opening a console window and waits for it.
// arguments[0] is the path of the executable; the arguments are quoted here.
// Returns the exit code, -1 if the process could not be started.
int RunShaderToolProcess(const std::vector<const wchar_t*>& arguments);
#endif
std::string ToLower(std::string s);
std::string StageToGlslangSuffix(assets::ShaderStage stage);
std::string StageToToolExtension(assets::ShaderStage stage, assets::ShaderSourceLanguage language);
bool ReadBinaryFile(const std::filesystem::path& path, std::vector<uint8_t>& outBytes);
GlslSourceSections SplitGlslSourceSections(std::string_view source);
std::string BuildShaderSource(const SourceBundle& bundle, const std::vector<std::string>& defines);
std::string GetHlslTargetProfile(assets::ShaderStage stage, assets::ShaderTargetProfile target);
#ifdef _WIN32
// D3DReflect aus der geladenen d3dcompiler-DLL, nullptr wenn nicht verfuegbar.
void* ResolveD3DReflectProc(std::string* outError);
#endif
bool CompileToDxilWithTool(const assets::ShaderAsset& asset,
                           const SourceBundle& bundle,
                           const std::vector<std::string>& defines,
                           assets::CompiledShaderArtifact& outCompiled,
                           std::string* outError);
bool CompileToSpirvWithTool(const assets::ShaderAsset& asset,
                            const SourceBundle& bundle,
                            const std::vector<std::string>& defines,
                            assets::CompiledShaderArtifact& outCompiled,
                            std::string* outError);
bool CompileToSpirv(const assets::ShaderAsset& asset,
                    const SourceBundle& bundle,
                    const std::vector<std::string>& defines,
                    assets::CompiledShaderArtifact& outCompiled,
                    std::string* outError);
bool CompileHlslToSpirvWithDxc(const assets::ShaderAsset& asset,
                                const SourceBundle& bundle,
                                const std::vector<std::string>& defines,
                                assets::CompiledShaderArtifact& outCompiled,
                                std::string* outError);
bool CompileToD3DBytecode(const assets::ShaderAsset& asset,
                          assets::ShaderTargetProfile target,
                          const SourceBundle& bundle,
                          const std::vector<std::string>& defines,
                          assets::CompiledShaderArtifact& outCompiled,
                          std::string* outError);
// cacheOnly: return the on-disk artifact if there is one, never compile.
// A cache miss then returns false without an error.
bool CacheFirstCompile(const assets::ShaderAsset& asset,
                       assets::ShaderTargetProfile target,
                       const std::vector<std::string>& defines,
                       assets::CompiledShaderArtifact& outCompiled,
                       std::string* outError,
                       bool cacheOnly = false);

} // namespace engine::renderer::internal
