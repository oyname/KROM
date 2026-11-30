// =============================================================================
// KROM Engine - addons/editor/EditorAssistantWindow.cpp
// Window "Assistant": chat with Claude Code, which looks into this editor
// through the editor MCP server. The app owns the Claude Code process; the
// window only draws the chat and calls the ctx.assistant* callbacks.
// =============================================================================
#include "addons/editor/EditorUIInternal.hpp"

#ifdef KROM_EDITOR_HAS_IMGUI

#include "addons/editor/EditorIcons.hpp"

#include <cstring>

namespace engine::renderer::addons::editor::detail {

namespace {

const ImVec4 kErrorColor{1.f, .45f, .4f, 1.f};

std::string LocalizedLabel(const char* key, const char* prefix = "")
{
    return std::string(prefix) + Translate(key) + "###" + key;
}

// Removes **bold** and `code` markers; the window has no rich text.
std::string StripInlineMarkdown(const std::string& line)
{
    std::string out;
    out.reserve(line.size());
    for (size_t i = 0; i < line.size(); ++i)
    {
        if (line.compare(i, 2, "**") == 0) { ++i; continue; }
        if (line[i] == '`') continue;
        out += line[i];
    }
    return out;
}

// Small Markdown subset: headings, bullets, numbered lists, code blocks.
void DrawMarkdownLite(const std::string& text)
{
    const ImVec4 headingColor = ImGui::GetStyleColorVec4(ImGuiCol_CheckMark);
    const ImVec4 codeColor = ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled);
    bool inCode = false;
    size_t start = 0u;
    while (start <= text.size())
    {
        size_t end = text.find('\n', start);
        if (end == std::string::npos) end = text.size();
        std::string line = text.substr(start, end - start);
        start = end + 1u;
        if (line.rfind("```", 0) == 0)
        {
            inCode = !inCode;
            continue;
        }
        if (inCode)
        {
            ImGui::PushStyleColor(ImGuiCol_Text, codeColor);
            ImGui::TextUnformatted(line.empty() ? " " : line.c_str());
            ImGui::PopStyleColor();
            continue;
        }
        size_t hashes = 0u;
        while (hashes < line.size() && line[hashes] == '#') ++hashes;
        if (hashes > 0u && hashes < line.size() && line[hashes] == ' ')
        {
            ImGui::PushStyleColor(ImGuiCol_Text, headingColor);
            ImGui::TextWrapped("%s", StripInlineMarkdown(line.substr(hashes + 1u)).c_str());
            ImGui::PopStyleColor();
            continue;
        }
        const size_t indent = line.find_first_not_of(' ');
        if (indent != std::string::npos && (line.compare(indent, 2, "- ") == 0 || line.compare(indent, 2, "* ") == 0))
        {
            ImGui::Indent(static_cast<float>(indent) * 4.f);
            ImGui::Bullet();
            ImGui::SameLine();
            ImGui::TextWrapped("%s", StripInlineMarkdown(line.substr(indent + 2u)).c_str());
            ImGui::Unindent(static_cast<float>(indent) * 4.f);
            continue;
        }
        if (line.empty())
        {
            ImGui::Dummy(ImVec2(0.f, ImGui::GetTextLineHeight() * .4f));
            continue;
        }
        ImGui::TextWrapped("%s", StripInlineMarkdown(line).c_str());
    }
}

void DrawMessage(const AssistantMessage& message, const std::string& assistantName)
{
    const ImVec4 accent = ImGui::GetStyleColorVec4(ImGuiCol_CheckMark);
    switch (message.role)
    {
        case AssistantMessageRole::User:
            ImGui::PushStyleColor(ImGuiCol_Text, accent);
            ImGui::TextUnformatted(Translate("assistant.you"));
            ImGui::PopStyleColor();
            ImGui::TextWrapped("%s", message.text.c_str());
            break;
        case AssistantMessageRole::Assistant:
            ImGui::PushStyleColor(ImGuiCol_Text, accent);
            ImGui::TextUnformatted(assistantName.c_str());
            ImGui::PopStyleColor();
            DrawMarkdownLite(message.text);
            break;
        case AssistantMessageRole::Tool:
            if (message.toolFailed) ImGui::PushStyleColor(ImGuiCol_Text, kErrorColor);
            else ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled));
            ImGui::Text(ICON_LC_CHEVRON_RIGHT " %s%s", message.text.c_str(),
                        message.toolFailed ? Translate("assistant.tool_failed") : "");
            ImGui::PopStyleColor();
            break;
        case AssistantMessageRole::Info:
            ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled));
            ImGui::TextWrapped("%s", message.text.c_str());
            ImGui::PopStyleColor();
            break;
        case AssistantMessageRole::Error:
            ImGui::PushStyleColor(ImGuiCol_Text, kErrorColor);
            ImGui::TextWrapped("%s", message.text.c_str());
            ImGui::PopStyleColor();
            break;
    }
}

