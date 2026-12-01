#pragma once
// =============================================================================
// KROM Engine - addons/mcp/McpServer.hpp
//
// Minimal Model Context Protocol server (Streamable HTTP transport, JSON
// responses only) for the editor. It listens on 127.0.0.1 only.
//
// Threads: a network thread accepts connections and answers the protocol
// requests (initialize, tools/list, ping) itself. tools/call is queued and
// executed by Pump() on the thread that owns the editor (the main thread); the
// network thread waits for the result. A tool may take several frames: its
// handler returns false until it has called McpCall::Finish.
// =============================================================================
#include "serialization/SceneSerializer.hpp"

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace engine::mcp {

struct McpToolResult
{
    bool        isError = false;
    std::string text;            // text content (often JSON)
    std::string imagePngBase64;  // optional image content (PNG, base64)
};

class McpCall
{
public:
    explicit McpCall(serialization::JsonValue args) : m_args(std::move(args)) {}

    [[nodiscard]] const serialization::JsonValue& Args() const noexcept { return m_args; }
    // Number of Pump() calls that already ran this call before the current one.
    [[nodiscard]] uint32_t FramesWaited() const noexcept { return m_framesWaited; }

    void Finish(McpToolResult result);
    void Fail(std::string message) { Finish({true, std::move(message), {}}); }

    // Tool-specific state for calls that span several frames.
    std::shared_ptr<void> state;

    // Helpers for arguments.
    [[nodiscard]] std::string ArgString(const char* key, const std::string& fallback = {}) const;
    [[nodiscard]] double      ArgNumber(const char* key, double fallback) const;
    [[nodiscard]] bool        ArgBool(const char* key, bool fallback) const;

private:
    friend class McpServer;
    serialization::JsonValue m_args;
    uint32_t                 m_framesWaited = 0u;
    bool                     m_done = false;
    bool                     m_abandoned = false;
    McpToolResult            m_result;
    std::mutex               m_mutex;
    std::condition_variable  m_cv;
};

// Returns true once the call is finished (Finish/Fail called).
using McpToolHandler = std::function<bool(McpCall&)>;

struct McpTool
{
    std::string    name;
    std::string    description;
    std::string    inputSchemaJson;   // JSON schema object as text
    McpToolHandler handler;
};

class McpServer
{
public:
    McpServer(std::string serverName, std::string serverVersion);
    ~McpServer();

    McpServer(const McpServer&) = delete;
    McpServer& operator=(const McpServer&) = delete;

    // Register tools before Start().
    void AddTool(McpTool tool);

    [[nodiscard]] bool Start(uint16_t port, std::string& outError);
    void Stop();
    [[nodiscard]] bool     IsRunning() const noexcept { return m_running.load(); }
    [[nodiscard]] uint16_t Port() const noexcept { return m_port; }

    // Main thread: runs queued and unfinished tool calls, at most maxNewCalls
    // newly queued ones per call.
    void Pump(uint32_t maxNewCalls = 4u);

    // Handles one JSON-RPC message (body of a POST). Returns the response body,
    // or an empty string for notifications (HTTP 202). Used by the network
    // thread and by tests; tools/call blocks until Pump() finished the call or
    // the timeout ran out. In-process clients (the assistant's OpenAI backend)
    // pass cancel to give up on a waiting call; the call is then abandoned.
    [[nodiscard]] std::string HandleMessage(const std::string& body, const std::atomic<bool>* cancel = nullptr);

    // Timeout for one tools/call in milliseconds.
    void SetCallTimeoutMs(uint32_t ms) noexcept { m_callTimeoutMs = ms; }

private:
    struct QueuedCall
    {
        std::shared_ptr<McpCall> call;
        const McpTool*           tool = nullptr;
    };

    void AcceptLoop();
    void HandleConnection(uintptr_t socket);
    [[nodiscard]] std::string HandleToolsCall(const serialization::JsonValue& params, const std::string& idJson,
                                              const std::atomic<bool>* cancel);
    [[nodiscard]] std::string ToolsListJson() const;

    std::string               m_name;
    std::string               m_version;
    std::vector<McpTool>      m_tools;
    std::atomic<bool>         m_running{false};
    std::atomic<bool>         m_stopping{false};
    std::atomic<uint32_t>     m_activeConnections{0u};
    uintptr_t                 m_listenSocket = ~uintptr_t(0);
    uint16_t                  m_port = 0u;
    uint32_t                  m_callTimeoutMs = 60000u;
    std::thread               m_acceptThread;

    std::mutex                m_queueMutex;
    std::deque<QueuedCall>    m_queue;     // waiting to start
    std::vector<uintptr_t>    m_openSockets; // guarded by m_queueMutex
    std::vector<QueuedCall>   m_active;    // started, need more frames (main thread only)
};

// JSON text helpers (UTF-8 in, UTF-8 out).
[[nodiscard]] std::string JsonQuote(const std::string& text);
// Serializes a parsed value back to compact JSON.
[[nodiscard]] std::string JsonDump(const serialization::JsonValue& value);

} // namespace engine::mcp
