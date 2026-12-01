// =============================================================================
// KROM Engine - addons/ai_agent/OpenAiAgent.cpp
// =============================================================================
#include "addons/ai_agent/OpenAiAgent.hpp"

#include "core/PathUtf8.hpp"
#include "serialization/SceneSerializer.hpp"

#include <algorithm>
#include <cstdio>
#include <fstream>
#include <system_error>

namespace engine::ai {

using serialization::JsonParser;
using serialization::JsonValue;
using serialization::JsonValueToString;

namespace {

constexpr const char* kMcpPrefix = "mcp__krom-editor__";
constexpr size_t kMaxToolText = 60u * 1024u;
constexpr size_t kMaxFileRead = 256u * 1024u;

std::string Quote(const std::string& text)
{
    JsonValue value;
    value.type = serialization::JsonType::String;
    value.strVal = text;
    return JsonValueToString(value);
}

const std::string& StringOf(const JsonValue* value)
{
    static const std::string empty;
    return value && value->IsString() ? value->AsString() : empty;
}

std::string ResultLine(bool isError, const std::string& text)
{
    return "{\"type\":\"result\",\"subtype\":\"" + std::string(isError ? "error" : "success") +
           "\",\"is_error\":" + (isError ? "true" : "false") + ",\"result\":" + Quote(text) +
           ",\"session_id\":\"openai\"}";
}

// The file tools the agent adds itself (Claude Code brings its own).
constexpr const char* kFileTools =
    R"j({"type":"function","function":{"name":"file_list","description":"Lists files and folders of the open project (folders end with /). Paths are relative to the project folder.","parameters":{"type":"object","properties":{"path":{"type":"string","description":"Folder relative to the project, default the project folder"}}}}},)j"
    R"j({"type":"function","function":{"name":"file_read","description":"Reads a text file of the open project (for example a script under Assets/Scripts).","parameters":{"type":"object","required":["path"],"properties":{"path":{"type":"string","description":"File relative to the project folder"}}}}},)j"
    R"j({"type":"function","function":{"name":"file_write","description":"Writes a whole text file below the project's Assets folder, creating folders as needed. Use it for script code after script_create.","parameters":{"type":"object","required":["path","content"],"properties":{"path":{"type":"string","description":"File relative to the project folder, e.g. Assets/Scripts/TankController.cpp"},"content":{"type":"string","description":"The complete new file content"}}}}})j";

// path below root (no "..", no absolute path outside); empty when not.
std::filesystem::path ResolveInside(const std::filesystem::path& root, const std::string& relative)
{
    std::error_code error;
    const std::filesystem::path wanted = PathFromUtf8(relative);
    const std::filesystem::path candidate = wanted.is_absolute() ? wanted : root / wanted;
    const auto canonical = std::filesystem::weakly_canonical(candidate, error);
    const auto canonicalRoot = std::filesystem::weakly_canonical(root, error);
    if (error)
        return {};
    const auto inside = std::filesystem::relative(canonical, canonicalRoot, error);
    if (error || (!inside.empty() && *inside.begin() == ".."))
        return {};
    return canonical;
}

} // namespace

OpenAiAgent::OpenAiAgent(AgentConfig config, ToolRpc tools)
    : m_config(std::move(config)), m_tools(std::move(tools))
{
    while (!m_config.baseUrl.empty() && m_config.baseUrl.back() == '/')
        m_config.baseUrl.pop_back();
}

OpenAiAgent::~OpenAiAgent()
{
    Cancel();
    if (m_worker.joinable())
        m_worker.join();
}

bool OpenAiAgent::Send(const std::string& text)
{
    // A cancelled message ends within moments (HTTP closed, tool calls give up).
    if (m_busy.load() && !m_cancel.load())
        return false;
    if (m_worker.joinable())
        m_worker.join();
    m_cancel = false;
    m_busy = true;
    m_worker = std::thread([this, text] { RunTurn(text); });
    return true;
}

void OpenAiAgent::Cancel()
{
    m_cancel = true;
    std::lock_guard lock(m_httpMutex);
    if (m_http)
        m_http->Cancel();
}

std::vector<std::string> OpenAiAgent::TakeLines()
{
    std::lock_guard lock(m_linesMutex);
    std::vector<std::string> lines(std::make_move_iterator(m_lines.begin()), std::make_move_iterator(m_lines.end()));
    m_lines.clear();
    return lines;
}

void OpenAiAgent::Emit(std::string line)
{
    std::lock_guard lock(m_linesMutex);
    m_lines.push_back(std::move(line));
}

std::string OpenAiAgent::McpToolsToOpenAi(const std::string& toolsListResponse, std::vector<std::string>& outNames)
{
    outNames.clear();
    std::string error;
    const JsonValue root = JsonParser::Parse(toolsListResponse, error);
    const JsonValue* result = root.Get("result");
    const JsonValue* tools = result ? result->Get("tools") : nullptr;
    std::string out;
    if (!error.empty() || !tools || !tools->IsArray())
        return out;
    for (const JsonValue& tool : tools->arrayVal)
    {
        const std::string& name = StringOf(tool.Get("name"));
        if (name.empty())
            continue;
        const JsonValue* schema = tool.Get("inputSchema");
        if (!out.empty()) out += ',';
        out += "{\"type\":\"function\",\"function\":{\"name\":" + Quote(name) +
               ",\"description\":" + Quote(StringOf(tool.Get("description"))) +
               ",\"parameters\":" + (schema && schema->IsObject() ? JsonValueToString(*schema)
                                                                   : std::string("{\"type\":\"object\",\"properties\":{}}")) + "}}";
        outNames.push_back(name);
    }
    return out;
}

std::string OpenAiAgent::CallFileTool(const std::string& name, const std::string& argumentsJson, bool& isError) const
{
    isError = true;
    std::string error;
    const JsonValue args = JsonParser::Parse(argumentsJson.empty() ? std::string("{}") : argumentsJson, error);
    if (!error.empty() || !args.IsObject())
        return "arguments are not a JSON object";
    const std::string& path = StringOf(args.Get("path"));
    std::error_code fsError;

    if (name == "file_list")
    {
        const auto dir = ResolveInside(m_config.projectRoot, path);
        if (dir.empty() || !std::filesystem::is_directory(dir, fsError))
            return "folder not found in the project: " + path;
        std::vector<std::string> entries;
        for (const auto& entry : std::filesystem::directory_iterator(dir, fsError))
        {
            std::string item = PathToUtf8(entry.path().filename());
            if (entry.is_directory(fsError)) item += '/';
            entries.push_back(std::move(item));
            if (entries.size() >= 500u) break;
        }
        std::sort(entries.begin(), entries.end());
        std::string text;
        for (const auto& entry : entries) text += entry + "\n";
        isError = false;
        return text.empty() ? std::string("(empty folder)") : text;
    }
    if (name == "file_read")
    {
        const auto file = ResolveInside(m_config.projectRoot, path);
        if (file.empty() || !std::filesystem::is_regular_file(file, fsError))
            return "file not found in the project: " + path;
        if (std::filesystem::file_size(file, fsError) > kMaxFileRead)
            return "file is larger than 256 KB";
        std::ifstream in(file, std::ios::binary);
        std::string text((std::istreambuf_iterator<char>(in)), {});
        isError = false;
        return text;
    }
    if (name == "file_write")
    {
        const JsonValue* content = args.Get("content");
        // Relative to the project folder, but only below writeRoot (Assets).
        const auto inProject = ResolveInside(m_config.projectRoot, path);
        const auto file = inProject.empty() ? std::filesystem::path{} : ResolveInside(m_config.writeRoot, PathToUtf8(inProject));
        if (path.empty() || file.empty() || !content || !content->IsString())
            return "files can only be written below the project's Assets folder: " + path;
        std::filesystem::create_directories(file.parent_path(), fsError);
        std::ofstream out(file, std::ios::binary | std::ios::trunc);
        out << content->AsString();
        if (!out)
            return "could not write " + path;
        isError = false;
        return "written: " + path + " (" + std::to_string(content->AsString().size()) + " bytes)";
    }
    return "unknown file tool: " + name;
}

void OpenAiAgent::RunTurn(std::string text)
{
    const size_t rollback = m_messages.size();
    const auto finish = [&](bool isError, const std::string& message, bool keepConversation) {
        if (!keepConversation)
            m_messages.resize(rollback);
        if (!m_cancel.load())
            Emit(ResultLine(isError, message));
        m_busy = false;
    };

    if (m_messages.empty() && !m_config.systemPrompt.empty())
        m_messages.push_back("{\"role\":\"system\",\"content\":" + Quote(m_config.systemPrompt) + "}");
    m_messages.push_back("{\"role\":\"user\",\"content\":" + Quote(text) + "}");

    if (!m_toolsLoaded)
    {
        const std::string response = m_tools
            ? m_tools(R"({"jsonrpc":"2.0","id":1,"method":"tools/list"})", m_cancel) : std::string{};
        m_toolsJson = McpToolsToOpenAi(response, m_mcpToolNames);
        m_toolsLoaded = !m_mcpToolNames.empty();
    }
    if (!m_initSent)
    {
        Emit(std::string("{\"type\":\"system\",\"subtype\":\"init\",\"session_id\":\"openai\",\"mcp_servers\":[{\"name\":\"krom-editor\",\"status\":\"") +
             (m_mcpToolNames.empty() ? "failed" : "connected") + "\"}]}");
        m_initSent = true;
    }
    const std::string tools = "[" + m_toolsJson + (m_toolsJson.empty() ? "" : ",") + kFileTools + "]";

    HttpHeaders headers{{"Content-Type", "application/json"}};
    if (!m_config.apiKey.empty())
        headers.emplace_back("Authorization", "Bearer " + m_config.apiKey);

    for (uint32_t step = 0; step < m_config.maxSteps; ++step)
    {
        if (m_cancel.load())
            return finish(false, {}, false);

        std::string body = "{\"model\":" + Quote(m_config.model) + ",\"messages\":[";
        for (size_t i = 0; i < m_messages.size(); ++i)
            body += (i ? "," : "") + m_messages[i];
        body += "],\"tools\":" + tools + ",\"tool_choice\":\"auto\",\"stream\":false}";

        HttpCancelToken token;
        {
            std::lock_guard lock(m_httpMutex);
            m_http = &token;
        }
        if (m_cancel.load()) token.Cancel();
        const HttpResponse response = HttpPost(m_config.baseUrl + "/chat/completions", headers, body, &token, m_config.timeoutMs);
        {
            std::lock_guard lock(m_httpMutex);
            m_http = nullptr;
        }
        if (m_cancel.load())
            return finish(false, {}, false);

        std::string parseError;
        const JsonValue root = JsonParser::Parse(response.body, parseError);
        if (!response.error.empty())
            return finish(true, "Connection to " + m_config.baseUrl + " failed: " + response.error, false);
        if (response.status != 200)
        {
            std::string message = "HTTP " + std::to_string(response.status);
            if (const JsonValue* err = root.Get("error"))
                message += ": " + (err->IsString() ? err->AsString() : StringOf(err->Get("message")));
            else if (!response.body.empty())
                message += ": " + response.body.substr(0, 400);
            return finish(true, message, false);
        }
        const JsonValue* choices = root.Get("choices");
        const JsonValue* message = choices && choices->IsArray() && !choices->arrayVal.empty()
            ? choices->arrayVal.front().Get("message") : nullptr;
        if (!parseError.empty() || !message || !message->IsObject())
            return finish(true, "The server sent an answer that is not a chat completion.", false);

        // Keep the assistant message as sent (tool_calls must stay as they are).
        JsonValue assistant = *message;
        if (!assistant.Get("role"))
        {
            JsonValue role;
            role.type = serialization::JsonType::String;
            role.strVal = "assistant";
            assistant.objectVal.emplace_back("role", role);
        }
        m_messages.push_back(JsonValueToString(assistant));

        const std::string& content = StringOf(message->Get("content"));
        if (!content.empty())
            Emit("{\"type\":\"assistant\",\"message\":{\"content\":[{\"type\":\"text\",\"text\":" + Quote(content) + "}]}}");

        const JsonValue* calls = message->Get("tool_calls");
        if (!calls || !calls->IsArray() || calls->arrayVal.empty())
            return finish(false, content, true);

        std::vector<std::string> images;
        for (size_t i = 0; i < calls->arrayVal.size(); ++i)
        {
            const JsonValue& call = calls->arrayVal[i];
            const JsonValue* function = call.Get("function");
            std::string id = StringOf(call.Get("id"));
            if (id.empty()) id = "call_" + std::to_string(step) + "_" + std::to_string(i);
            const std::string& name = StringOf(function ? function->Get("name") : nullptr);
            const JsonValue* argumentsValue = function ? function->Get("arguments") : nullptr;
            std::string arguments = argumentsValue && argumentsValue->IsString() ? argumentsValue->AsString()
                                  : argumentsValue && argumentsValue->IsObject() ? JsonValueToString(*argumentsValue)
                                  : std::string("{}");
            const bool isMcp = std::find(m_mcpToolNames.begin(), m_mcpToolNames.end(), name) != m_mcpToolNames.end();
            Emit("{\"type\":\"assistant\",\"message\":{\"content\":[{\"type\":\"tool_use\",\"id\":" + Quote(id) +
                 ",\"name\":" + Quote(isMcp ? kMcpPrefix + name : name) + ",\"input\":{}}]}}");

            bool isError = false;
            std::string resultText;
            if (name == "file_list" || name == "file_read" || name == "file_write")
                resultText = CallFileTool(name, arguments, isError);
            else if (!isMcp || !m_tools)
            {
                isError = true;
                resultText = "unknown tool: " + name;
            }
            else
            {
                std::string argsError;
                const JsonValue args = JsonParser::Parse(arguments, argsError);
                const std::string request = "{\"jsonrpc\":\"2.0\",\"id\":2,\"method\":\"tools/call\",\"params\":{\"name\":" +
                    Quote(name) + ",\"arguments\":" + (argsError.empty() && args.IsObject() ? JsonValueToString(args) : std::string("{}")) + "}}";
                const JsonValue reply = JsonParser::Parse(m_tools(request, m_cancel), argsError);
                const JsonValue* result = reply.Get("result");
                if (const JsonValue* err = reply.Get("error"))
                {
                    isError = true;
                    resultText = StringOf(err->Get("message"));
                }
                else if (result)
                {
                    const JsonValue* flag = result->Get("isError");
                    isError = flag && flag->IsBool() && flag->AsBool();
                    if (const JsonValue* parts = result->Get("content"); parts && parts->IsArray())
                        for (const JsonValue& part : parts->arrayVal)
                        {
                            const std::string& type = StringOf(part.Get("type"));
                            if (type == "text")
                                resultText += StringOf(part.Get("text"));
                            else if (type == "image" && m_config.sendImages)
                                images.push_back("data:" + StringOf(part.Get("mimeType")) + ";base64," + StringOf(part.Get("data")));
                        }
                }
                else
                {
                    isError = true;
                    resultText = "the editor did not answer the tool call";
                }
            }
            if (m_cancel.load())
                return finish(false, {}, false);
            if (isError)
                Emit("{\"type\":\"user\",\"message\":{\"content\":[{\"type\":\"tool_result\",\"tool_use_id\":" + Quote(id) +
                     ",\"is_error\":true}]}}");
            if (resultText.size() > kMaxToolText)
                resultText = resultText.substr(0, kMaxToolText) + "\n... (cut off)";
            m_messages.push_back("{\"role\":\"tool\",\"tool_call_id\":" + Quote(id) + ",\"content\":" +
                                 Quote(resultText.empty() ? std::string(isError ? "error" : "ok") : resultText) + "}");
        }
        // Tool messages carry text only; screenshots follow as a user message.
        if (!images.empty())
        {
            std::string parts = "[{\"type\":\"text\",\"text\":\"Image returned by the tool call above.\"}";
            for (const auto& url : images)
                parts += ",{\"type\":\"image_url\",\"image_url\":{\"url\":" + Quote(url) + "}}";
            m_messages.push_back("{\"role\":\"user\",\"content\":" + parts + "]}");
        }
    }
    finish(true, "Stopped after " + std::to_string(m_config.maxSteps) + " steps without a final answer.", true);
}

} // namespace engine::ai
