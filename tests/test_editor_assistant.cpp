// =============================================================================
// KROM Engine - tests/test_editor_assistant.cpp
// Assistant window: parsing Claude Code's stream-json output into the chat,
// and \uXXXX escapes in the engine's JSON parser.
// =============================================================================
#include "TestFramework.hpp"

#include "addons/editor/EditorAssistant.hpp"
#include "serialization/SceneSerializer.hpp"

#include <string>

using namespace engine;
using namespace engine::renderer::addons::editor;

namespace {

// Recorded from claude.exe 2.1.330 without a login (compacted).
const char* kInit =
    R"({"type":"system","subtype":"init","session_id":"c551fedd-9411-4c50-9ce0-673851bbca85","mcp_servers":[],"tools":["Read"]})";
const char* kNotLoggedIn =
    R"({"type":"assistant","message":{"role":"assistant","content":[{"type":"text","text":"Not logged in · Please run /login"}]},"session_id":"c551fedd-9411-4c50-9ce0-673851bbca85"})";
const char* kNotLoggedInResult =
    R"({"type":"result","subtype":"success","is_error":true,"result":"Not logged in · Please run /login","session_id":"c551fedd-9411-4c50-9ce0-673851bbca85"})";

void TestRequestLine(test::TestContext& ctx)
{
    AssistantChatState chat;
    const std::string line = BeginAssistantRequest(chat, "Warum \"langsam\"?\nZeile 2");
    CHECK(ctx, chat.busy);
    CHECK_EQ(ctx, chat.messages.size(), size_t(1));
    CHECK(ctx, chat.messages[0].role == AssistantMessageRole::User);
    std::string error;
    const auto parsed = serialization::JsonParser::Parse(line, error);
    CHECK(ctx, error.empty());
    CHECK(ctx, parsed.Get("type") && parsed.Get("type")->AsString() == "user");
    const auto* message = parsed.Get("message");
    CHECK(ctx, message && message->Get("content") && message->Get("content")->AsString() == "Warum \"langsam\"?\nZeile 2");
    CHECK(ctx, line.find('\n') == std::string::npos);
}

void TestNotLoggedIn(test::TestContext& ctx)
{
    AssistantChatState chat;
    (void)BeginAssistantRequest(chat, "Hallo");
    CHECK(ctx, !ApplyAssistantLine(chat, kInit));
    CHECK_EQ(ctx, chat.sessionId, std::string("c551fedd-9411-4c50-9ce0-673851bbca85"));
    CHECK(ctx, ApplyAssistantLine(chat, kNotLoggedIn));
    CHECK(ctx, ApplyAssistantLine(chat, kNotLoggedInResult));
    CHECK(ctx, !chat.busy);
    CHECK_EQ(ctx, chat.messages.size(), size_t(2));
    CHECK(ctx, chat.messages[1].role == AssistantMessageRole::Error);
    CHECK_EQ(ctx, chat.messages[1].text, std::string("Not logged in \xC2\xB7 Please run /login"));
    CHECK(ctx, chat.auth == AssistantAuth::LoggedOut); // the window offers the login button
}

void TestStreamingAndTools(test::TestContext& ctx)
{
    AssistantChatState chat;
    (void)BeginAssistantRequest(chat, "Was frisst Zeit?");
    ApplyAssistantLine(chat, R"({"type":"system","subtype":"init","session_id":"s1","mcp_servers":[{"name":"krom-editor","status":"connected"}]})");
    ApplyAssistantLine(chat, R"({"type":"stream_event","event":{"type":"message_start","message":{}}})");
    ApplyAssistantLine(chat, R"({"type":"stream_event","event":{"type":"content_block_start","index":0,"content_block":{"type":"text","text":""}}})");
    ApplyAssistantLine(chat, R"({"type":"stream_event","event":{"type":"content_block_delta","index":0,"delta":{"type":"text_delta","text":"Ich "}}})");
    ApplyAssistantLine(chat, R"({"type":"stream_event","event":{"type":"content_block_delta","index":0,"delta":{"type":"text_delta","text":"messe."}}})");
    ApplyAssistantLine(chat, R"({"type":"stream_event","event":{"type":"content_block_stop","index":0}})");
    // The complete message repeats the streamed text and adds the tool call.
    ApplyAssistantLine(chat, R"({"type":"assistant","message":{"content":[{"type":"text","text":"Ich messe."},{"type":"tool_use","id":"t1","name":"mcp__krom-editor__frame_stats","input":{"frames":60}}]}})");
    ApplyAssistantLine(chat, R"({"type":"user","message":{"content":[{"type":"tool_result","tool_use_id":"t1","is_error":true,"content":"timed out"}]}})");
    ApplyAssistantLine(chat, R"({"type":"stream_event","event":{"type":"message_start","message":{}}})");
    ApplyAssistantLine(chat, R"({"type":"stream_event","event":{"type":"content_block_delta","index":0,"delta":{"type":"text_delta","text":"Schatten: 5,5 ms."}}})");
    ApplyAssistantLine(chat, R"({"type":"assistant","message":{"content":[{"type":"text","text":"Schatten: 5,5 ms."}]}})");
    ApplyAssistantLine(chat, R"({"type":"result","subtype":"success","is_error":false,"result":"Schatten: 5,5 ms.","session_id":"s1"})");

    CHECK(ctx, !chat.busy);
    CHECK_EQ(ctx, chat.sessionId, std::string("s1"));
    CHECK_EQ(ctx, chat.messages.size(), size_t(4));
    CHECK(ctx, chat.messages[1].role == AssistantMessageRole::Assistant);
    CHECK_EQ(ctx, chat.messages[1].text, std::string("Ich messe."));
    CHECK(ctx, chat.messages[2].role == AssistantMessageRole::Tool);
    CHECK_EQ(ctx, chat.messages[2].text, std::string("frame_stats"));
    CHECK(ctx, chat.messages[2].toolFailed);
    CHECK_EQ(ctx, chat.messages[3].text, std::string("Schatten: 5,5 ms."));
}

void TestWithoutPartialMessages(test::TestContext& ctx)
{
    AssistantChatState chat;
    (void)BeginAssistantRequest(chat, "Hi");
    ApplyAssistantLine(chat, R"({"type":"assistant","message":{"content":[{"type":"text","text":"Hallo!"}]}})");
    ApplyAssistantLine(chat, R"({"type":"result","subtype":"success","is_error":false,"result":"Hallo!"})");
    CHECK_EQ(ctx, chat.messages.size(), size_t(2));
    CHECK_EQ(ctx, chat.messages[1].text, std::string("Hallo!"));
}

void TestMcpFailureAndAbort(test::TestContext& ctx)
{
    AssistantChatState chat;
    (void)BeginAssistantRequest(chat, "Hi");
    CHECK(ctx, ApplyAssistantLine(chat, R"({"type":"system","subtype":"init","mcp_servers":[{"name":"krom-editor","status":"failed"}]})"));
    CHECK(ctx, chat.messages.back().role == AssistantMessageRole::Error);
    ApplyAssistantLine(chat, R"({"type":"stream_event","event":{"type":"content_block_start","index":0,"content_block":{"type":"text","text":""}}})");
    AbortAssistantRequest(chat, AssistantMessageRole::Info, "stopped");
    CHECK(ctx, !chat.busy);
    CHECK(ctx, chat.messages.back().role == AssistantMessageRole::Info); // empty streamed message dropped
    CHECK(ctx, !ApplyAssistantLine(chat, "not json"));
    CHECK(ctx, !ApplyAssistantLine(chat, "{broken"));
    CHECK_EQ(ctx, AssistantToolDisplayName("Read"), std::string("Read"));
}

void TestJsonUnicodeEscapes(test::TestContext& ctx)
{
    std::string error;
    const auto value = serialization::JsonParser::Parse(R"({"a":"ä€😀A\b"})", error);
    CHECK(ctx, error.empty());
    CHECK_EQ(ctx, value.Get("a")->AsString(), std::string("\xC3\xA4\xE2\x82\xAC\xF0\x9F\x98\x80" "A\b"));
    const auto lone = serialization::JsonParser::Parse(R"({"a":"x\ud83dy"})", error);
    CHECK_EQ(ctx, lone.Get("a")->AsString(), std::string("x\xEF\xBF\xBDy"));
}

} // namespace

int RunEditorAssistantTests()
{
    test::TestSuite suite("Editor assistant");
    suite
        .Add("Request line",                  TestRequestLine)
        .Add("Not logged in",                 TestNotLoggedIn)
        .Add("Streaming text and tool calls", TestStreamingAndTools)
        .Add("Without partial messages",      TestWithoutPartialMessages)
        .Add("MCP failure and abort",         TestMcpFailureAndAbort)
        .Add("JSON unicode escapes",          TestJsonUnicodeEscapes);
    return suite.Run();
}
