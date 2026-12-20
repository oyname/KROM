// =============================================================================
// KROM Engine - tests/test_mcp.cpp
// Editor MCP server: JSON-RPC handling, tool queue on the main thread,
// multi-frame tools, timeout, HTTP over loopback and PNG encoding.
// =============================================================================
#include "TestFramework.hpp"

#include "addons/mcp/McpImage.hpp"
#include "addons/mcp/McpServer.hpp"
#include "assets/ImageDecoder.hpp"
#include "serialization/SceneSerializer.hpp"

#include <atomic>
#include <chrono>
#include <cstring>
#include <string>
#include <thread>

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
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>
#endif

using namespace engine;
using namespace engine::mcp;

namespace {

serialization::JsonValue Parse(const std::string& json)
{
    std::string error;
    return serialization::JsonParser::Parse(json, error);
}

void AddTestTools(McpServer& server)
{
    server.AddTool({"echo", "Echoes the text argument.",
                    R"({"type":"object","properties":{"text":{"type":"string"}}})",
                    [](McpCall& call) {
                        call.Finish({false, "echo:" + call.ArgString("text"), {}});
                        return true;
                    }});
    server.AddTool({"wait_frames", "Finishes after n pumps.", {},
                    [](McpCall& call) {
                        if (call.FramesWaited() + 1u < static_cast<uint32_t>(call.ArgNumber("n", 3)))
                            return false;
                        call.Finish({false, std::to_string(call.FramesWaited() + 1u), {}});
                        return true;
                    }});
    server.AddTool({"never", "Never finishes.", {}, [](McpCall&) { return false; }});
}

// Runs Pump() on a helper thread, like the editor's main loop.
struct PumpThread
{
    McpServer&        server;
    std::atomic<bool> stop{false};
    std::thread       thread;
    explicit PumpThread(McpServer& s) : server(s)
    {
        thread = std::thread([this] {
            while (!stop.load())
            {
                server.Pump();
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
        });
    }
    ~PumpThread()
    {
        stop = true;
        thread.join();
    }
};

void TestProtocol(test::TestContext& ctx)
{
    McpServer server("krom-test", "1.0");
    AddTestTools(server);

    const auto init = Parse(server.HandleMessage(
        R"({"jsonrpc":"2.0","id":1,"method":"initialize","params":{"protocolVersion":"2025-03-26","capabilities":{},"clientInfo":{"name":"t","version":"0"}}})"));
    const auto* result = init.Get("result");
    CHECK(ctx, result != nullptr);
    CHECK(ctx, result && result->Get("protocolVersion") && result->Get("protocolVersion")->AsString() == "2025-03-26");
    CHECK(ctx, result && result->Get("capabilities") && result->Get("capabilities")->Get("tools"));
    CHECK(ctx, init.Get("id") && init.Get("id")->AsInt() == 1);

    CHECK(ctx, server.HandleMessage(R"({"jsonrpc":"2.0","method":"notifications/initialized"})").empty());

    const auto list = Parse(server.HandleMessage(R"({"jsonrpc":"2.0","id":"a","method":"tools/list"})"));
    const auto* tools = list.Get("result") ? list.Get("result")->Get("tools") : nullptr;
    CHECK(ctx, tools && tools->IsArray() && tools->arrayVal.size() == 3u);
    CHECK(ctx, tools && tools->At(0).Get("inputSchema") && tools->At(0).Get("inputSchema")->IsObject());
    CHECK(ctx, list.Get("id") && list.Get("id")->AsString() == "a");

    const auto unknown = Parse(server.HandleMessage(R"({"jsonrpc":"2.0","id":2,"method":"resources/list"})"));
    CHECK(ctx, unknown.Get("error") && unknown.Get("error")->Get("code")->AsInt() == -32601);

    const auto bad = Parse(server.HandleMessage("{not json"));
    CHECK(ctx, bad.Get("error") && bad.Get("error")->Get("code")->AsInt() == -32700);

    const auto unknownTool = Parse(server.HandleMessage(
        R"({"jsonrpc":"2.0","id":3,"method":"tools/call","params":{"name":"nope"}})"));
    CHECK(ctx, unknownTool.Get("error") && unknownTool.Get("error")->Get("code")->AsInt() == -32602);
}

void TestToolCalls(test::TestContext& ctx)
{
    McpServer server("krom-test", "1.0");
    AddTestTools(server);
    server.SetCallTimeoutMs(300u);
    PumpThread pump(server);

    const auto echo = Parse(server.HandleMessage(
        R"({"jsonrpc":"2.0","id":5,"method":"tools/call","params":{"name":"echo","arguments":{"text":"Grüße \"x\""}}})"));
    const auto* content = echo.Get("result") ? echo.Get("result")->Get("content") : nullptr;
    CHECK(ctx, content && content->IsArray() && content->arrayVal.size() == 1u);
    CHECK(ctx, content && content->At(0).Get("text")->AsString() == "echo:Grüße \"x\"");
    CHECK(ctx, echo.Get("result") && !echo.Get("result")->Get("isError")->AsBool());

