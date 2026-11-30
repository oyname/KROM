#pragma once
// =============================================================================
// KROM Engine - addons/ai_agent/HttpClient.hpp
// Blocking HTTP(S) POST for the assistant backends (WinHTTP on Windows; no
// other platform yet). A cancel token aborts a request from another thread.
// =============================================================================
#include <cstdint>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace engine::ai {

// Shared between the thread that runs a request and the one that cancels it.
class HttpCancelToken
{
public:
    HttpCancelToken();
    ~HttpCancelToken();
    HttpCancelToken(const HttpCancelToken&) = delete;
    HttpCancelToken& operator=(const HttpCancelToken&) = delete;

    void Cancel();
    [[nodiscard]] bool Cancelled() const;

private:
    friend struct HttpRequestScope;
    struct State;
    std::unique_ptr<State> m_state;
};

struct HttpResponse
{
    int         status = 0;     // HTTP status; 0 when no response arrived
    std::string body;
    std::string error;          // transport error (no connection, timeout, cancelled)
};

using HttpHeaders = std::vector<std::pair<std::string, std::string>>;

// POSTs body to url (http:// or https://). timeoutMs bounds connecting and
// waiting for the answer. Responses above 32 MB are cut off with an error.
[[nodiscard]] HttpResponse HttpPost(const std::string& url, const HttpHeaders& headers, const std::string& body,
                                    HttpCancelToken* cancel, uint32_t timeoutMs);

} // namespace engine::ai
