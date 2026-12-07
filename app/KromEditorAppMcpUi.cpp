// =============================================================================
// KROM Engine - app/KromEditorAppMcpUi.cpp
//
// Editor MCP tools for game UI layouts (*.kui, doc/MCP.md): ui_get reads a layout
// with the rectangles it gets on a screen and its problems, ui_preview draws it for
// any resolution with the code the game uses, ui_edit changes it in the UI window like
// the user does (one undo step per call; needs "Allow Scene Changes"). A layout that is
// open in the window is read from there, with its unsaved changes.
// =============================================================================
#include "app/KromEditorApp.hpp"

#ifdef KROM_EDITOR_HAS_IMGUI

#include "addons/editor/EditorPreferences.hpp"
#include "addons/editor/EditorUiWindow.hpp"
#include "addons/mcp/McpImage.hpp"
#include "addons/mcp/McpServer.hpp"
#include "addons/ui/UiLayoutComponent.hpp"
#include "addons/ui/UiRenderer.hpp"
#include "core/AtomicTextFile.hpp"
#include "core/PathUtf8.hpp"
#include "ecs/Components.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <filesystem>

namespace engine::app {

namespace ui = engine::addons::ui;
namespace ed = engine::renderer::addons::editor;
using engine::mcp::JsonQuote;
using engine::mcp::McpCall;
using engine::mcp::McpToolResult;

// One ui_preview call: the target lives until its picture has been read.
struct EditorUiPreview
{
    ui::UiLayout layout;
    ui::UiSolved solved;
    ui::UiFrame frame;
    ui::UiRenderer renderer;
    renderer::IDevice* device = nullptr;
    RenderTargetHandle target = RenderTargetHandle::Invalid();
    float background[3] = {0.f, 0.f, 0.f};   // linear
    bool drawn = false;