    const auto waited = Parse(server.HandleMessage(
        R"({"jsonrpc":"2.0","id":6,"method":"tools/call","params":{"name":"wait_frames","arguments":{"n":4}}})"));
    const auto* waitedContent = waited.Get("result") ? waited.Get("result")->Get("content") : nullptr;
    CHECK(ctx, waitedContent && waitedContent->At(0).Get("text")->AsString() == "4");

    const auto timedOut = Parse(server.HandleMessage(
        R"({"jsonrpc":"2.0","id":7,"method":"tools/call","params":{"name":"never"}})"));
    CHECK(ctx, timedOut.Get("result") && timedOut.Get("result")->Get("isError")->AsBool());
}

void TestJsonDump(test::TestContext& ctx)
{
    const std::string json = R"({"a":[1,2.5,true,null,"x\ny"],"b":{"c":-3}})";
    CHECK_EQ(ctx, JsonDump(Parse(json)), json);
    CHECK_EQ(ctx, JsonQuote(std::string("\x01")), std::string("\"\\u0001\""));
}

void TestPng(test::TestContext& ctx)
{
    constexpr uint32_t w = 97u, h = 41u;
    std::vector<uint8_t> rgba(size_t(w) * h * 4u);
    for (uint32_t y = 0; y < h; ++y)
        for (uint32_t x = 0; x < w; ++x)
        {
            uint8_t* p = &rgba[(size_t(y) * w + x) * 4u];
            p[0] = static_cast<uint8_t>(x * 2u);
            p[1] = static_cast<uint8_t>(y * 5u);
            p[2] = static_cast<uint8_t>((x * 7u + y * 13u) & 0xFFu);
            p[3] = 255u;
        }
    const auto png = EncodePngRgb(rgba, w, h);
    assets::DecodedImage decoded;
    CHECK(ctx, assets::ImageDecoder::DecodeFromMemory(png.data(), png.size(), decoded));
    CHECK_EQ(ctx, decoded.width, w);
    CHECK_EQ(ctx, decoded.height, h);
    bool same = decoded.bytes.size() == rgba.size();
    for (size_t i = 0; same && i < rgba.size(); ++i)
        same = decoded.bytes[i] == rgba[i];
    CHECK(ctx, same);

    // Flat image: the matcher must compress it well.
    std::vector<uint8_t> flat(size_t(640) * 360u * 4u, 128u);
    const auto flatPng = EncodePngRgb(flat, 640u, 360u);
    CHECK(ctx, flatPng.size() < 640u * 360u * 3u / 20u);
    assets::DecodedImage flatDecoded;
    CHECK(ctx, assets::ImageDecoder::DecodeFromMemory(flatPng.data(), flatPng.size(), flatDecoded));

    std::vector<uint8_t> small;
    uint32_t sw = 0u, sh = 0u;
    DownscaleRgba(rgba, w, h, 40u, small, sw, sh);
    CHECK_EQ(ctx, sw, 40u);
    CHECK_EQ(ctx, sh, 17u);
    CHECK_EQ(ctx, small.size(), size_t(sw) * sh * 4u);

    CHECK_EQ(ctx, Base64Encode({'M', 'a', 'n'}), std::string("TWFu"));
    CHECK_EQ(ctx, Base64Encode({'M', 'a'}), std::string("TWE="));
    CHECK_EQ(ctx, Base64Encode({'M'}), std::string("TQ=="));
}

