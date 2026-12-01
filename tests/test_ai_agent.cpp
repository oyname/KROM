// =============================================================================
// KROM Engine - tests/test_ai_agent.cpp
// OpenAI-compatible assistant backend: MCP tool conversion, and one message
// end to end against a small fake chat-completions server on loopback
// (tool call -> tool result -> final text), including the file tools.
// =============================================================================
#include "TestFramework.hpp"

#include "addons/ai_agent/OpenAiAgent.hpp"
#include "serialization/SceneSerializer.hpp"

#include <atomic>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <string>
#include <thread>
#include <vector>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#endif

using namespace engine;
using namespace engine::ai;

namespace {

const char* kToolsList =
    R"({"jsonrpc":"2.0","id":1,"result":{"tools":[{"name":"echo","description":"Echo","inputSchema":{"type":"object","properties":{"text":{"type":"string"}}}}]}})";

void TestToolConversion(test::TestContext& ctx)
{
    std::vector<std::string> names;
    const std::string tools = "[" + OpenAiAgent::McpToolsToOpenAi(kToolsList, names) + "]";
    CHECK_EQ(ctx, names.size(), size_t(1));
    std::string error;
    const auto parsed = serialization::JsonParser::Parse(tools, error);
    CHECK(ctx, error.empty() && parsed.IsArray() && parsed.arrayVal.size() == 1u);
    const auto* function = parsed.At(0).Get("function");
    CHECK(ctx, function && function->Get("name")->AsString() == "echo");
    CHECK(ctx, function && function->Get("parameters") && function->Get("parameters")->IsObject());
    CHECK(ctx, OpenAiAgent::McpToolsToOpenAi("not json", names).empty() && names.empty());
}

#ifdef _WIN32
// Answers chat-completion requests in order with the given bodies.
struct FakeChatServer
{
    SOCKET listener = INVALID_SOCKET;
    uint16_t port = 0;
    std::vector<std::string> answers;
    std::vector<std::string> requests;
    std::thread thread;

