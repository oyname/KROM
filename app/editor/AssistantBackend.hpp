#pragma once
// =============================================================================
// KROM Engine - app/editor/AssistantBackend.hpp
// What the assistant window needs from a backend: take a stream-json user
// line, hand back stream-json output lines. Claude Code (AssistantProcess) and
// the OpenAI-compatible agent (engine_ai_agent) both fit behind it.
// =============================================================================
#include <string>
#include <vector>

namespace engine::app {

class IAssistantBackend
{
public:
    virtual ~IAssistantBackend() = default;
    // One stream-json user message ({"type":"user","message":{...}}).
    virtual bool WriteLine(const std::string& line) = 0;
    [[nodiscard]] virtual bool IsRunning() const = 0;
    [[nodiscard]] virtual std::vector<std::string> TakeLines() = 0;
    [[nodiscard]] virtual std::string StderrTail() const = 0;
};

} // namespace engine::app
