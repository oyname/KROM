#pragma once
// =============================================================================
// KROM Engine - addons/editor/EditorAssistant.hpp
//
// Chat state of the editor's assistant window and the parser for Claude Code's
// stream-json output (one JSON object per line). The app starts Claude Code,
// feeds its stdout lines to ApplyAssistantLine and the window draws the chat.
// No process or UI code here, so it can be tested on its own.
// =============================================================================
#include <array>
#include <cstdint>
#include <string>
#include <vector>

namespace engine::renderer::addons::editor {

enum class AssistantMessageRole : uint8_t
{
    User = 0,
    Assistant,
    Tool,    // a tool call of the assistant ("screenshot", "frame_stats", ...)
    Info,    // notes from the editor (stopped, new chat, ...)
    Error,
};

struct AssistantMessage
{
    AssistantMessageRole role = AssistantMessageRole::Assistant;
    std::string          text;
    bool                 toolFailed = false; // Tool: its result came back as an error
    std::string          toolUseId;          // Tool: id to match the result
};

// Login state of Claude Code, checked by the app with `claude auth status`.
enum class AssistantAuth : uint8_t
{
    Unknown = 0,  // not checked yet
    Checking,
    LoggedIn,
    LoggedOut,
    LoggingIn,    // `claude auth login` runs; the browser shows the sign-in page
};

struct AssistantChatState
{
    AssistantAuth auth = AssistantAuth::Unknown;
    // Shown above the assistant's messages ("Claude" or the model name).
    std::string assistantName = "Claude";
    std::vector<AssistantMessage> messages;
    // A request is running: from sending until the "result" line arrives.
    bool        busy = false;
    // Claude Code session of this chat; used to resume after Stop.
    std::string sessionId;
    // Text streamed for the current assistant message (partial messages).
    bool        streamingText = false;
    bool        scrollToBottom = false;
    // Put the keyboard focus into the input field in the next frame (after
    // sending, and when the window opens).
    bool        focusInput = true;
    std::array<char, 4096> input{};
};

// Applies one stdout line of `claude -p --output-format stream-json`. Unknown
// or malformed lines are ignored. Returns true when the line changed the chat.
bool ApplyAssistantLine(AssistantChatState& chat, const std::string& line);

// Appends a user message and marks the chat busy. Returns the stdin line
// (stream-json user message, without the trailing newline) to send.
std::string BeginAssistantRequest(AssistantChatState& chat, const std::string& text);

// Ends a running request without a result (stopped, process ended).
void AbortAssistantRequest(AssistantChatState& chat, AssistantMessageRole role, const std::string& note);

// "mcp__krom-editor__screenshot" -> "screenshot"; built-in tools stay as they are.
std::string AssistantToolDisplayName(const std::string& toolName);

} // namespace engine::renderer::addons::editor
