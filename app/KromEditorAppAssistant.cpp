// =============================================================================
// KROM Engine - app/KromEditorAppAssistant.cpp
//
// The assistant window's backend, chosen in the editor settings:
// - Claude Code runs as a child process in print mode (stream-json in and out)
//   in the project folder and reaches this editor through the editor MCP
//   server. Restricted: no shell tools, file tools only in the project, no
//   permission prompts (anything that would ask is refused).
// - OpenAI-compatible servers (OpenAI, Ollama, LM Studio) through the
//   engine_ai_agent addon; its tools are the same MCP tools, called in process.
// =============================================================================
#include "app/KromEditorApp.hpp"

#ifdef KROM_EDITOR_HAS_IMGUI

#include "addons/ai_agent/OpenAiAgent.hpp"
#include "addons/editor/EditorCommands.hpp"
#include "addons/editor/EditorLocalization.hpp"
#include "addons/editor/EditorPreferences.hpp"
#include "core/Debug.hpp"
#include "core/PathUtf8.hpp"
#include "serialization/SceneSerializer.hpp"

#include <chrono>
#include <cstdlib>
#include <future>

namespace engine::app {

namespace {

using renderer::addons::editor::AssistantAuth;
using renderer::addons::editor::AssistantMessageRole;
using renderer::addons::editor::Translate;

constexpr const char* kAssistantPromptTemplate =
    "You are the built-in assistant of the KROM game engine editor. The user writes to you from the "
    "editor's AI Assistant window, which shows plain text with simple Markdown (headings, bullets, code "
    "blocks). Use the krom-editor MCP tools to look at the running editor before answering questions "
    "about it: editor_status, scene_tree, entity_get, selection_get, camera_get, screenshot, log_tail, "
    "frame_stats, and for views camera_set, debug_view and render_settings_get/set. Measure instead of "
    "guessing. To change the scene use asset_list, entity_create, entity_set (field names as entity_get "
    "shows them), component_add/component_remove (physics, audio, particles, ...), material_assign, "
    "entity_set_parent (also to attach an object to a bone object of a figure), "
    "entity_delete and select. Everything you change while answering one message is one undo step, so "
    "the user can revert your whole answer with Ctrl+Z. "
    "Read the current values before changing them, change only what was asked, and say briefly what you "
    "changed. If a tool reports that scene changes are switched off, tell the user where to allow them. "
    "For behaviour (\"make it drivable with the mouse\"): read script_api and an example under "
    "Assets/Scripts, create the script with script_create, write its .hpp/.cpp with your file tools%s, "
    "run script_build until it compiles, then script_attach it and set its fields with entity_set. "
    "Never start Play; tell the user to press Play to try it. "
    "Answer in the user's language and keep answers short. Never save scenes or project "
    "settings; the user saves. Your working directory is the open project; gameplay scripts belong "
    "under Assets/Scripts. You cannot run commands or programs.";

std::string AssistantPrompt(bool openAi)
{
    // The OpenAI backend brings its own three file tools; Claude Code has Read/Write/Edit.
    const char* fileTools = openAi ? " (file_list, file_read, file_write)" : "";
    char buffer[4096];
    std::snprintf(buffer, sizeof(buffer), kAssistantPromptTemplate, fileTools);
    return buffer;
}

// Adapter: the OpenAI-compatible agent behind the backend interface.
class OpenAiBackend final : public IAssistantBackend
{
public:
    OpenAiBackend(engine::ai::AgentConfig config, engine::ai::ToolRpc tools)
        : m_agent(std::move(config), std::move(tools)) {}

