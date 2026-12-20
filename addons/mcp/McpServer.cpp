// =============================================================================
// KROM Engine - addons/mcp/McpServer.cpp
// =============================================================================
#include "addons/mcp/McpServer.hpp"

#include "core/Debug.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#else
#include <arpa/inet.h>
#include <cerrno>
#include <fcntl.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>
#endif

namespace engine::mcp {

using serialization::JsonParser;
using serialization::JsonType;
using serialization::JsonValue;

namespace {

constexpr const char* kDefaultProtocolVersion = "2025-06-18";
constexpr size_t kMaxHeaderBytes = 64u * 1024u;
constexpr size_t kMaxBodyBytes = 4u * 1024u * 1024u;

std::string RpcError(const std::string& idJson, int code, const std::string& message)
{
    return "{\"jsonrpc\":\"2.0\",\"id\":" + idJson + ",\"error\":{\"code\":" + std::to_string(code) +
           ",\"message\":" + JsonQuote(message) + "}}";
}

std::string RpcResult(const std::string& idJson, const std::string& resultJson)
{
    return "{\"jsonrpc\":\"2.0\",\"id\":" + idJson + ",\"result\":" + resultJson + "}";
}

std::string ToolResultJson(const McpToolResult& result)
{
    std::string content = "[";
    bool first = true;
    if (!result.text.empty() || result.imagePngBase64.empty())
    {
        content += "{\"type\":\"text\",\"text\":" + JsonQuote(result.text) + "}";
        first = false;
    }
    if (!result.imagePngBase64.empty())
    {
        if (!first) content += ",";
        content += "{\"type\":\"image\",\"mimeType\":\"image/png\",\"data\":\"" + result.imagePngBase64 + "\"}";
    }
    content += "]";
    return "{\"content\":" + content + ",\"isError\":" + (result.isError ? "true" : "false") + "}";
}

std::string LowerAscii(std::string text)
{
    for (char& c : text)
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    return text;
}

bool IsLocalOrigin(const std::string& origin)
{
    const std::string lower = LowerAscii(origin);
    for (const char* allowed : {"http://localhost", "https://localhost", "http://127.0.0.1",
                                "https://127.0.0.1", "http://[::1]", "https://[::1]"})
    {
        const size_t n = std::strlen(allowed);
        if (lower.compare(0, n, allowed) == 0 && (lower.size() == n || lower[n] == ':' || lower[n] == '/'))
            return true;
    }
    return false;
}

} // namespace

// -----------------------------------------------------------------------------
// JSON helpers
// -----------------------------------------------------------------------------
std::string JsonQuote(const std::string& text)
{
    std::string out;
    out.reserve(text.size() + 2u);
    out += '"';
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
            case '\b': out += "\\b"; break;
            case '\f': out += "\\f"; break;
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
    out += '"';
    return out;
}

std::string JsonDump(const JsonValue& value)
{
    switch (value.type)
    {
        case JsonType::Null:   return "null";
        case JsonType::Bool:   return value.boolVal ? "true" : "false";
        case JsonType::Number:
        {
            if (!std::isfinite(value.numVal)) return "null";
            char buf[64];
            if (value.numVal == std::floor(value.numVal) && std::abs(value.numVal) < 9.0e15)
                std::snprintf(buf, sizeof(buf), "%.0f", value.numVal);
            else
                std::snprintf(buf, sizeof(buf), "%.9g", value.numVal);
            return buf;
        }
        case JsonType::String: return JsonQuote(value.strVal);
        case JsonType::Array:
        {
            std::string out = "[";
            for (size_t i = 0; i < value.arrayVal.size(); ++i)
            {
                if (i) out += ',';
                out += JsonDump(value.arrayVal[i]);
            }
            return out + "]";
        }
        case JsonType::Object:
        {
            std::string out = "{";
            for (size_t i = 0; i < value.objectVal.size(); ++i)
            {
                if (i) out += ',';
                out += JsonQuote(value.objectVal[i].first) + ":" + JsonDump(value.objectVal[i].second);
            }
            return out + "}";
        }
    }
    return "null";
}

// -----------------------------------------------------------------------------
// McpCall
// -----------------------------------------------------------------------------
void McpCall::Finish(McpToolResult result)
{
    {
        std::lock_guard lock(m_mutex);
        if (m_done) return;
        m_result = std::move(result);
        m_done = true;
    }
    m_cv.notify_all();
}

std::string McpCall::ArgString(const char* key, const std::string& fallback) const
{
    const auto* value = m_args.Get(key);
    return value && value->IsString() ? value->AsString() : fallback;
}

double McpCall::ArgNumber(const char* key, double fallback) const
{
    const auto* value = m_args.Get(key);
    return value && value->IsNumber() && std::isfinite(value->numVal) ? value->numVal : fallback;
}

bool McpCall::ArgBool(const char* key, bool fallback) const
{
    const auto* value = m_args.Get(key);
    return value && value->IsBool() ? value->AsBool() : fallback;
}

// -----------------------------------------------------------------------------
// McpServer
// -----------------------------------------------------------------------------
McpServer::McpServer(std::string serverName, std::string serverVersion)
    : m_name(std::move(serverName)), m_version(std::move(serverVersion))
{
}

McpServer::~McpServer()
{
    Stop();
}

void McpServer::AddTool(McpTool tool)
{
    if (m_running.load())
    {
        Debug::LogError("McpServer.cpp: AddTool after Start ignored (%s)", tool.name.c_str());
        return;
    }
    m_tools.push_back(std::move(tool));
}

std::string McpServer::ToolsListJson() const
{
    std::string out = "{\"tools\":[";
    for (size_t i = 0; i < m_tools.size(); ++i)
    {
        const auto& tool = m_tools[i];
        if (i) out += ',';
        out += "{\"name\":" + JsonQuote(tool.name) + ",\"description\":" + JsonQuote(tool.description) +
               ",\"inputSchema\":" + (tool.inputSchemaJson.empty() ? std::string("{\"type\":\"object\"}") : tool.inputSchemaJson) + "}";
    }
    return out + "]}";
}

std::string McpServer::HandleMessage(const std::string& body, const std::atomic<bool>* cancel)
{
    std::string error;
    const JsonValue message = JsonParser::Parse(body, error);
    if (!error.empty())
        return RpcError("null", -32700, "parse error: " + error);
    if (!message.IsObject())
        return RpcError("null", -32600, "expected a single JSON-RPC request object");

    const JsonValue* id = message.Get("id");
    const JsonValue* method = message.Get("method");
    if (!method || !method->IsString())
    {
        // A response from the client (we never send requests) or garbage.
        return id && !id->IsNull() ? RpcError(JsonDump(*id), -32600, "missing method") : std::string{};
    }
    if (!id || id->IsNull())
        return {}; // notification, e.g. notifications/initialized

    const std::string idJson = JsonDump(*id);
    const JsonValue* params = message.Get("params");
    const std::string& name = method->AsString();

    if (name == "initialize")
    {
        std::string version = kDefaultProtocolVersion;
        if (params)
            if (const auto* requested = params->Get("protocolVersion"); requested && requested->IsString() &&
                (requested->AsString() == "2025-06-18" || requested->AsString() == "2025-03-26"))
                version = requested->AsString();
        return RpcResult(idJson,
            "{\"protocolVersion\":" + JsonQuote(version) +
            ",\"capabilities\":{\"tools\":{\"listChanged\":false}}"
            ",\"serverInfo\":{\"name\":" + JsonQuote(m_name) + ",\"version\":" + JsonQuote(m_version) + "}"
            ",\"instructions\":" + JsonQuote(
                "Live view into a running KROM editor. Tools read the open scene, the editor camera, "
                "the console log, frame timings and screenshots of the scene view; view tools move the "
                "editor camera or switch debug views. When the user allows scene changes, entity_create, "
                "entity_set, entity_set_parent and entity_delete change the open scene and controller_edit the open "
                "animation controller, each change one undo step. No tool saves scenes; files are "
                "written only by script_create, controller_edit's 'save' and model_clips' 'set'/'replace'.") + "}");
    }
    if (name == "ping")
        return RpcResult(idJson, "{}");
    if (name == "tools/list")
        return RpcResult(idJson, ToolsListJson());
    if (name == "tools/call")
        return HandleToolsCall(params ? *params : JsonValue::Null(), idJson, cancel);
    return RpcError(idJson, -32601, "method not found: " + name);
}

std::string McpServer::HandleToolsCall(const JsonValue& params, const std::string& idJson,
                                       const std::atomic<bool>* cancel)
{
    const auto* nameValue = params.Get("name");
    if (!nameValue || !nameValue->IsString())
        return RpcError(idJson, -32602, "tools/call needs a tool name");
    const auto it = std::find_if(m_tools.begin(), m_tools.end(),
                                 [&](const McpTool& tool) { return tool.name == nameValue->AsString(); });
    if (it == m_tools.end())
        return RpcError(idJson, -32602, "unknown tool: " + nameValue->AsString());

    JsonValue args;
    args.type = JsonType::Object;
    if (const auto* given = params.Get("arguments"); given && given->IsObject())
        args = *given;

    auto call = std::make_shared<McpCall>(std::move(args));
    {
        std::lock_guard lock(m_queueMutex);
        if (m_stopping.load())
            return RpcResult(idJson, ToolResultJson({true, "editor MCP server is shutting down", {}}));
        m_queue.push_back({call, &*it});
    }

    McpToolResult result;
    {
        std::unique_lock lock(call->m_mutex);
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(m_callTimeoutMs);
        bool done = false, cancelled = false;
        while (!done)
        {
            // Short slices so a cancel is noticed quickly.
            done = call->m_cv.wait_for(lock, std::chrono::milliseconds(50), [&] { return call->m_done; });
            if (done) break;
            if (cancel && cancel->load()) { cancelled = true; break; }
            if (std::chrono::steady_clock::now() >= deadline) break;
        }
        if (done)
            result = call->m_result;
        else
        {
            call->m_abandoned = true;
            result = {true, cancelled ? std::string("cancelled")
                                      : std::string("timed out waiting for the editor (is it loading a scene or blocked by a dialog?)"), {}};
        }
    }
    return RpcResult(idJson, ToolResultJson(result));
}

void McpServer::Pump(uint32_t maxNewCalls)
{
    {
        std::lock_guard lock(m_queueMutex);
        while (maxNewCalls > 0u && !m_queue.empty())
        {
            m_active.push_back(std::move(m_queue.front()));
            m_queue.pop_front();
            --maxNewCalls;
        }
    }
    for (size_t i = 0; i < m_active.size();)
    {
        auto& entry = m_active[i];
        bool finished = false;
        {
            std::lock_guard lock(entry.call->m_mutex);
            finished = entry.call->m_done || entry.call->m_abandoned;
        }
        if (!finished)
        {
            bool handlerDone = false;
            try
            {
                handlerDone = entry.tool->handler(*entry.call);
            }
            catch (const std::exception& e)
            {
                entry.call->Fail(std::string("tool failed: ") + e.what());
                handlerDone = true;
            }
            if (handlerDone)
                entry.call->Finish({true, "tool ended without a result", {}}); // no-op when finished
            else
                ++entry.call->m_framesWaited;
            std::lock_guard lock(entry.call->m_mutex);
            finished = entry.call->m_done || entry.call->m_abandoned;
        }
        if (finished)
        {
            m_active.erase(m_active.begin() + static_cast<std::ptrdiff_t>(i));
            continue;
        }
        ++i;
    }
}

// Sockets: the HTTP code below is shared; only this thin layer differs
// between Winsock and POSIX (Linux).
namespace {

#ifdef _WIN32

using NativeSocket = SOCKET;
using SocketLength = int;
constexpr NativeSocket kInvalidSocket = INVALID_SOCKET;
constexpr int kShutdownSend = SD_SEND;
constexpr int kShutdownBoth = SD_BOTH;

bool NetStartup()
{
    WSADATA wsa{};
    return WSAStartup(MAKEWORD(2, 2), &wsa) == 0;
}

void NetCleanup() { WSACleanup(); }

void CloseNativeSocket(NativeSocket socket) { closesocket(socket); }

NativeSocket OpenListenSocket()
{
    const NativeSocket listenSocket = ::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (listenSocket != kInvalidSocket)
    {
        // Refuse a second editor on the same port instead of sharing it.
        BOOL exclusive = TRUE;
        setsockopt(listenSocket, SOL_SOCKET, SO_EXCLUSIVEADDRUSE, reinterpret_cast<const char*>(&exclusive),
                   sizeof(exclusive));
    }
    return listenSocket;
}

NativeSocket AcceptClient(NativeSocket listenSocket) { return accept(listenSocket, nullptr, nullptr); }

// True when the socket has something to read (a connection to accept).
bool WaitReadable(NativeSocket socket, int timeoutMs)
{
    fd_set readSet;
    FD_ZERO(&readSet);
    FD_SET(socket, &readSet);
    timeval timeout{0, timeoutMs * 1000};
    return select(0, &readSet, nullptr, nullptr, &timeout) > 0;
}

void SetReceiveTimeout(NativeSocket socket, uint32_t timeoutMs)
{
    DWORD receiveTimeout = timeoutMs;
    setsockopt(socket, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&receiveTimeout),
               sizeof(receiveTimeout));
}

long SendSome(NativeSocket socket, const char* data, size_t size)
{
    return send(socket, data, static_cast<int>(size), 0);
}

long ReceiveSome(NativeSocket socket, char* buffer, size_t size)
{
    return recv(socket, buffer, static_cast<int>(size), 0);
}

#else // POSIX

using NativeSocket = int;
using SocketLength = socklen_t;
constexpr NativeSocket kInvalidSocket = -1;
constexpr int kShutdownSend = SHUT_WR;
constexpr int kShutdownBoth = SHUT_RDWR;

bool NetStartup() { return true; }
void NetCleanup() {}

void CloseNativeSocket(NativeSocket socket) { ::close(socket); }

NativeSocket OpenListenSocket()
{
    // CLOEXEC: processes the editor starts (script builds, the code editor)
    // must not inherit the socket, or they would keep the port after the
    // editor quit.
    const NativeSocket listenSocket = ::socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, IPPROTO_TCP);
    if (listenSocket != kInvalidSocket)
    {
        // Lets a restarted editor take the port while connections of the last
        // run still linger in TIME_WAIT. Linux still refuses a second socket
        // listening on the same port, so a second editor fails as on Windows.
        int reuse = 1;
        setsockopt(listenSocket, SOL_SOCKET, SO_REUSEADDR, &reuse, sizeof(reuse));
    }
    return listenSocket;
}

