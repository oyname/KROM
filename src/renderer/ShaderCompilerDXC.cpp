#include "ShaderCompilerInternal.hpp"
#include "core/PathUtf8.hpp"
#include "renderer/ShaderBindingModel.hpp"
#include "renderer/ShaderToolPaths.hpp"
#include <cerrno>
#include <cstdlib>
#include <string>
#include <string_view>
#include <filesystem>
#include <fstream>
#include <vector>
#ifdef _WIN32
#   include <windows.h>
#   include <fileapi.h>
#else
#   include <spawn.h>
#   include <sys/wait.h>
extern char** environ;
#endif

namespace engine::renderer::internal {

// -----------------------------------------------------------------------------
// Tool resolution — shared between DXIL and SPIR-V paths
// -----------------------------------------------------------------------------
static bool ForceExpensiveVulkanDebugCompile() noexcept
{
    if (const char* value = std::getenv("KROM_VULKAN_FORCE_O3"))
        return value[0] != '\0' && value[0] != '0';
    return false;
}

#ifdef _WIN32
static std::wstring ToShortPath(const std::filesystem::path& path)
{
    const std::wstring wide = path.wstring();
    wchar_t shortBuf[MAX_PATH];
    const DWORD len = ::GetShortPathNameW(wide.c_str(), shortBuf, MAX_PATH);
    return (len > 0u && len < MAX_PATH) ? std::wstring(shortBuf, len) : wide;
}

#endif

static std::filesystem::path FindDxcExe()
{
    return FindShaderTool(ShaderTool::Dxc).path;
}

#ifndef _WIN32
// Starts the tool with the given arguments (without argv[0]) and waits for it.
// Returns the exit code, -1 if the process could not be started or was killed.
static int RunTool(const std::filesystem::path& tool, const std::vector<std::string>& arguments)
{
    const std::string toolUtf8 = PathToUtf8(tool);
    std::vector<char*> argv;
    argv.reserve(arguments.size() + 2u);
    argv.push_back(const_cast<char*>(toolUtf8.c_str()));
    for (const auto& argument : arguments)
        argv.push_back(const_cast<char*>(argument.c_str()));
    argv.push_back(nullptr);

    // An exported game ships dxc with libdxcompiler.so in tools/; dxc's own RPATH
    // ($ORIGIN/../lib) does not reach it there.
    std::vector<std::string> environment;
    std::vector<char*> envp;
    std::error_code ec;
    if (std::filesystem::is_regular_file(tool.parent_path() / "libdxcompiler.so", ec))
    {
        const std::string prefix = "LD_LIBRARY_PATH=";
        std::string libraryPath = prefix + PathToUtf8(tool.parent_path());
        for (char** entry = environ; *entry; ++entry)
        {
            if (std::string_view(*entry).rfind(prefix, 0) == 0)
            {
                if ((*entry)[prefix.size()] != '\0') libraryPath += ":" + std::string(*entry + prefix.size());
                continue;
            }
            environment.emplace_back(*entry);
        }
        environment.push_back(std::move(libraryPath));
        for (auto& entry : environment) envp.push_back(entry.data());
        envp.push_back(nullptr);
    }

    pid_t pid = 0;
    if (::posix_spawn(&pid, toolUtf8.c_str(), nullptr, nullptr, argv.data(),
                      envp.empty() ? environ : envp.data()) != 0)
        return -1;
    int status = 0;
    while (::waitpid(pid, &status, 0) < 0)
        if (errno != EINTR)
            return -1;
    return WIFEXITED(status) ? WEXITSTATUS(status) : -1;
}
#endif

// -----------------------------------------------------------------------------
// HLSL → DXIL (DirectX 12 SM6)
// -----------------------------------------------------------------------------
bool CompileToDxilWithTool(const assets::ShaderAsset& asset,
                           const SourceBundle& bundle,
                           const std::vector<std::string>& defines,
                           assets::CompiledShaderArtifact& outCompiled,
                           std::string* outError)
{
#ifdef _WIN32
    if (asset.sourceLanguage != assets::ShaderSourceLanguage::HLSL)
    {
        SetError(outError, "DirectX12 SM6/DXIL compilation requires HLSL shader sources");
        return false;
    }

    namespace fs = std::filesystem;

    const fs::path toolPath = FindDxcExe();
    if (toolPath.empty())
    {
        SetError(outError, "DirectX12 SM6/DXIL compilation requires dxc.exe "
                           "(set it in Editor Settings > External Tools, DXC_PATH, PATH or VULKAN_SDK/Bin)");
        return false;
    }

    const fs::path tempDir = fs::temp_directory_path() / "krom_dxc_dxil";
    std::error_code ec;
    fs::create_directories(tempDir, ec);

    const auto unique = MakeUniqueTempStem(Hex64(HashBytes(bundle.preprocessedSource.data(),
                                                           bundle.preprocessedSource.size()))
                                         + "_" + Hex64(HashString(asset.entryPoint)));
    const fs::path srcPath  = tempDir / PathFromUtf8(unique + StageToToolExtension(asset.stage,
                                                     assets::ShaderSourceLanguage::HLSL));
    const fs::path dxilPath = tempDir / PathFromUtf8(unique + ".dxil");

    {
        if (!WriteFileNoInherit(srcPath, BuildShaderSource(bundle, defines)))
        {
            SetError(outError, "failed to create temporary HLSL source file");
            return false;
        }
    }

    const std::string entryPoint    = asset.entryPoint.empty() ? "main" : asset.entryPoint;
    const std::string targetProfile = GetHlslTargetProfile(asset.stage,
                                                           assets::ShaderTargetProfile::DirectX12_SM6);
    const std::wstring toolW   = ToShortPath(toolPath);
    const std::wstring srcW    = ToShortPath(srcPath);
    const std::wstring dxilW   = ToShortPath(dxilPath);
    const std::wstring entryW(entryPoint.begin(), entryPoint.end());
    const std::wstring targetW(targetProfile.begin(), targetProfile.end());

    std::vector<std::wstring> defineStorage;
    defineStorage.reserve(defines.size());
    for (const auto& d : defines)
    {
        std::wstring wide(d.begin(), d.end());
        wide += L"=1";
        defineStorage.push_back(std::move(wide));
    }

    std::vector<const wchar_t*> args;
    args.reserve(16u + defineStorage.size() * 2u);
    args.push_back(toolW.c_str());
    args.push_back(L"-T");  args.push_back(targetW.c_str());
    args.push_back(L"-E");  args.push_back(entryW.c_str());
    args.push_back(L"-Fo"); args.push_back(dxilW.c_str());
    args.push_back(L"-HV"); args.push_back(L"2021");
    args.push_back(L"-Ges");
#ifndef NDEBUG
    args.push_back(L"-Zi");
    if (ForceExpensiveVulkanDebugCompile())
        args.push_back(L"-O3");
    else
        args.push_back(L"-Od");
#else
    args.push_back(L"-O3");
#endif
    for (const auto& d : defineStorage)
    {
        args.push_back(L"-D");
        args.push_back(d.c_str());
    }
    args.push_back(srcW.c_str());

    const int rc = RunShaderToolProcess(args);
    if (rc != 0 || !fs::exists(dxilPath))
    {
        SetError(outError, "dxc.exe failed to compile DirectX12 SM6/DXIL artifact");
        fs::remove(srcPath, ec);
        fs::remove(dxilPath, ec);
        return false;
    }

    if (!ReadBinaryFile(dxilPath, outCompiled.bytecode))
    {
        SetError(outError, "failed to read compiled DXIL output");
        fs::remove(srcPath, ec);
        fs::remove(dxilPath, ec);
        return false;
    }

    outCompiled.sourceText.clear();
    fs::remove(srcPath, ec);
    fs::remove(dxilPath, ec);
    return true;
#else
    (void)asset; (void)bundle; (void)defines; (void)outCompiled;
    SetError(outError, "DirectX12 SM6/DXIL compilation is only available on Windows builds");
    return false;
#endif
}

// -----------------------------------------------------------------------------
// HLSL → SPIR-V (Vulkan via DXC -spirv)
//
// Register→binding mapping matches BindingRegisterRanges exactly:
//   CB  register(bN) → binding N+0   via -fvk-b-shift 0  0
//   SRV register(tN) → binding N+16  via -fvk-t-shift 16 0
//   SMP register(sN) → binding N+32  via -fvk-s-shift 32 0
//   UAV register(uN) → binding N+48  via -fvk-u-shift 48 0
// -----------------------------------------------------------------------------
bool CompileHlslToSpirvWithDxc(const assets::ShaderAsset& asset,
                                const SourceBundle& bundle,
                                const std::vector<std::string>& defines,
                                assets::CompiledShaderArtifact& outCompiled,
                                std::string* outError)
{
    if (asset.sourceLanguage != assets::ShaderSourceLanguage::HLSL)
    {
        SetError(outError, "Vulkan SPIR-V compilation via DXC requires HLSL shader sources");
        return false;
    }

    namespace fs = std::filesystem;

    const fs::path toolPath = FindDxcExe();
    if (toolPath.empty())
    {
        SetError(outError, "shader is not in the precompiled cache (shader-bin) and Vulkan SPIR-V "
                           "compilation requires dxc.exe (tools/ next to the game, DXC_PATH, "
                           "PATH or VULKAN_SDK/Bin) - re-export the game from the editor");
        return false;
    }

    const fs::path tempDir = fs::temp_directory_path() / "krom_dxc_spirv";
    std::error_code ec;
    fs::create_directories(tempDir, ec);

    const auto unique = MakeUniqueTempStem(Hex64(HashBytes(bundle.preprocessedSource.data(),
                                                           bundle.preprocessedSource.size()))
                                         + "_" + Hex64(HashString(asset.entryPoint)));
    const fs::path srcPath = tempDir / PathFromUtf8(unique + StageToToolExtension(asset.stage,
                                                    assets::ShaderSourceLanguage::HLSL));
    const fs::path spvPath = tempDir / PathFromUtf8(unique + ".spv");

    {
        if (!WriteFileNoInherit(srcPath, BuildShaderSource(bundle, defines)))
        {
            SetError(outError, "failed to create temporary HLSL source file");
            return false;
        }
    }

    // Wave operations require SPIR-V 1.3. Keep the existing environment
    // for shaders that do not explicitly opt into subgroup instructions.
    const bool waves = bundle.preprocessedSource.find("#define KROM_SPIRV_WAVES 1") != std::string::npos;
    const std::string entryPoint    = asset.entryPoint.empty() ? "main" : asset.entryPoint;
    const std::string targetProfile = GetHlslTargetProfile(asset.stage,
                                                           assets::ShaderTargetProfile::DirectX12_SM6);
#ifdef _WIN32
    const std::wstring toolW   = ToShortPath(toolPath);
    const std::wstring srcW    = ToShortPath(srcPath);
    const std::wstring spvW    = ToShortPath(spvPath);
    const std::wstring entryW(entryPoint.begin(), entryPoint.end());
    const std::wstring targetW(targetProfile.begin(), targetProfile.end());

    std::vector<std::wstring> defineStorage;
    defineStorage.reserve(defines.size());
    for (const auto& d : defines)
    {
        std::wstring wide(d.begin(), d.end());
        wide += L"=1";
        defineStorage.push_back(std::move(wide));
    }

    // Binding register shift values from BindingRegisterRanges
    const std::wstring spaceW   = std::to_wstring(BindingRegisterRanges::RegisterSpace);
    const std::wstring cbShiftW = std::to_wstring(BindingRegisterRanges::ConstantBufferBase);
    const std::wstring srvShiftW= std::to_wstring(BindingRegisterRanges::ShaderResourceBase);
    const std::wstring smpShiftW= std::to_wstring(BindingRegisterRanges::SamplerBase);
    const std::wstring uavShiftW= std::to_wstring(BindingRegisterRanges::UnorderedAccessBase);

    std::vector<const wchar_t*> args;
    args.reserve(32u + defineStorage.size() * 2u);
    args.push_back(toolW.c_str());
    args.push_back(L"-T");       args.push_back(targetW.c_str());
    args.push_back(L"-E");       args.push_back(entryW.c_str());
    args.push_back(L"-spirv");
    if (asset.stage == assets::ShaderStage::Task || asset.stage == assets::ShaderStage::Mesh)
    {
        args.push_back(L"-fspv-target-env=vulkan1.2");
        args.push_back(L"-fspv-extension=SPV_EXT_mesh_shader");
    }
    else if (waves)
        args.push_back(L"-fspv-target-env=vulkan1.1");
    args.push_back(L"-fvk-use-dx-layout");
args.push_back(L"-fvk-b-shift"); args.push_back(cbShiftW.c_str());  args.push_back(spaceW.c_str());
    args.push_back(L"-fvk-t-shift"); args.push_back(srvShiftW.c_str()); args.push_back(spaceW.c_str());
    args.push_back(L"-fvk-s-shift"); args.push_back(smpShiftW.c_str()); args.push_back(spaceW.c_str());
    args.push_back(L"-fvk-u-shift"); args.push_back(uavShiftW.c_str()); args.push_back(spaceW.c_str());
    args.push_back(L"-HV");     args.push_back(L"2021");
    args.push_back(L"-Ges");
    args.push_back(L"-Fo");     args.push_back(spvW.c_str());
#ifndef NDEBUG
    args.push_back(L"-Zi");
    args.push_back(L"-Od");
#else
    args.push_back(L"-O3");
#endif
    for (const auto& d : defineStorage)
    {
        args.push_back(L"-D");
        args.push_back(d.c_str());
    }
    args.push_back(srcW.c_str());

    const int rc = RunShaderToolProcess(args);
#else
    std::vector<std::string> arguments = {
        "-T", targetProfile,
        "-E", entryPoint,
        "-spirv",
        "-fvk-use-dx-layout",
        "-fvk-b-shift", std::to_string(BindingRegisterRanges::ConstantBufferBase),  std::to_string(BindingRegisterRanges::RegisterSpace),
        "-fvk-t-shift", std::to_string(BindingRegisterRanges::ShaderResourceBase),  std::to_string(BindingRegisterRanges::RegisterSpace),
        "-fvk-s-shift", std::to_string(BindingRegisterRanges::SamplerBase),         std::to_string(BindingRegisterRanges::RegisterSpace),
        "-fvk-u-shift", std::to_string(BindingRegisterRanges::UnorderedAccessBase), std::to_string(BindingRegisterRanges::RegisterSpace),
        "-HV", "2021",
        "-Ges",
        "-Fo", PathToUtf8(spvPath),
#ifndef NDEBUG
        "-Zi", "-Od",
#else
        "-O3",
#endif
    };
    for (const auto& d : defines)
    {
        arguments.push_back("-D");
        arguments.push_back(d + "=1");
    }
    if (asset.stage == assets::ShaderStage::Task || asset.stage == assets::ShaderStage::Mesh)
        arguments.insert(arguments.end(), { "-fspv-target-env=vulkan1.2", "-fspv-extension=SPV_EXT_mesh_shader" });
    else if (waves)
        arguments.push_back("-fspv-target-env=vulkan1.1");
    arguments.push_back(PathToUtf8(srcPath));

    const intptr_t rc = RunTool(toolPath, arguments);
#endif
    if (rc != 0 || !fs::exists(spvPath))
    {
        std::string message = "dxc.exe failed to compile Vulkan SPIR-V artifact from HLSL";
#ifdef _WIN32
        // Once more with the messages in a file, so that the caller can show the reason.
        const fs::path logPath = tempDir / PathFromUtf8(unique + ".log");
        const std::wstring logW = ToShortPath(tempDir) + L"\\" + logPath.filename().wstring();
        args.push_back(L"-Fe");
        args.push_back(logW.c_str());
        std::vector<uint8_t> log;
        if (RunShaderToolProcess(args) != 0 && ReadBinaryFile(logPath, log) && !log.empty())
            message += ":\n" + std::string(log.begin(), log.end());
        fs::remove(logPath, ec);
#endif
        SetError(outError, message);
        fs::remove(srcPath, ec);
        fs::remove(spvPath, ec);
        return false;
    }

    if (!ReadBinaryFile(spvPath, outCompiled.bytecode))
    {
        SetError(outError, "failed to read compiled SPIR-V output");
        fs::remove(srcPath, ec);
        fs::remove(spvPath, ec);
        return false;
    }

    outCompiled.sourceText.clear();
    fs::remove(srcPath, ec);
    fs::remove(spvPath, ec);
    return true;
}

} // namespace engine::renderer::internal