    explicit FakeChatServer(std::vector<std::string> bodies) : answers(std::move(bodies))
    {
        WSADATA wsa{};
        WSAStartup(MAKEWORD(2, 2), &wsa);
        listener = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
        sockaddr_in address{};
        address.sin_family = AF_INET;
        address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        bind(listener, reinterpret_cast<const sockaddr*>(&address), sizeof(address));
        int size = sizeof(address);
        getsockname(listener, reinterpret_cast<sockaddr*>(&address), &size);
        port = ntohs(address.sin_port);
        listen(listener, 4);
        thread = std::thread([this] {
            for (const auto& answer : answers)
            {
                const SOCKET client = accept(listener, nullptr, nullptr);
                if (client == INVALID_SOCKET) return;
                std::string data;
                char buffer[8192];
                size_t headerEnd = std::string::npos, length = 0;
                while (true)
                {
                    const int n = recv(client, buffer, sizeof(buffer), 0);
                    if (n <= 0) break;
                    data.append(buffer, static_cast<size_t>(n));
                    if (headerEnd == std::string::npos && (headerEnd = data.find("\r\n\r\n")) != std::string::npos)
                    {
                        const size_t at = data.find("Content-Length: ");
                        length = at == std::string::npos ? 0 : std::strtoul(data.c_str() + at + 16, nullptr, 10);
                    }
                    if (headerEnd != std::string::npos && data.size() >= headerEnd + 4 + length) break;
                }
                requests.push_back(headerEnd == std::string::npos ? std::string{} : data.substr(headerEnd + 4));
                const std::string response = "HTTP/1.1 200 OK\r\nContent-Type: application/json\r\nContent-Length: " +
                                             std::to_string(answer.size()) + "\r\nConnection: close\r\n\r\n" + answer;
                send(client, response.data(), static_cast<int>(response.size()), 0);
                shutdown(client, SD_SEND);
                closesocket(client);
            }
        });
    }
    ~FakeChatServer()
    {
        closesocket(listener);
        if (thread.joinable()) thread.join();
        WSACleanup();
    }
};

void TestEndToEnd(test::TestContext& ctx)
{
    const auto project = std::filesystem::temp_directory_path() / "krom_ai_agent_test";
    std::error_code error;
    std::filesystem::remove_all(project, error);
    std::filesystem::create_directories(project / "Assets" / "Scripts", error);
    std::ofstream(project / "Assets" / "Scripts" / "Hello.hpp") << "// hello";

    FakeChatServer server({
        R"({"choices":[{"message":{"role":"assistant","content":"Ich schaue nach.","tool_calls":[)"
        R"({"id":"c1","type":"function","function":{"name":"echo","arguments":"{\"text\":\"hi\"}"}},)"
        R"({"id":"c2","type":"function","function":{"name":"file_read","arguments":"{\"path\":\"Assets/Scripts/Hello.hpp\"}"}},)"
        R"({"id":"c3","type":"function","function":{"name":"file_write","arguments":"{\"path\":\"../evil.txt\",\"content\":\"x\"}"}}]}}]})",
        R"({"choices":[{"message":{"role":"assistant","content":"Fertig: hi"}}]})"});

    AgentConfig config;
    config.baseUrl = "http://127.0.0.1:" + std::to_string(server.port) + "/v1/";
    config.model = "test-model";
    config.systemPrompt = "You are a test.";
    config.projectRoot = project;
    config.writeRoot = project / "Assets";
    std::vector<std::string> calls;
    OpenAiAgent agent(config, [&](const std::string& request, const std::atomic<bool>&) {
        calls.push_back(request);
        if (request.find("tools/list") != std::string::npos)
            return std::string(kToolsList);
        return std::string(R"({"jsonrpc":"2.0","id":2,"result":{"content":[{"type":"text","text":"echo:hi"}],"isError":false}})");
    });

    CHECK(ctx, agent.Send("Hallo"));
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(20);
    while (agent.Busy() && std::chrono::steady_clock::now() < deadline)
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    CHECK(ctx, !agent.Busy());
    std::string all;
    for (const auto& line : agent.TakeLines()) all += line + "\n";

    CHECK(ctx, all.find("\"status\":\"connected\"") != std::string::npos);
    CHECK(ctx, all.find("mcp__krom-editor__echo") != std::string::npos);  // MCP tools keep the editor prefix
    CHECK(ctx, all.find("\"name\":\"file_read\"") != std::string::npos);
    CHECK(ctx, all.find("Ich schaue nach.") != std::string::npos);
    CHECK(ctx, all.find("\"tool_use_id\":\"c3\",\"is_error\":true") != std::string::npos); // write outside Assets refused
    CHECK(ctx, all.find("\"is_error\":false,\"result\":\"Fertig: hi\"") != std::string::npos);
    CHECK(ctx, !std::filesystem::exists(project / "evil.txt") && !std::filesystem::exists(project.parent_path() / "evil.txt"));

    CHECK_EQ(ctx, server.requests.size(), size_t(2));
    if (server.requests.size() == 2u)
    {
        const std::string& second = server.requests[1];
        CHECK(ctx, second.find("\"model\":\"test-model\"") != std::string::npos);
        CHECK(ctx, second.find("\"role\":\"tool\",\"tool_call_id\":\"c1\",\"content\":\"echo:hi\"") != std::string::npos);
        CHECK(ctx, second.find("// hello") != std::string::npos);          // file_read result went back
        CHECK(ctx, second.find("\"tool_calls\"") != std::string::npos);    // assistant message kept as sent
    }
    CHECK(ctx, calls.size() == 2u && calls[1].find("\"name\":\"echo\"") != std::string::npos);
    std::filesystem::remove_all(project, error);
}

void TestConnectionError(test::TestContext& ctx)
{
    AgentConfig config;
    config.baseUrl = "http://127.0.0.1:1/v1"; // nothing listens there
    config.model = "m";
    config.timeoutMs = 3000;
    OpenAiAgent agent(config, {});
    CHECK(ctx, agent.Send("x"));
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
    while (agent.Busy() && std::chrono::steady_clock::now() < deadline)
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    std::string all;
    for (const auto& line : agent.TakeLines()) all += line;
    CHECK(ctx, all.find("\"status\":\"failed\"") != std::string::npos);
    CHECK(ctx, all.find("\"is_error\":true") != std::string::npos);
}
#endif

} // namespace

int RunAiAgentTests()
{
    test::TestSuite suite("Assistant OpenAI backend");
    suite.Add("MCP tools to OpenAI functions", TestToolConversion);
#ifdef _WIN32
    suite.Add("One message end to end (fake server)", TestEndToEnd);
    suite.Add("Connection error ends the message", TestConnectionError);
#endif
    return suite.Run();
}