NativeSocket AcceptClient(NativeSocket listenSocket)
{
#ifdef __linux__
    return accept4(listenSocket, nullptr, nullptr, SOCK_CLOEXEC);
#else
    const NativeSocket client = accept(listenSocket, nullptr, nullptr);
    if (client != kInvalidSocket)
        fcntl(client, F_SETFD, FD_CLOEXEC);
    return client;
#endif
}

// poll instead of select: select cannot watch descriptors at or above
// FD_SETSIZE, which an editor with many open files can reach.
bool WaitReadable(NativeSocket socket, int timeoutMs)
{
    pollfd entry{};
    entry.fd = socket;
    entry.events = POLLIN;
    return poll(&entry, 1, timeoutMs) > 0 && (entry.revents & POLLIN) != 0;
}

void SetReceiveTimeout(NativeSocket socket, uint32_t timeoutMs)
{
    timeval timeout{};
    timeout.tv_sec = static_cast<time_t>(timeoutMs / 1000u);
    timeout.tv_usec = static_cast<suseconds_t>((timeoutMs % 1000u) * 1000u);
    setsockopt(socket, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout));
}

long SendSome(NativeSocket socket, const char* data, size_t size)
{
    // MSG_NOSIGNAL: a client that hung up must not end the editor with SIGPIPE.
    for (;;)
    {
        const ssize_t n = send(socket, data, size, MSG_NOSIGNAL);
        if (n < 0 && errno == EINTR)
            continue;
        return static_cast<long>(n);
    }
}

