#pragma once
// =============================================================================
// KROM Engine - addons/ui/UiRenderer.hpp
// Draws UI layouts with one draw call into the finished picture of a view, after
// tonemapping: exposure, bloom and anti-aliasing do not change the colors.
// One instance per target; a picture that did not change is not built again.
// =============================================================================
#include "addons/text/FontLibrary.hpp"
#include "addons/ui/UiDrawList.hpp"
#include "addons/ui/UiSystem.hpp"
#include "renderer/FrameRingBuffer.hpp"
#include "renderer/IDevice.hpp"
#include "renderer/RenderPipelineTypes.hpp"

namespace engine::addons::ui {

class UiRenderer
{
public:
    UiRenderer() = default;
    ~UiRenderer() { OnDeviceShutdown(); }
    UiRenderer(const UiRenderer&) = delete;
    UiRenderer& operator=(const UiRenderer&) = delete;

    // Outside of a render pass, once per frame. False if there is nothing to draw.
    bool Prepare(renderer::IDevice& device, const UiFrame& frame, text::FontLibrary& fonts, renderer::Format targetFormat);
    // Inside a render pass whose viewport covers the whole target.
    void Draw(const renderer::RGExecContext& execCtx);
    void OnDeviceShutdown() noexcept;

private:
    bool EnsurePipeline(renderer::IDevice& device, renderer::Format targetFormat);
    bool UploadAtlas(renderer::IDevice& device);

    renderer::IDevice* m_device = nullptr;
    text::GlyphAtlas m_atlas;
    UiDrawList m_list;
    uint64_t m_revision = 0u;       // of the frame in the buffers
    bool m_ready = false;
    ShaderHandle m_vertexShader = ShaderHandle::Invalid();
    ShaderHandle m_fragmentShader = ShaderHandle::Invalid();
    PipelineHandle m_pipeline = PipelineHandle::Invalid();
    renderer::Format m_pipelineFormat = renderer::Format::Unknown;
    bool m_shadersFailed = false;
    TextureHandle m_atlasTexture = TextureHandle::Invalid();
    uint64_t m_atlasRevision = 0u;
    renderer::FrameRingBuffer m_vertexBuffers;
    renderer::FrameRingBuffer m_shapeBuffers;
};

} // namespace engine::addons::ui