    ~EditorUiPreview()
    {
        renderer.OnDeviceShutdown();
        if (device && target.IsValid())
            device->DestroyRenderTarget(target);
    }
};

namespace {

constexpr renderer::Format kPreviewFormat = renderer::Format::RGBA8_UNORM_SRGB;

std::string Num(double value)
{
    if (!std::isfinite(value)) return "null";
    char buf[48];
    std::snprintf(buf, sizeof(buf), "%.6g", value);
    return buf;
}

std::string RectJson(double x, double y, double width, double height)
{
    return "[" + Num(x) + "," + Num(y) + "," + Num(width) + "," + Num(height) + "]";
}

std::string ProblemsJson(const ui::UiSolved& solved, engine::addons::text::FontLibrary& fonts)
{
    std::string json = "\"problems\":[";
    const auto problems = ui::FindUiProblems(solved, fonts);
    for (size_t i = 0; i < problems.size(); ++i)
        json += std::string(i > 0u ? "," : "") + "{\"element\":" + JsonQuote(problems[i].element) +
                ",\"problem\":" + JsonQuote(problems[i].message) + "}";
    return json + "]";
}

std::string SolvedJson(const ui::UiSolved& solved, const ui::UiScreen& screen, engine::addons::text::FontLibrary& fonts)
{
    const double scale = solved.canvas.scale;
    std::string json = "\"screen\":[" + std::to_string(screen.width) + "," + std::to_string(screen.height) +
                       "],\"canvas\":[" + Num(solved.canvas.width) + "," + Num(solved.canvas.height) +
                       "],\"pixelsPerUnit\":" + Num(scale) + ",\"elements\":[";
    const std::vector<std::string> paths = ui::UiBoxPaths(solved);
    for (size_t i = 0; i < solved.boxes.size(); ++i)
    {
        const ui::UiBox& box = solved.boxes[i];
        if (i > 0u) json += ',';
        json += "{\"path\":" + JsonQuote(paths[i]);
        json += ",\"rect\":" + RectJson(box.rect.x, box.rect.y, box.rect.width, box.rect.height) +
                ",\"pixels\":" + RectJson(std::round(box.rect.x * scale), std::round(box.rect.y * scale),
                                          std::round(box.rect.width * scale), std::round(box.rect.height * scale));
        if (box.element->type == ui::UiElementType::Text)
            json += ",\"textSize\":" + Num(box.text.size) + ",\"textPixels\":" + Num(box.text.size * scale) +
                    ",\"lines\":" + std::to_string(box.text.lines.size());
        json += '}';
    }
    return json + "]," + ProblemsJson(solved, fonts);
}

// The open working copy, else the file.
bool ReadLayout(ui::UiSystem& system, const std::string& path, ui::UiLayout& out, std::string& error)
{
    if (const ui::UiLayout* open = ed::OpenUiLayoutCopy(path))
    {
        out = *open;
        return true;
    }
    return system.LoadLayout(path, out, error);
}

uint32_t PixelArg(McpCall& call, const char* key, double fallback)
{
    return static_cast<uint32_t>(std::clamp(call.ArgNumber(key, fallback), 64.0, 8192.0));
}

} // namespace

void KromEditorApp::RegisterMcpUiTools(engine::mcp::McpServer& server)
{
    // ------------------------------------------------------------------ ui_get
    server.AddTool({"ui_get",
        "Game UI layouts (*.kui), read only. Without path: the layouts of the open scene (objects with a "
        "UiLayoutComponent) and all layout files. With path: the layout in the file format ('layout'), the "
        "rectangle every visible element gets on a screen of width x height pixels ('rect' [x,y,width,height] in "
        "canvas units, 'pixels' on that screen; 'path' names the element for ui_edit) and 'problems': text too small to read or cut off, elements outside "
        "the screen, missing fonts or characters. Units are not pixels: the canvas is scaled to every screen and "
        "gets wider or higher for other aspect ratios.",
        R"j({"type":"object","properties":{)j"
        R"j("path":{"type":"string","description":"Layout file relative to Assets, e.g. UI/HUD.kui"},)j"
        R"j("width":{"type":"integer","description":"Screen width in pixels, default 1920"},)j"
        R"j("height":{"type":"integer","description":"Screen height in pixels, default 1080"}}})j",
        [this](McpCall& call) {
            ConfigureGameUi();
            const std::string path = call.ArgString("path");
            if (path.empty())
            {
                std::string scene;
                m_world->View<UiLayoutComponent>([&](EntityID id, UiLayoutComponent& c) {
                    const auto* name = m_world->Get<NameComponent>(id);
                    scene += std::string(scene.empty() ? "" : ",") + "{\"object\":" + JsonQuote(name ? name->name : "") +
                             ",\"path\":" + JsonQuote(c.layoutPath) + ",\"visible\":" + (c.visible ? "true" : "false") +
                             ",\"order\":" + std::to_string(c.order) + "}";
                });
                std::string files;
                const std::filesystem::path root = GetCurrentAssetRoot();
                std::error_code ec;
                for (std::filesystem::recursive_directory_iterator it(root, std::filesystem::directory_options::skip_permission_denied, ec), end;
                     !ec && it != end; it.increment(ec))
                    if (it->path().extension() == ".kui")
                        files += (files.empty() ? "" : ",") + JsonQuote(PathToGenericUtf8(it->path().lexically_relative(root)));
                call.Finish({false, "{\"sceneLayouts\":[" + scene + "],\"files\":[" + files + "],\"canvas\":[" +
                                        std::to_string(m_projectSettings.uiReferenceWidth) + "," +
                                        std::to_string(m_projectSettings.uiReferenceHeight) + "]}", {}});
                return true;
            }
            ui::UiLayout layout;
            std::string error;
            if (!ReadLayout(m_game.Ui(), path, layout, error))
            {
                call.Fail("'" + path + "': " + error);
                return true;
            }
            const ui::UiScreen screen = m_game.Ui().Screen(PixelArg(call, "width", 1920.0), PixelArg(call, "height", 1080.0));
            const ui::UiSolved solved = ui::SolveUiLayout(layout, screen, m_game.Ui().Fonts());
            call.Finish({false, "{\"path\":" + JsonQuote(path) + "," + SolvedJson(solved, screen, m_game.Ui().Fonts()) +
                                    ",\"unsavedChanges\":" + (ed::UiLayoutDirty(path) ? "true" : "false") +
                                    ",\"layout\":" + ui::WriteUiLayout(layout) + "}", {}});
            return true;
        }});

    // -------------------------------------------------------------- ui_preview
    server.AddTool({"ui_preview",
        "PNG of a game UI layout (*.kui) on a screen of width x height pixels, drawn with the code the game uses "
        "over a plain background. crop [x,y,width,height] in pixels shows a part at full resolution, e.g. to check "
        "how sharp text is; otherwise the image is scaled down to maxWidth. Read only.",
        R"j({"type":"object","required":["path"],"properties":{)j"
        R"j("path":{"type":"string","description":"Layout file relative to Assets, e.g. UI/HUD.kui"},)j"
        R"j("width":{"type":"integer","description":"Screen width in pixels, default 1920"},)j"
        R"j("height":{"type":"integer","description":"Screen height in pixels, default 1080"},)j"
        R"j("crop":{"type":"array","items":{"type":"integer"},"description":"[x,y,width,height] in pixels"},)j"
        R"j("background":{"type":"number","description":"Gray of the background, 0 black to 1 white, default 0.35"},)j"
        R"j("maxWidth":{"type":"integer","description":"Default 1280, 64 to 4096"}}})j",
        [this](McpCall& call) {
            renderer::IDevice* device = m_renderLoop.GetRenderSystem().GetDevice();
            if (!device)
            {
                call.Fail("no graphics device");
                return true;
            }
            if (!call.state)
            {
                if (!m_uiPreview.expired())
                    return false;   // one at a time
                ConfigureGameUi();
                auto preview = std::make_shared<EditorUiPreview>();
                const std::string path = call.ArgString("path");
                std::string error;
                if (!ReadLayout(m_game.Ui(), path, preview->layout, error))
                {
                    call.Fail("'" + path + "': " + error);
                    return true;
                }
                const ui::UiScreen screen = m_game.Ui().Screen(PixelArg(call, "width", 1920.0), PixelArg(call, "height", 1080.0));
                preview->solved = ui::SolveUiLayout(preview->layout, screen, m_game.Ui().Fonts());
                preview->frame.layouts.push_back(&preview->solved);
                preview->frame.width = screen.width;
                preview->frame.height = screen.height;
                preview->frame.revision = 1u;
                const float gray = static_cast<float>(std::clamp(call.ArgNumber("background", 0.35), 0.0, 1.0));
                std::fill_n(preview->background, 3, std::pow(gray, 2.2f));
                renderer::RenderTargetDesc desc{};
                desc.width = screen.width;
                desc.height = screen.height;
                desc.colorFormat = kPreviewFormat;
                desc.hasDepth = false;
                desc.debugName = "UiPreview";
                preview->device = device;
                preview->target = device->CreateRenderTarget(desc);
                if (!preview->target.IsValid())
                {
                    call.Fail("the preview target could not be created");
                    return true;
                }
                m_uiPreview = preview;   // drawn with the next frame, see PrepareUiPictures
                call.state = preview;
                return false;
            }
            const auto preview = std::static_pointer_cast<EditorUiPreview>(call.state);
            if (!preview->drawn)
            {
                if (call.FramesWaited() < 240u)
                    return false;
                call.Fail("the editor drew no frame (minimized or loading?)");
                return true;
            }
            std::vector<uint8_t> rgba;
            uint32_t width = 0u, height = 0u;
            const bool read = device->ReadTexturePixels(device->GetRenderTargetColorTexture(preview->target), rgba, width, height) &&
                              rgba.size() == size_t(width) * height * 4u;
            m_uiPreview.reset();   // the call keeps it alive until here
            if (!read)
            {
                call.Fail("reading the preview back from the GPU failed");
                return true;
            }
            const uint32_t screenWidth = width, screenHeight = height;
            if (const auto* crop = call.Args().Get("crop"); crop && crop->IsArray() && crop->arrayVal.size() == 4u)
            {
                const auto value = [&](size_t i, uint32_t low, uint32_t high) {
                    const double v = crop->At(i).IsNumber() && std::isfinite(crop->At(i).numVal) ? crop->At(i).numVal : 0.0;
                    return static_cast<uint32_t>(std::clamp(v, double(low), double(high)));
                };
                const uint32_t x = value(0u, 0u, width - 1u), y = value(1u, 0u, height - 1u);
                const uint32_t w = value(2u, 1u, width - x), h = value(3u, 1u, height - y);
                std::vector<uint8_t> part(size_t(w) * h * 4u);
                for (uint32_t row = 0u; row < h; ++row)
                    std::copy_n(&rgba[(size_t(y + row) * width + x) * 4u], size_t(w) * 4u, &part[size_t(row) * w * 4u]);
                rgba = std::move(part);
                width = w;
                height = h;
            }
            std::vector<uint8_t> scaled;
            uint32_t outWidth = 0u, outHeight = 0u;
            const uint32_t maxWidth = static_cast<uint32_t>(std::clamp(call.ArgNumber("maxWidth", 1280.0), 64.0, 4096.0));
            engine::mcp::DownscaleRgba(rgba, width, height, maxWidth, scaled, outWidth, outHeight);
            McpToolResult result;
            result.text = "{\"screen\":[" + std::to_string(screenWidth) + "," + std::to_string(screenHeight) + "],\"width\":" +
                          std::to_string(outWidth) + ",\"height\":" + std::to_string(outHeight) + "}";
            result.imagePngBase64 = engine::mcp::Base64Encode(engine::mcp::EncodePngRgb(scaled, outWidth, outHeight));
            call.Finish(std::move(result));
            return true;
        }});

    // ----------------------------------------------------------------- ui_edit
    server.AddTool({"ui_edit",
        "Changes a game UI layout (*.kui) in the UI window like the user does there: the layout opens in a tab, all "
        "operations of a call are one undo step, and with an error nothing is changed. Needs 'Allow Scene Changes', not "
        "in Play. 'create' true makes the file if it does not exist. Unsaved until 'save' true (or the editor's auto save). "
        "Elements are named by their path ('Health/HealthBar') or a name that exists once. Operations, each with 'op': "
        "'add' type (panel, text), name?, parent? (default top level), index? (0 = behind its siblings, default in front), "
        "fields?; 'set' element or elements, fields; 'remove' element; 'rename' element, name; 'move' element, parent? "
        "('' = top level), index?, keepPlace? (default true: stays where it is on the screen); 'duplicate' element, name?; "
        "'order' element, to (front, forward, backward, back); 'align' elements, to (left, center, right, top, middle, "
        "bottom; one element: to its parent and anchored there, several: to the last one); 'distribute' elements (three or "
        "more), direction (horizontal, vertical); 'same_size' elements, side (width, height; of the last one); 'layout' "
        "limitAspect (true: stays in the middle of wide screens). 'fields' are the values to change in the file format: "
        "visible, opacity, x and y {anchor (left/center/right, top/center/bottom), offset (from the anchored edge inwards), "
        "mode (fixed, percent, stretch, content), size, min, max, marginStart, marginEnd}, padding {left, top, right, "
        "bottom}, fill {mode (solid, horizontal, vertical, corners), colors ['#RRGGBBAA', ...] (1, 2, 2 or 4)}; panels: "
        "cornerRadius, borderWidth, borderColor; texts: text {text, font (path in Assets, '' = default), size, alignX, "
        "alignY, wrap, fit (overflow, ellipsis, shrink), minSize, lineSpacing, fillPerGlyph, outlineWidth, outlineColor, "
        "shadowX, shadowY, shadowColor}. A new panel is 320 x 120 and dark, a new text as large as its content. Sizes are "
        "canvas units (see ui_get). Returns the created paths and the problems on a screen of width x height.",
        R"j({"type":"object","required":["path"],"properties":{)j"
        R"j("path":{"type":"string","description":"Layout file relative to Assets, e.g. UI/HUD.kui"},)j"
        R"j("create":{"type":"boolean"},)j"
        R"j("operations":{"type":"array","items":{"type":"object"}},)j"
        R"j("select":{"type":"array","items":{"type":"string"},"description":"Elements to select in the window"},)j"
        R"j("save":{"type":"boolean"},)j"
        R"j("width":{"type":"integer","description":"Screen for align, distribute and problems, default 1920"},)j"
        R"j("height":{"type":"integer","description":"Default 1080"}}})j",
        [this](McpCall& call) {
            auto& ctx = *m_editorFrameCtx;
            const auto fail = [&](const std::string& message) {
                call.Fail(message);
                return true;
            };
            if (!ed::GetEditorPreferences().mcpAllowSceneEdits)
                return fail("Changes are switched off. The user can allow them in Editor Settings > External Tools > "
                            "MCP Server > Allow Scene Changes.");
            if (m_playActive)
                return fail("The editor is in play mode; ask the user to stop play.");
            ConfigureGameUi();
            ctx.gameUi = &m_game.Ui();

            const std::filesystem::path relative = PathFromUtf8(call.ArgString("path")).lexically_normal();
            const std::string path = PathToGenericUtf8(relative);
            if (relative.empty() || relative.is_absolute() || relative.has_root_name() || *relative.begin() == ".." ||
                relative.extension() != ".kui")
                return fail("'path' is a .kui file below Assets, e.g. UI/HUD.kui");
            const auto flag = [&](const char* key) {
                const auto* value = call.Args().Get(key);
                return value && value->IsBool() && value->AsBool();
            };
            const std::filesystem::path file = GetCurrentAssetRoot() / relative;
            std::error_code ec;
            if (!std::filesystem::exists(file, ec))
            {
                if (!flag("create"))
                    return fail("'" + path + "' does not exist ('create' true makes it)");
                std::filesystem::create_directories(file.parent_path(), ec);
                if (!WriteTextFileAtomically(file, ui::WriteUiLayout({})))
                    return fail("'" + path + "' could not be written");
            }
            if (!ed::OpenUiLayout(ctx, path))
                return fail("'" + path + "' could not be opened: " + ctx.lastFileMessage);

            const ui::UiScreen screen = m_game.Ui().Screen(PixelArg(call, "width", 1920.0), PixelArg(call, "height", 1080.0));
            std::vector<std::string> created;
            if (const auto* operations = call.Args().Get("operations"))
            {
                std::string error;
                const ui::UiEditSpace space{screen, m_game.Ui().Fonts()};
                if (!ed::EditOpenUiLayout(ctx, path, [&](ui::UiLayout& layout) {
                        return ui::ApplyUiOperations(layout, *operations, space, created, error);
                    }))
                    return fail(error.empty() ? "the layout could not be changed" : error + " (nothing was changed)");
            }
            if (const auto* select = call.Args().Get("select"); select && select->IsArray())
            {
                std::vector<std::string> elements;
                for (const auto& value : select->arrayVal)
                    if (const std::string element = ui::ResolveUiPath(*ed::OpenUiLayoutCopy(path), value.AsString()); !element.empty())
                        elements.push_back(element);
                    else
                        return fail("select: element '" + value.AsString() + "' does not exist or the name is not unique; the operations were done");
                ed::SelectUiElements(path, std::move(elements));
            }
            if (flag("save"))
            {
                (void)ed::SaveOpenUiLayoutsIfChanged(ctx);
                if (ed::UiLayoutDirty(path))
                    return fail("saving failed; the operations were done");
            }
            const ui::UiSolved solved = ui::SolveUiLayout(*ed::OpenUiLayoutCopy(path), screen, m_game.Ui().Fonts());
            std::string paths;
            for (const std::string& element : created)
                paths += (paths.empty() ? "" : ",") + JsonQuote(element);
            call.Finish({false, "{\"path\":" + JsonQuote(path) + ",\"created\":[" + paths + "],\"unsavedChanges\":" +
                                    (ed::UiLayoutDirty(path) ? "true" : "false") + "," + ProblemsJson(solved, m_game.Ui().Fonts()) + "}", {}});
            return true;
        }});
}

// The canvas of the UI window and a waiting ui_preview: both go into targets of their
// own before the pass of the editor UI.
void KromEditorApp::PrepareUiPictures(renderer::IDevice& device, renderer::FramePipelineCallbacks& callbacks)
{
    const ui::UiFrame* window = m_editorFrameCtx && m_uiWindowView.rt.IsValid()
        ? renderer::addons::editor::UiWindowFrame(*m_editorFrameCtx, m_uiWindowView.width, m_uiWindowView.height) : nullptr;
    m_uiWindowDraw = window != nullptr;
    if (window)
        (void)m_uiWindowRenderer.Prepare(device, *window, m_game.Ui().Fonts(), kPreviewFormat);
    const std::shared_ptr<EditorUiPreview> preview = m_uiPreview.lock();
    const bool waiting = preview && !preview->drawn;
    if (waiting)
        (void)preview->renderer.Prepare(device, preview->frame, m_game.Ui().Fonts(), kPreviewFormat);
    if (window || waiting)
        callbacks.Register("frame.before_ui", [this](const renderer::RGExecContext& execCtx) { DrawUiPictures(execCtx); });
}

void KromEditorApp::DrawUiPictures(const renderer::RGExecContext& execCtx)
{
    if (!execCtx.cmd || !execCtx.device)
        return;
    const auto draw = [&](RenderTargetHandle target, uint32_t width, uint32_t height, const float* background, ui::UiRenderer& renderer) {
        renderer::ICommandList& cmd = *execCtx.cmd;
        const TextureHandle texture = execCtx.device->GetRenderTargetColorTexture(target);
        cmd.TransitionResource(texture, renderer::ResourceState::Unknown, renderer::ResourceState::RenderTarget);
        renderer::ICommandList::RenderPassBeginInfo pass{};
        pass.renderTarget = target;
        pass.clearDepth = false;
        std::copy_n(background, 3, pass.colorClear.color);
        pass.colorClear.color[3] = 1.f;
        cmd.BeginRenderPass(pass);
        cmd.SetViewport(0.f, 0.f, static_cast<float>(width), static_cast<float>(height), 0.f, 1.f);
        cmd.SetScissor(0, 0, width, height);
        renderer.Draw(execCtx);
        cmd.EndRenderPass();
        cmd.TransitionResource(texture, renderer::ResourceState::Unknown, renderer::ResourceState::ShaderRead);
    };
    if (m_uiWindowDraw && m_uiWindowView.rt.IsValid())
    {
        constexpr float kCanvas[3]{0.045f, 0.055f, 0.068f};   // linear
        draw(m_uiWindowView.rt, m_uiWindowView.width, m_uiWindowView.height, kCanvas, m_uiWindowRenderer);
    }
    if (const std::shared_ptr<EditorUiPreview> preview = m_uiPreview.lock(); preview && !preview->drawn)
    {
        draw(preview->target, preview->frame.width, preview->frame.height, preview->background, preview->renderer);
        preview->drawn = true;
    }
}

} // namespace engine::app

#endif // KROM_EDITOR_HAS_IMGUI