long ReceiveSome(NativeSocket socket, char* buffer, size_t size)
{
    for (;;)
    {
        const ssize_t n = recv(socket, buffer, size, 0);
        if (n < 0 && errno == EINTR)
            continue;
        return static_cast<long>(n);
    }
}

#endif

bool SendAll(NativeSocket socket, const std::string& data)
{
    size_t sent = 0u;
    while (sent < data.size())
    {
        const long n = SendSome(socket, data.data() + sent, std::min<size_t>(data.size() - sent, 1u << 20));
        if (n <= 0) return false;
        sent += static_cast<size_t>(n);
    }
    return true;
}

void SendHttp(NativeSocket socket, int status, const char* reason, const std::string& body,
              const char* contentType = "application/json", const char* extraHeaders = "")
{
    std::string response = "HTTP/1.1 " + std::to_string(status) + " " + reason + "\r\n";
    if (!body.empty())
        response += std::string("Content-Type: ") + contentType + "\r\n";
    response += "Content-Length: " + std::to_string(body.size()) + "\r\nConnection: close\r\n";
    response += extraHeaders;
    response += "\r\n";
    response += body;
    SendAll(socket, response);
}

} // namespace

bool McpServer::Start(uint16_t port, std::string& outError)
{
    if (m_running.load())
        return true;
    if (!NetStartup())
    {
        outError = "WSAStartup failed";
        return false;
    }
    const NativeSocket listenSocket = OpenListenSocket();
    if (listenSocket == kInvalidSocket)
    {
        outError = "socket() failed";
        NetCleanup();
        return false;
    }
    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_port = htons(port);
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (bind(listenSocket, reinterpret_cast<const sockaddr*>(&address), sizeof(address)) != 0 ||
        listen(listenSocket, 8) != 0)
    {
        outError = "port " + std::to_string(port) + " is not available (another editor running?)";
        CloseNativeSocket(listenSocket);
        NetCleanup();
        return false;
    }
    // Port 0 picks a free port (tests); report the one actually bound.
    sockaddr_in bound{};
    SocketLength boundSize = sizeof(bound);
    if (getsockname(listenSocket, reinterpret_cast<sockaddr*>(&bound), &boundSize) == 0)
        port = ntohs(bound.sin_port);
    m_listenSocket = static_cast<uintptr_t>(listenSocket);
    m_port = port;
    m_stopping = false;
    m_running = true;
    m_acceptThread = std::thread([this] { AcceptLoop(); });
    Debug::Log("McpServer.cpp: listening on http://127.0.0.1:%u/mcp", static_cast<unsigned>(port));
    return true;
}

