#pragma once
// =============================================================================
// KROM Engine - addons/ai_agent/OpenAiAgent.hpp
//
// Assistant backend for any server with the OpenAI chat completions API and
// function calling: OpenAI, Ollama, LM Studio, llama.cpp and others.
//
// The agent knows neither the editor nor MCP. Its tools come from a JSON-RPC
// callback (tools/list, tools/call), and it adds three file tools limited to
// the project folder. One user message runs on a worker thread: ask the model,
// run the tools it calls, feed the results back, until it answers in text.
// Progress is reported as lines in Claude Code's stream-json format, so a host
// can show either backend with the same parser.
// =============================================================================
#include "addons/ai_agent/HttpClient.hpp"

#include <atomic>
#include <cstdint>
#include <deque>
#include <filesystem>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace engine::ai {

struct AgentConfig
{
    std::string baseUrl;          // e.g. https://api.openai.com/v1 or http://localhost:11434/v1
    std::string model;
    std::string apiKey;           // empty: no Authorization header (local servers)
    std::string systemPrompt;
    // File tools work only below this folder; writes only below writeRoot.
    std::filesystem::path projectRoot;
    std::filesystem::path writeRoot;
    bool        sendImages = true; // screenshots go to the model as images (vision models)
    uint32_t    maxSteps = 40;     // model calls per user message
    uint32_t    timeoutMs = 300000;
};

// Sends one JSON-RPC request (MCP tools/list or tools/call) and returns the
// response. Must return early when cancel becomes true.
using ToolRpc = std::function<std::string(const std::string& request, const std::atomic<bool>& cancel)>;

class OpenAiAgent
{
public:
    OpenAiAgent(AgentConfig config, ToolRpc tools);
    ~OpenAiAgent(); // cancels and waits for the worker
    OpenAiAgent(const OpenAiAgent&) = delete;
    OpenAiAgent& operator=(const OpenAiAgent&) = delete;

    // Starts answering one user message. false while a message is running.
    bool Send(const std::string& text);
    // Stops the running message; its partial conversation is dropped.
    void Cancel();
    [[nodiscard]] bool Busy() const { return m_busy.load(); }
    // stream-json lines since the last call (system init, assistant text,
    // tool_use, tool results, result).
    [[nodiscard]] std::vector<std::string> TakeLines();

    // Converts an MCP tools/list result to OpenAI "tools" (exposed for tests).
    [[nodiscard]] static std::string McpToolsToOpenAi(const std::string& toolsListResponse, std::vector<std::string>& outNames);

private:
    void RunTurn(std::string text);
    void Emit(std::string line);
    [[nodiscard]] std::string CallFileTool(const std::string& name, const std::string& argumentsJson, bool& isError) const;

    AgentConfig                 m_config;
    ToolRpc                     m_tools;
    std::thread                 m_worker;
    std::atomic<bool>           m_busy{false};
    std::atomic<bool>           m_cancel{false};
    HttpCancelToken*            m_http = nullptr; // token of the running request (worker owned)
    std::mutex                  m_httpMutex;
    std::mutex                  m_linesMutex;
    std::deque<std::string>     m_lines;
    // Conversation as JSON message objects; only the worker touches it while busy.
    std::vector<std::string>    m_messages;
    std::string                 m_toolsJson;      // OpenAI tools array, loaded on the first message
    std::vector<std::string>    m_mcpToolNames;
    bool                        m_toolsLoaded = false;
    bool                        m_initSent = false;
};

} // namespace engine::ai