#ifdef _WIN32
using TestSocket = SOCKET;
void CloseTestSocket(TestSocket s) { closesocket(s); }
#else
using TestSocket = int;
void CloseTestSocket(TestSocket s) { close(s); }
#endif

std::string HttpRequest(uint16_t port, const std::string& request)
{
    const TestSocket s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_port = htons(port);
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    std::string response;
    if (connect(s, reinterpret_cast<const sockaddr*>(&address), sizeof(address)) == 0)
    {
        send(s, request.data(), static_cast<int>(request.size()), 0);
        char buffer[4096];
        long n = 0;
        while ((n = static_cast<long>(recv(s, buffer, sizeof(buffer), 0))) > 0)
            response.append(buffer, static_cast<size_t>(n));
    }
    CloseTestSocket(s);
    return response;
}

std::string Post(uint16_t port, const std::string& body, const std::string& extraHeaders = {})
{
    return HttpRequest(port, "POST /mcp HTTP/1.1\r\nHost: 127.0.0.1\r\nContent-Type: application/json\r\n"
                             "Accept: application/json, text/event-stream\r\n" + extraHeaders +
                             "Content-Length: " + std::to_string(body.size()) + "\r\n\r\n" + body);
}

void TestHttp(test::TestContext& ctx)
{
    McpServer server("krom-test", "1.0");
    AddTestTools(server);
    std::string error;
    CHECK(ctx, server.Start(0u, error));
    CHECK(ctx, server.Port() != 0u);
    {
        PumpThread pump(server);
        const std::string ok = Post(server.Port(),
            R"({"jsonrpc":"2.0","id":1,"method":"tools/call","params":{"name":"echo","arguments":{"text":"hi"}}})");
        CHECK(ctx, ok.rfind("HTTP/1.1 200", 0) == 0);
        CHECK(ctx, ok.find("echo:hi") != std::string::npos);

        const std::string note = Post(server.Port(), R"({"jsonrpc":"2.0","method":"notifications/initialized"})");
        CHECK(ctx, note.rfind("HTTP/1.1 202", 0) == 0);

        const std::string get = HttpRequest(server.Port(), "GET /mcp HTTP/1.1\r\nHost: 127.0.0.1\r\n\r\n");
        CHECK(ctx, get.rfind("HTTP/1.1 405", 0) == 0);

        const std::string foreign = Post(server.Port(), R"({"jsonrpc":"2.0","id":1,"method":"ping"})",
                                         "Origin: http://evil.example\r\n");
        CHECK(ctx, foreign.rfind("HTTP/1.1 403", 0) == 0);

        const std::string local = Post(server.Port(), R"({"jsonrpc":"2.0","id":1,"method":"ping"})",
                                       "Origin: http://localhost:3000\r\n");
        CHECK(ctx, local.rfind("HTTP/1.1 200", 0) == 0);
    }
    // A second server cannot take the same port.
    McpServer other("krom-test", "1.0");
    std::string otherError;
    CHECK(ctx, !other.Start(server.Port(), otherError));
    const uint16_t port = server.Port();
    server.Stop();
    CHECK(ctx, !server.IsRunning());

    // A restarted editor gets its port back although the connections above
    // may still linger in TIME_WAIT.
    McpServer restarted("krom-test", "1.0");
    AddTestTools(restarted);
    std::string restartError;
    CHECK(ctx, restarted.Start(port, restartError));
    if (restarted.IsRunning())
    {
        PumpThread pump(restarted);
        const std::string ping = Post(port, R"({"jsonrpc":"2.0","id":1,"method":"ping"})");
        CHECK(ctx, ping.rfind("HTTP/1.1 200", 0) == 0);
    }
    restarted.Stop();
}

} // namespace

int RunMcpTests()
{
    test::TestSuite suite("Editor MCP server");
    suite
        .Add("JSON-RPC protocol",               TestProtocol)
        .Add("Tool calls via the main thread",  TestToolCalls)
        .Add("JSON dump",                       TestJsonDump)
        .Add("PNG encoding",                    TestPng)
        .Add("HTTP on loopback",                TestHttp);
    return suite.Run();
}