void McpServer::Stop()
{
    if (!m_running.load())
        return;
    {
        std::lock_guard lock(m_queueMutex);
        m_stopping = true;
        for (auto& entry : m_queue)
            entry.call->Fail("editor MCP server stopped");
        m_queue.clear();
        // Wakes connection threads blocked in recv(); they close their sockets.
        for (const uintptr_t open : m_openSockets)
            shutdown(static_cast<NativeSocket>(open), kShutdownBoth);
    }
    for (auto& entry : m_active)
        entry.call->Fail("editor MCP server stopped");
    m_active.clear();

    // The accept loop sees m_stopping within its 200 ms wait. Close the
    // listening socket only after it ended, so it never waits on a closed
    // (and possibly reused) descriptor.
    if (m_acceptThread.joinable())
        m_acceptThread.join();
    CloseNativeSocket(static_cast<NativeSocket>(m_listenSocket));
    m_listenSocket = ~uintptr_t(0);

    // Connection threads finish quickly once their calls failed.
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
    while (m_activeConnections.load() > 0u && std::chrono::steady_clock::now() < deadline)
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    if (m_activeConnections.load() == 0u)
        NetCleanup();
    m_running = false;
    Debug::Log("McpServer.cpp: stopped");
}

void McpServer::AcceptLoop()
{
    const NativeSocket listenSocket = static_cast<NativeSocket>(m_listenSocket);
    while (!m_stopping.load())
    {
        const bool ready = WaitReadable(listenSocket, 200);
        if (m_stopping.load())
            break;
        if (!ready)
            continue;
        const NativeSocket client = AcceptClient(listenSocket);
        if (client == kInvalidSocket)
            continue;
        ++m_activeConnections;
        {
            std::lock_guard lock(m_queueMutex);
            m_openSockets.push_back(static_cast<uintptr_t>(client));
        }
        std::thread([this, client] {
            HandleConnection(static_cast<uintptr_t>(client));
            {
                std::lock_guard lock(m_queueMutex);
                std::erase(m_openSockets, static_cast<uintptr_t>(client));
            }
            CloseNativeSocket(client);
            --m_activeConnections;
        }).detach();
    }
}

