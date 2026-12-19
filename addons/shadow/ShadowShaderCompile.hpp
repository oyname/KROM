#pragma once
// =============================================================================
// KROM Engine - addons/shadow/ShadowShaderCompile.hpp
// Compiles one shader of the shadow mask passes in the background. The job owns
// everything the worker touches; the device object is made on the render thread.
// =============================================================================
#include "jobs/JobSystem.hpp"
#include "renderer/IDevice.hpp"
#include "renderer/ShaderCompiler.hpp"
#include <atomic>
#include <exception>
#include <memory>
#include <string>

namespace engine::addons::shadow {

struct ShaderCompileJob
{
    assets::ShaderAsset asset;
    assets::ShaderTargetProfile target = assets::ShaderTargetProfile::Generic;
    assets::CompiledShaderArtifact artifact;
    std::string error;
    bool ok = false;   // valid once done
    std::atomic<bool> done{ false };

    [[nodiscard]] bool Done() const noexcept { return done.load(std::memory_order_acquire); }
};

[[nodiscard]] inline assets::ShaderAsset MakeShadowMaskAsset(assets::ShaderStage stage, const char* source,
                                                             const char* debugName)
{
    assets::ShaderAsset asset{};
    asset.debugName      = debugName;
    asset.stage          = stage;
    asset.sourceLanguage = assets::ShaderSourceLanguage::HLSL;
    asset.entryPoint     = "main";
    asset.sourceCode     = source;
    return asset;
}

// Done at once if the shader cache has it, or without a pool.
[[nodiscard]] inline std::shared_ptr<ShaderCompileJob> StartFragmentCompile(renderer::IDevice& device, const char* source,
                                                                            const char* debugName, jobs::JobSystem* pool)
{
    auto compile = std::make_shared<ShaderCompileJob>();
    compile->asset = MakeShadowMaskAsset(assets::ShaderStage::Fragment, source, debugName);
    compile->target = renderer::ShaderCompiler::ResolveTargetProfile(device);
    const auto run = [job = compile]
    {
        // CPU work only: no device access here.
        try
        {
            job->ok = renderer::ShaderCompiler::CompileForTarget(job->asset, job->target, job->artifact, &job->error);
        }
        catch (const std::exception& e)
        {
            job->ok = false;
            job->error = e.what();
        }
        job->done.store(true, std::memory_order_release);
    };
    if (renderer::ShaderCompiler::LoadCachedVariant(compile->asset, compile->target, renderer::ShaderVariantFlag::None,
                                                    compile->artifact))
    {
        compile->ok = true;
        compile->done.store(true, std::memory_order_release);
    }
    else if (!pool || !pool->Dispatch(run, jobs::JobPriority::Background))
        run();
    return compile;
}

[[nodiscard]] inline ShaderHandle CreateShadowMaskShader(renderer::IDevice& device, const assets::ShaderAsset& asset,
                                                         const assets::CompiledShaderArtifact& compiled)
{
    const renderer::ShaderStageMask mask = asset.stage == assets::ShaderStage::Vertex
        ? renderer::ShaderStageMask::Vertex : renderer::ShaderStageMask::Fragment;
    if (!compiled.bytecode.empty())
        return device.CreateShaderFromBytecode(compiled.bytecode.data(), compiled.bytecode.size(), mask, asset.debugName);
    return device.CreateShaderFromSource(compiled.sourceText.empty() ? asset.sourceCode : compiled.sourceText, mask,
                                         compiled.entryPoint.empty() ? "main" : compiled.entryPoint.c_str(), asset.debugName);
}

} // namespace engine::addons::shadow
