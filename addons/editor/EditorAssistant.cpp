// =============================================================================
// KROM Engine - addons/editor/EditorAssistant.cpp
// =============================================================================
#include "addons/editor/EditorAssistant.hpp"

#include "addons/editor/EditorLocalization.hpp"
#include "serialization/SceneSerializer.hpp"

#include <cstdio>

namespace engine::renderer::addons::editor {

using serialization::JsonParser;
using serialization::JsonValue;

namespace {

std::string Quote(const std::string& text)
{
    std::string out = "\"";
    for (const char ch : text)
    {
        const auto c = static_cast<unsigned char>(ch);
        switch (c)
        {
            case '"':  out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\n': out += "\\n"; break;
            case '\r': out += "\\r"; break;
            case '\t': out += "\\t"; break;
            default:
                if (c < 0x20u)
                {
                    char buf[8];
                    std::snprintf(buf, sizeof(buf), "\\u%04x", c);
                    out += buf;
                }
                else
                    out += ch;
        }
    }
    return out + "\"";
}

const std::string& StringOf(const JsonValue* value)
{
    static const std::string empty;
    return value && value->IsString() ? value->AsString() : empty;
}

AssistantMessage* LastMessage(AssistantChatState& chat)
{
    return chat.messages.empty() ? nullptr : &chat.messages.back();
}

void Push(AssistantChatState& chat, AssistantMessageRole role, std::string text)
{
    chat.messages.push_back({role, std::move(text), false, {}});
    chat.scrollToBottom = true;
}

void DropEmptyAssistantMessages(AssistantChatState& chat)
{
    std::erase_if(chat.messages, [](const AssistantMessage& m) {
        return m.role == AssistantMessageRole::Assistant && m.text.find_first_not_of(" \t\r\n") == std::string::npos;
    });
}

// Partial messages: text arrives as content_block deltas.
bool ApplyStreamEvent(AssistantChatState& chat, const JsonValue& event)
{
    const std::string& type = StringOf(event.Get("type"));
    if (type == "message_start")
    {
        chat.streamingText = false;
        return false;
    }
    if (type == "content_block_start")
    {
        const JsonValue* block = event.Get("content_block");
        if (block && StringOf(block->Get("type")) == "text")
        {
            Push(chat, AssistantMessageRole::Assistant, StringOf(block->Get("text")));
            chat.streamingText = true;
            return true;
        }
        return false;
    }
    if (type == "content_block_delta")
    {
        const JsonValue* delta = event.Get("delta");
        if (!delta || StringOf(delta->Get("type")) != "text_delta")
            return false;
        const std::string& text = StringOf(delta->Get("text"));
        AssistantMessage* last = LastMessage(chat);
        if (!chat.streamingText || !last || last->role != AssistantMessageRole::Assistant)
        {
            Push(chat, AssistantMessageRole::Assistant, text);
            chat.streamingText = true;
        }
        else
            last->text += text;
        chat.scrollToBottom = true;
        return true;
    }
    return false;
}

} // namespace

std::string AssistantToolDisplayName(const std::string& toolName)
{
    static const std::string prefix = "mcp__krom-editor__";
    if (toolName.rfind(prefix, 0) == 0)
        return toolName.substr(prefix.size());
    return toolName;
}

std::string BeginAssistantRequest(AssistantChatState& chat, const std::string& text)
{
    Push(chat, AssistantMessageRole::User, text);
    chat.busy = true;
    chat.streamingText = false;
    return "{\"type\":\"user\",\"message\":{\"role\":\"user\",\"content\":" + Quote(text) + "}}";
}

void AbortAssistantRequest(AssistantChatState& chat, AssistantMessageRole role, const std::string& note)
{
    DropEmptyAssistantMessages(chat);
    chat.busy = false;
    chat.streamingText = false;
    if (!note.empty())
        Push(chat, role, note);
}

bool ApplyAssistantLine(AssistantChatState& chat, const std::string& line)
{
    const size_t first = line.find_first_not_of(" \t\r\n");
    if (first == std::string::npos || line[first] != '{')
        return false;
    std::string error;
    const JsonValue root = JsonParser::Parse(line, error);
    if (!error.empty() || !root.IsObject())
        return false;
    const std::string& type = StringOf(root.Get("type"));

    if (type == "system")
    {
        if (StringOf(root.Get("subtype")) != "init")
            return false;
        if (const std::string& id = StringOf(root.Get("session_id")); !id.empty())
            chat.sessionId = id;
        // The editor connection is the point of the window; say so when it failed.
        if (const JsonValue* servers = root.Get("mcp_servers"); servers && servers->IsArray())
            for (const JsonValue& server : servers->arrayVal)
                if (StringOf(server.Get("name")) == "krom-editor" && StringOf(server.Get("status")) != "connected")
                {
                    Push(chat, AssistantMessageRole::Error,
                         std::string(Translate("assistant.mcp_failed")) + " (" + StringOf(server.Get("status")) + ")");
                    return true;
                }
        return false;
    }

    if (type == "stream_event")
    {
        const JsonValue* event = root.Get("event");
        return event && event->IsObject() && ApplyStreamEvent(chat, *event);
    }

    if (type == "assistant")
    {
        const JsonValue* message = root.Get("message");
        const JsonValue* content = message ? message->Get("content") : nullptr;
        if (!content || !content->IsArray())
            return false;
        bool changed = false;
        for (const JsonValue& block : content->arrayVal)
        {
            const std::string& blockType = StringOf(block.Get("type"));
            // Text already arrived as deltas when partial messages are on.
            if (blockType == "text" && !chat.streamingText)
            {
                const std::string& text = StringOf(block.Get("text"));
                if (!text.empty())
                {
                    Push(chat, AssistantMessageRole::Assistant, text);
                    changed = true;
                }
            }
            else if (blockType == "tool_use")
            {
                AssistantMessage tool{AssistantMessageRole::Tool, AssistantToolDisplayName(StringOf(block.Get("name"))),
                                      false, StringOf(block.Get("id"))};
                chat.messages.push_back(std::move(tool));
                chat.scrollToBottom = true;
                changed = true;
            }
        }
        chat.streamingText = false;
        return changed;
    }

    if (type == "user")
    {
        // Tool results: mark failed tool calls.
        const JsonValue* message = root.Get("message");
        const JsonValue* content = message ? message->Get("content") : nullptr;
        if (!content || !content->IsArray())
            return false;
        bool changed = false;
        for (const JsonValue& block : content->arrayVal)
        {
            if (StringOf(block.Get("type")) != "tool_result")
                continue;
            const JsonValue* isError = block.Get("is_error");
            if (!isError || !isError->IsBool() || !isError->AsBool())
                continue;
            const std::string& id = StringOf(block.Get("tool_use_id"));
            for (auto it = chat.messages.rbegin(); it != chat.messages.rend(); ++it)
                if (it->role == AssistantMessageRole::Tool && it->toolUseId == id)
                {
                    it->toolFailed = true;
                    changed = true;
                    break;
                }
        }
        return changed;
    }

    if (type == "result")
    {
        if (const std::string& id = StringOf(root.Get("session_id")); !id.empty())
            chat.sessionId = id;
        DropEmptyAssistantMessages(chat);
        chat.busy = false;
        chat.streamingText = false;
        const JsonValue* isError = root.Get("is_error");
        if (isError && isError->IsBool() && isError->AsBool())
        {
            const std::string& text = StringOf(root.Get("result"));
            AssistantMessage* last = LastMessage(chat);
            // Errors such as "Not logged in" also arrive as assistant text first.
            if (last && last->role == AssistantMessageRole::Assistant && last->text == text)
                last->role = AssistantMessageRole::Error;
            else
                Push(chat, AssistantMessageRole::Error, text.empty() ? std::string(Translate("assistant.error")) : text);
            if (text.find("/login") != std::string::npos || text.find("Not logged in") != std::string::npos)
                chat.auth = AssistantAuth::LoggedOut;
        }
        chat.scrollToBottom = true;
        return true;
    }
    return false;
}

} // namespace engine::renderer::addons::editor