    bool WriteLine(const std::string& line) override
    {
        std::string error;
        const auto value = serialization::JsonParser::Parse(line, error);
        const auto* message = value.Get("message");
        const auto* content = message ? message->Get("content") : nullptr;
        return error.empty() && content && content->IsString() && m_agent.Send(content->AsString());
    }
    [[nodiscard]] bool IsRunning() const override { return true; }
    [[nodiscard]] std::vector<std::string> TakeLines() override { return m_agent.TakeLines(); }
    [[nodiscard]] std::string StderrTail() const override { return {}; }
    // Stops the running answer but keeps the conversation.
    void Cancel() { m_agent.Cancel(); }

private:
    engine::ai::OpenAiAgent m_agent;
};

// claude.exe lookup is a directory scan; cache it per override value.
const std::filesystem::path& CachedClaudePath(const std::string& overridePath)
{
    static std::string cachedOverride = "\x01";
    static std::filesystem::path cached;
    static double lastLookup = -1.0;
    const double now = static_cast<double>(std::chrono::steady_clock::now().time_since_epoch().count()) / 1e9;
    // Look again now and then, so installing Claude Code needs no editor restart.
    if (overridePath != cachedOverride || (cached.empty() && now - lastLookup > 5.0))
    {
        cachedOverride = overridePath;
        cached = AssistantProcess::FindClaude(overridePath);
        lastLookup = now;
    }
    return cached;
}

// `claude auth status --json`: 1 logged in, 0 not, -1 unknown. Runs on a worker thread.
int QueryClaudeLogin(const std::filesystem::path& claude)
{
    build::ProcessCommand command;
    command.executable = claude;
    command.arguments = {"auth", "status", "--json"};
    std::string output;
    if (!build::CaptureProcessOutput(command, output).error.empty())
        return -1;
    const size_t start = output.find('{');
    if (start == std::string::npos)
        return -1;
    std::string error;
    const auto status = serialization::JsonParser::Parse(output.substr(start), error);
    const auto* loggedIn = status.Get("loggedIn");
    if (!error.empty() || !loggedIn || !loggedIn->IsBool())
        return -1;
    return loggedIn->AsBool() ? 1 : 0;
}

std::string Tail(const std::string& text, size_t maxBytes)
{
    if (text.size() <= maxBytes) return text;
    size_t start = text.size() - maxBytes;
    while (start < text.size() && (static_cast<unsigned char>(text[start]) & 0xC0u) == 0x80u) ++start; // UTF-8 boundary
    return "..." + text.substr(start);
}

} // namespace

bool KromEditorApp::StartAssistantProcess(std::string& outError)
{
    const auto& preferences = renderer::addons::editor::GetEditorPreferences();
    m_assistantBackendKind = preferences.assistantBackend;
    if (preferences.assistantBackend == 1)
    {
        engine::ai::AgentConfig config;
        config.baseUrl = preferences.assistantBaseUrl;
        config.model = preferences.assistantModel;
        config.apiKey = preferences.assistantApiKey;
        if (config.apiKey.empty() && config.baseUrl.find("api.openai.com") != std::string::npos)
            if (const char* key = std::getenv("OPENAI_API_KEY"))
                config.apiKey = key;
        config.systemPrompt = AssistantPrompt(true);
        config.projectRoot = m_projectRoot;
        config.writeRoot = GetCurrentAssetRoot();
        config.sendImages = preferences.assistantSendImages;
        // Tools run in process through the MCP server; the server outlives the
        // backend (both are reset together in UpdateMcpServer and Shutdown).
        engine::mcp::McpServer* server = m_mcpServer.get();
        m_assistantProcess = std::make_unique<OpenAiBackend>(std::move(config),
            [server](const std::string& request, const std::atomic<bool>& cancel) {
                return server ? server->HandleMessage(request, &cancel) : std::string{};
            });
        m_editorState.assistant.assistantName = preferences.assistantModel;
        Debug::Log("KromEditorAppAssistant.cpp: OpenAI-compatible backend %s (%s)",
                   preferences.assistantBaseUrl.c_str(), preferences.assistantModel.c_str());
        return true;
    }
    m_editorState.assistant.assistantName = "Claude";
    const auto& claude = CachedClaudePath(renderer::addons::editor::GetEditorPreferences().toolClaude);
    if (claude.empty())
    {
        outError = Translate("assistant.no_claude");
        return false;
    }
    const std::string mcpConfig =
        "{\"mcpServers\":{\"krom-editor\":{\"type\":\"http\",\"url\":\"http://127.0.0.1:" +
        std::to_string(m_mcpPort) + "/mcp\"}}}";
    std::vector<std::string> arguments = {
        "-p",
        "--input-format", "stream-json",
        "--output-format", "stream-json",
        "--include-partial-messages",
        "--verbose",
        "--restricted",
        "--tools", "Read,Glob,Grep,Edit,Write",
        "--strict-mcp-config",
        "--mcp-config", mcpConfig,
        "--allowedTools", "mcp__krom-editor",
        "--permission-mode", "acceptEdits",
        "--permission-prompts", "none",
        "--append-system-prompt", AssistantPrompt(false),
    };
    // After Stop the conversation continues where it was.
    if (!m_editorState.assistant.sessionId.empty())
    {
        arguments.push_back("--resume");
        arguments.push_back(m_editorState.assistant.sessionId);
    }
    auto process = std::make_unique<AssistantProcess>();
    if (!process->Start(claude, arguments, m_projectRoot, outError))
        return false;
    m_assistantProcess = std::move(process);
    Debug::Log("KromEditorAppAssistant.cpp: started %s", PathToUtf8(claude).c_str());
    return true;
}

void KromEditorApp::SetupAssistantCallbacks()
{
    using namespace renderer::addons::editor;
    m_editorFrameCtx->assistantUnavailable = [this]() -> std::string {
#ifndef _WIN32
        return "assistant.unsupported";
#else
        if (m_projectRoot.empty())
            return "assistant.no_project";
        if (!m_mcpServer || !m_mcpServer->IsRunning())
            return "assistant.mcp_off";
        if (GetEditorPreferences().assistantBackend == 1)
            return GetEditorPreferences().assistantModel.empty() ? std::string("assistant.model_missing") : std::string{};
        if (CachedClaudePath(GetEditorPreferences().toolClaude).empty())
            return "assistant.no_claude";
        switch (m_editorState.assistant.auth)
        {
            case AssistantAuth::Unknown:
            case AssistantAuth::Checking:  return "assistant.login_checking";
            case AssistantAuth::LoggedOut: return "assistant.login_needed";
            case AssistantAuth::LoggingIn: return "assistant.login_waiting";
            case AssistantAuth::LoggedIn:  break;
        }
        return {};
#endif
    };
    m_editorFrameCtx->assistantLogout = [this]() {
        auto& chat = m_editorState.assistant;
        const auto claude = CachedClaudePath(GetEditorPreferences().toolClaude);
        if (claude.empty())
            return;
        m_assistantProcess.reset();
        m_assistantLogin.reset();
        if (chat.busy)
            AbortAssistantRequest(chat, AssistantMessageRole::Info, Translate("assistant.stopped"));
        chat.auth = AssistantAuth::Checking;
        m_assistantLoggingOut = true;
        // Log out, then read the status back; the window waits in "Checking" meanwhile.
        m_assistantAuthCheck = std::async(std::launch::async, [claude]() {
            build::ProcessCommand command;
            command.executable = claude;
            command.arguments = {"auth", "logout"};
            std::string output;
            (void)build::CaptureProcessOutput(command, output);
            return QueryClaudeLogin(claude);
        });
    };
    m_editorFrameCtx->assistantLogin = [this]() {
        auto& chat = m_editorState.assistant;
        const auto& claude = CachedClaudePath(GetEditorPreferences().toolClaude);
        if (claude.empty() || chat.auth == AssistantAuth::LoggingIn)
            return;
        // `auth login` opens the sign-in page in the browser and waits for it.
        auto login = std::make_unique<AssistantProcess>();
        std::string error;
        if (!login->Start(claude, {"auth", "login", "--claudeai"}, m_projectRoot, error))
        {
            chat.messages.push_back({AssistantMessageRole::Error,
                                     std::string(Translate("assistant.start_failed")) + " " + error, false, {}});
            chat.scrollToBottom = true;
            return;
        }
        m_assistantLogin = std::move(login);
        chat.auth = AssistantAuth::LoggingIn;
        m_assistantAuthPollAt = std::chrono::steady_clock::now() + std::chrono::seconds(3);
    };
    m_editorFrameCtx->assistantSend = [this](const std::string& text) {
        auto& chat = m_editorState.assistant;
        // A different backend than the running one: start over (sessions do not carry over).
        if (m_assistantProcess && m_assistantBackendKind != GetEditorPreferences().assistantBackend)
        {
            m_assistantProcess.reset();
            chat.sessionId.clear();
        }
        const std::string line = BeginAssistantRequest(chat, text);
        if (!m_assistantProcess || !m_assistantProcess->IsRunning())
        {
            m_assistantProcess.reset();
            std::string error;
            if (!StartAssistantProcess(error))
            {
                AbortAssistantRequest(chat, AssistantMessageRole::Error,
                                      std::string(Translate("assistant.start_failed")) + " " + error);
                return;
            }
        }
        if (!m_assistantProcess->WriteLine(line))
        {
            AbortAssistantRequest(chat, AssistantMessageRole::Error, Translate("assistant.process_ended"));
            return;
        }
        // Everything changed while Claude answers this message becomes one undo
        // step; UpdateAssistant commits it when the answer ends.
        if (!m_assistantTransactionOpen && !m_playActive)
            m_assistantTransactionOpen = BeginEditorTransaction(*m_editorFrameCtx, "history.ai_request");
    };
    m_editorFrameCtx->assistantStop = [this]() {
        // OpenAI backend: cancel in place, the conversation stays. Claude Code:
        // ending the process is the reliable way; the next message resumes the session.
        if (auto* openAi = dynamic_cast<OpenAiBackend*>(m_assistantProcess.get()))
            openAi->Cancel();
        else
            m_assistantProcess.reset();
        AbortAssistantRequest(m_editorState.assistant, AssistantMessageRole::Info, Translate("assistant.stopped"));
    };
    m_editorFrameCtx->assistantNewChat = [this]() {
        m_assistantProcess.reset();
        auto& chat = m_editorState.assistant;
        chat.messages.clear();
        chat.sessionId.clear();
        chat.busy = false;
        chat.streamingText = false;
    };
    m_editorFrameCtx->assistantEnableMcp = [this]() {
        auto preferences = GetEditorPreferences();
        preferences.mcpServer = true;
        if (SaveEditorPreferences(preferences))
            m_editorState.editorPreferences.mcpServer = true;
    };
}

void KromEditorApp::UpdateAssistantLogin()
{
    // Logging in concerns Claude Code only.
    if (renderer::addons::editor::GetEditorPreferences().assistantBackend != 0)
        return;
    using renderer::addons::editor::AssistantAuth;
    auto& chat = m_editorState.assistant;
    const auto pushInfo = [&](AssistantMessageRole role, const char* key) {
        chat.messages.push_back({role, Translate(key), false, {}});
        chat.scrollToBottom = true;
    };
    const auto now = std::chrono::steady_clock::now();

    // A status check finished.
    if (m_assistantAuthCheck.valid() &&
        m_assistantAuthCheck.wait_for(std::chrono::seconds(0)) == std::future_status::ready)
    {
        const int loggedIn = m_assistantAuthCheck.get(); // 1 yes, 0 no, -1 unknown
        if (chat.auth == AssistantAuth::LoggingIn)
        {
            const bool loginEnded = !m_assistantLogin || !m_assistantLogin->IsRunning();
            if (loggedIn == 1)
            {
                m_assistantLogin.reset();
                // A chat process started before the login still has no credentials.
                m_assistantProcess.reset();
                chat.auth = AssistantAuth::LoggedIn;
                pushInfo(AssistantMessageRole::Info, "assistant.logged_in");
            }
            else if (loginEnded)
            {
                m_assistantLogin.reset();
                chat.auth = AssistantAuth::LoggedOut;
                pushInfo(AssistantMessageRole::Error, "assistant.login_failed");
            }
        }
        else if (chat.auth == AssistantAuth::Checking)
        {
            // Unknown result: let the user try; a real login error shows the button again.
            chat.auth = loggedIn == 0 ? AssistantAuth::LoggedOut : AssistantAuth::LoggedIn;
            if (m_assistantLoggingOut && loggedIn == 0)
                pushInfo(AssistantMessageRole::Info, "assistant.logged_out");
            m_assistantLoggingOut = false;
        }
    }

    // Some versions print the sign-in address instead of opening the browser.
    if (m_assistantLogin)
        for (const std::string& line : m_assistantLogin->TakeLines())
            if (line.find("https://") != std::string::npos)
            {
                chat.messages.push_back({AssistantMessageRole::Info, line, false, {}});
                chat.scrollToBottom = true;
            }

    // Start a check: once when the window is first shown, then every few seconds while logging in.
    if (m_assistantAuthCheck.valid())
        return;
    const auto& claude = CachedClaudePath(renderer::addons::editor::GetEditorPreferences().toolClaude);
    if (claude.empty())
        return;
    const bool firstCheck = chat.auth == AssistantAuth::Unknown && m_editorState.showAssistant;
    const bool loginPoll = chat.auth == AssistantAuth::LoggingIn &&
                           (now >= m_assistantAuthPollAt || !m_assistantLogin || !m_assistantLogin->IsRunning());
    if (!firstCheck && !loginPoll)
        return;
    if (firstCheck)
        chat.auth = AssistantAuth::Checking;
    m_assistantAuthPollAt = now + std::chrono::seconds(3);
    m_assistantAuthCheck = std::async(std::launch::async, [claude]() { return QueryClaudeLogin(claude); });
}

void KromEditorApp::FinishAssistantTransaction()
{
    if (!m_assistantTransactionOpen)
        return;
    m_assistantTransactionOpen = false;
    if (m_editorFrameCtx)
        (void)renderer::addons::editor::CommitEditorTransaction(*m_editorFrameCtx);
}

void KromEditorApp::UpdateAssistant()
{
    UpdateAssistantLogin();
    auto& chat = m_editorState.assistant;
    // The answer ended (result, Stop, New Chat, logout, process gone) or Play
    // started: close the undo step of this message.
    if (m_assistantTransactionOpen && (!chat.busy || m_playActive))
        FinishAssistantTransaction();
    if (!m_assistantProcess)
        return;
    for (const std::string& line : m_assistantProcess->TakeLines())
        renderer::addons::editor::ApplyAssistantLine(chat, line);
    // The MCP server went away (switched off, port changed): Claude Code cannot work on.
    const bool mcpGone = !m_mcpServer || !m_mcpServer->IsRunning();
    if (mcpGone || !m_assistantProcess->IsRunning())
    {
        for (const std::string& line : m_assistantProcess->TakeLines())
            renderer::addons::editor::ApplyAssistantLine(chat, line);
        const std::string stderrTail = Tail(m_assistantProcess->StderrTail(), 600);
        m_assistantProcess.reset();
        if (chat.busy)
        {
            std::string note = Translate(mcpGone ? "assistant.mcp_off" : "assistant.process_ended");
            if (!mcpGone && !stderrTail.empty())
                note += "\n" + stderrTail;
            renderer::addons::editor::AbortAssistantRequest(chat, AssistantMessageRole::Error, note);
        }
    }
}

} // namespace engine::app

#endif // KROM_EDITOR_HAS_IMGUI