void McpServer::HandleConnection(uintptr_t socketValue)
{
    const NativeSocket socket = static_cast<NativeSocket>(socketValue);
    SetReceiveTimeout(socket, 10000u);

    std::string data;
    size_t headerEnd = std::string::npos;
    char buffer[16384];
    while (headerEnd == std::string::npos)
    {
        const long n = ReceiveSome(socket, buffer, sizeof(buffer));
        if (n <= 0 || data.size() > kMaxHeaderBytes)
            return;
        data.append(buffer, static_cast<size_t>(n));
        headerEnd = data.find("\r\n\r\n");
    }

    // Request line and headers.
    const std::string head = data.substr(0, headerEnd);
    const size_t lineEnd = head.find("\r\n");
    const std::string requestLine = head.substr(0, lineEnd);
    const size_t sp1 = requestLine.find(' ');
    const size_t sp2 = requestLine.find(' ', sp1 == std::string::npos ? 0 : sp1 + 1);
    if (sp1 == std::string::npos || sp2 == std::string::npos)
    {
        SendHttp(socket, 400, "Bad Request", {});
        return;
    }
    const std::string verb = requestLine.substr(0, sp1);
    std::string path = requestLine.substr(sp1 + 1, sp2 - sp1 - 1);
    if (const size_t q = path.find('?'); q != std::string::npos)
        path.resize(q);

    size_t contentLength = 0u;
    std::string origin;
    size_t pos = lineEnd == std::string::npos ? head.size() : lineEnd + 2u;
    while (pos < head.size())
    {
        size_t end = head.find("\r\n", pos);
        if (end == std::string::npos) end = head.size();
        const std::string line = head.substr(pos, end - pos);
        pos = end + 2u;
        const size_t colon = line.find(':');
        if (colon == std::string::npos) continue;
        const std::string key = LowerAscii(line.substr(0, colon));
        std::string value = line.substr(colon + 1);
        value.erase(0, value.find_first_not_of(" \t"));
        if (key == "content-length")
            contentLength = static_cast<size_t>(std::strtoull(value.c_str(), nullptr, 10));
        else if (key == "origin")
            origin = value;
    }

    if (!origin.empty() && !IsLocalOrigin(origin))
    {
        SendHttp(socket, 403, "Forbidden", {});
        return;
    }
    if (path != "/mcp" && path != "/mcp/")
    {
        SendHttp(socket, 404, "Not Found", {});
        return;
    }
    if (verb != "POST")
    {
        SendHttp(socket, 405, "Method Not Allowed", {}, "application/json", "Allow: POST\r\n");
        return;
    }
    if (contentLength > kMaxBodyBytes)
    {
        SendHttp(socket, 413, "Payload Too Large", {});
        return;
    }

    std::string body = data.substr(headerEnd + 4u);
    while (body.size() < contentLength)
    {
        const long n = ReceiveSome(socket, buffer, sizeof(buffer));
        if (n <= 0)
            return;
        body.append(buffer, static_cast<size_t>(n));
    }
    body.resize(contentLength);

    const std::string response = HandleMessage(body);
    if (response.empty())
        SendHttp(socket, 202, "Accepted", {});
    else
        SendHttp(socket, 200, "OK", response);
    shutdown(socket, kShutdownSend);
}

} // namespace engine::mcp