std::string Trimmed(const char* text)
{
    std::string value = text;
    const size_t first = value.find_first_not_of(" \t\r\n");
    if (first == std::string::npos) return {};
    const size_t last = value.find_last_not_of(" \t\r\n");
    return value.substr(first, last - first + 1u);
}

} // namespace

void DrawAssistantWindow(EditorFrameContext& ctx)
{
    auto& chat = ctx.state.assistant;
    if (!ctx.state.showAssistant)
    {
        chat.focusInput = true; // next time the window opens
        return;
    }
    const float scale = ImGui::GetStyle().FontScaleMain;
    ImGui::SetNextWindowSize(ImVec2(440.f * scale, 560.f * scale), ImGuiCond_FirstUseEver);
    const std::string title = std::string(Translate("assistant.title")) + "###assistant";
    auto& placement = ctx.state.assistantWindowPlacement;
    const ImGuiWindowFlags flags = PrepareEditorWindowPlacement(placement);
    if (ImGui::Begin(title.c_str(), &ctx.state.showAssistant, flags))
    {
        DrawEditorWindowSizeButton(placement);
        // Empty = ready; otherwise a translation key for the reason.
        const std::string unavailable = ctx.assistantUnavailable ? ctx.assistantUnavailable() : std::string("assistant.unsupported");

        const ImGuiStyle& style = ImGui::GetStyle();
        const float inputHeight = ImGui::GetTextLineHeight() * 3.f + style.FramePadding.y * 2.f;
        const float noticeHeight = unavailable.empty() ? 0.f : ImGui::GetTextLineHeight() * 3.f + ImGui::GetFrameHeightWithSpacing();
        const float footer = inputHeight + ImGui::GetFrameHeightWithSpacing() + style.ItemSpacing.y * 2.f + noticeHeight;

        if (ImGui::BeginChild("##assistant_history", ImVec2(0.f, -footer), ImGuiChildFlags_Borders))
        {
            if (chat.messages.empty())
            {
                ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled));
                ImGui::TextWrapped("%s", Translate("assistant.empty_hint"));
                ImGui::PopStyleColor();
            }
            for (size_t i = 0; i < chat.messages.size(); ++i)
            {
                const AssistantMessage& message = chat.messages[i];
                ImGui::PushID(static_cast<int>(i));
                ImGui::BeginGroup();
                DrawMessage(message, chat.assistantName);
                ImGui::EndGroup();
                if (ImGui::BeginPopupContextItem("##assistant_copy"))
                {
                    if (ImGui::MenuItem(LocalizedLabel("assistant.copy", ICON_LC_COPY "  ").c_str()))
                        ImGui::SetClipboardText(message.text.c_str());
                    ImGui::EndPopup();
                }
                if (message.role != AssistantMessageRole::Tool ||
                    (i + 1u < chat.messages.size() && chat.messages[i + 1u].role != AssistantMessageRole::Tool))
                    ImGui::Spacing();
                ImGui::PopID();
            }
            if (chat.busy)
            {
                static const char* dots[] = {"", ".", "..", "..."};
                const int phase = static_cast<int>(ImGui::GetTime() * 3.0) % 4;
                ImGui::TextDisabled("%s%s", Translate("assistant.working"), dots[phase]);
            }
            if (chat.scrollToBottom)
            {
                ImGui::SetScrollHereY(1.f);
                chat.scrollToBottom = false;
            }
        }
        ImGui::EndChild();

        if (!unavailable.empty())
        {
            ImGui::PushStyleColor(ImGuiCol_Text, kErrorColor);
            ImGui::TextWrapped("%s", Translate(unavailable.c_str()));
            ImGui::PopStyleColor();
            if (unavailable == "assistant.mcp_off" && ctx.assistantEnableMcp &&
                ImGui::Button(LocalizedLabel("assistant.enable_mcp").c_str()))
                ctx.assistantEnableMcp();
            if (unavailable == "assistant.login_needed" && ctx.assistantLogin &&
                ImGui::Button(LocalizedLabel("assistant.login").c_str()))
                ctx.assistantLogin();
        }

        const bool ready = unavailable.empty() && !chat.busy;
        ImGui::BeginDisabled(!unavailable.empty());
        // Enter deactivates the field; take the focus back so the next message can be typed at once.
        if (chat.focusInput && unavailable.empty())
        {
            ImGui::SetKeyboardFocusHere();
            chat.focusInput = false;
        }
        const bool submitted = ImGui::InputTextMultiline("##assistant_input", chat.input.data(), chat.input.size(),
                                                         ImVec2(-FLT_MIN, inputHeight),
                                                         ImGuiInputTextFlags_CtrlEnterForNewLine |
                                                         ImGuiInputTextFlags_EnterReturnsTrue);
        ImGui::EndDisabled();
        const std::string text = Trimmed(chat.input.data());
        ImGui::BeginDisabled(!ready || text.empty());
        const bool sendClicked = ImGui::Button(LocalizedLabel("assistant.send").c_str());
        ImGui::EndDisabled();
        if ((submitted || sendClicked) && ready && !text.empty() && ctx.assistantSend)
        {
            ctx.assistantSend(text);
            chat.input[0] = '\0';
        }
        // Also after Enter while Claude is still working: the text stays, the focus too.
        if (submitted || sendClicked)
            chat.focusInput = true;
        ImGui::SameLine();
        ImGui::BeginDisabled(!chat.busy);
        if (ImGui::Button(LocalizedLabel("assistant.stop").c_str()) && ctx.assistantStop)
            ctx.assistantStop();
        ImGui::EndDisabled();
        ImGui::SameLine();
        if (ImGui::Button(LocalizedLabel("assistant.new_chat", ICON_LC_TRASH_2 "  ").c_str()) && ctx.assistantNewChat)
        {
            ctx.assistantNewChat();
            chat.focusInput = true;
        }
        if (chat.auth == AssistantAuth::LoggedIn && ctx.assistantLogout)
        {
            ImGui::SameLine();
            if (ImGui::Button(LocalizedLabel("assistant.logout").c_str()))
                ImGui::OpenPopup("##assistant_logout");
        }
        ImGui::SameLine();
        ImGui::TextDisabled("%s", Translate("assistant.input_hint"));

        // Logging out affects every use of Claude Code on this computer, so ask first.
        if (ImGui::BeginPopupModal("##assistant_logout", nullptr, ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoTitleBar))
        {
            ImGui::PushTextWrapPos(ImGui::GetFontSize() * 26.f);
            ImGui::TextWrapped("%s", Translate("assistant.logout_confirm"));
            ImGui::PopTextWrapPos();
            ImGui::Spacing();
            if (ImGui::Button(LocalizedLabel("assistant.logout").c_str()))
            {
                ctx.assistantLogout();
                ImGui::CloseCurrentPopup();
            }
            ImGui::SameLine();
            if (ImGui::Button(LocalizedLabel("assistant.cancel").c_str()) || ImGui::IsKeyPressed(ImGuiKey_Escape, false))
                ImGui::CloseCurrentPopup();
            ImGui::EndPopup();
        }
    }
    ImGui::End();
}

} // namespace engine::renderer::addons::editor::detail

#endif // KROM_EDITOR_HAS_IMGUI
