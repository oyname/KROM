// =============================================================================
// KROM Engine - addons/ai_agent/HttpClient.cpp
// =============================================================================
#include "addons/ai_agent/HttpClient.hpp"

#include <mutex>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <winhttp.h>
#endif

namespace engine::ai {

namespace {
constexpr size_t kMaxResponseBytes = 32u * 1024u * 1024u;
}

#ifdef _WIN32

struct HttpCancelToken::State
{
    std::mutex mutex;
    bool       cancelled = false;
    HINTERNET  request = nullptr;   // closed by Cancel() to abort a blocking call
};

HttpCancelToken::HttpCancelToken() : m_state(std::make_unique<State>()) {}
HttpCancelToken::~HttpCancelToken() = default;

void HttpCancelToken::Cancel()
{
    std::lock_guard lock(m_state->mutex);
    m_state->cancelled = true;
    if (m_state->request)
    {
        WinHttpCloseHandle(m_state->request);
        m_state->request = nullptr;
    }
}

bool HttpCancelToken::Cancelled() const
{
    std::lock_guard lock(m_state->mutex);
    return m_state->cancelled;
}

// Registers the request handle with the token; whoever closes it first wins.
struct HttpRequestScope
{
    HttpCancelToken* token;
    HINTERNET request;
    bool owned = true;

    HttpRequestScope(HttpCancelToken* t, HINTERNET r) : token(t), request(r)
    {
        if (!token) return;
        std::lock_guard lock(token->m_state->mutex);
        if (token->m_state->cancelled)
        {
            WinHttpCloseHandle(request);
            owned = false;
            request = nullptr;
            return;
        }
        token->m_state->request = request;
    }
    ~HttpRequestScope()
    {
        if (token)
        {
            std::lock_guard lock(token->m_state->mutex);
            if (token->m_state->request == request)
                token->m_state->request = nullptr;
            else
                owned = false; // Cancel() closed it already
        }
        if (owned && request)
            WinHttpCloseHandle(request);
    }
    [[nodiscard]] bool Valid() const { return request != nullptr; }
};

namespace {

std::wstring Widen(const std::string& text)
{
    if (text.empty()) return {};
    const int size = MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), nullptr, 0);
    std::wstring out(static_cast<size_t>(size), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), out.data(), size);
    return out;
}

struct Handle
{
    HINTERNET value = nullptr;
    ~Handle() { if (value) WinHttpCloseHandle(value); }
};

std::string LastError(const char* what)
{
    return std::string(what) + " failed (WinHTTP " + std::to_string(GetLastError()) + ")";
}

} // namespace

HttpResponse HttpPost(const std::string& url, const HttpHeaders& headers, const std::string& body,
                      HttpCancelToken* cancel, uint32_t timeoutMs)
{
    HttpResponse response;
    if (cancel && cancel->Cancelled())
    {
        response.error = "cancelled";
        return response;
    }
    const std::wstring wideUrl = Widen(url);
    URL_COMPONENTS parts{};
    parts.dwStructSize = sizeof(parts);
    wchar_t host[256]{};
    wchar_t path[4096]{};
    parts.lpszHostName = host;
    parts.dwHostNameLength = static_cast<DWORD>(std::size(host));
    parts.lpszUrlPath = path;
    parts.dwUrlPathLength = static_cast<DWORD>(std::size(path));
    wchar_t extra[2048]{};
    parts.lpszExtraInfo = extra;
    parts.dwExtraInfoLength = static_cast<DWORD>(std::size(extra));
    if (!WinHttpCrackUrl(wideUrl.c_str(), 0, 0, &parts))
    {
        response.error = "invalid URL: " + url;
        return response;
    }
    const bool https = parts.nScheme == INTERNET_SCHEME_HTTPS;

    Handle session;
    session.value = WinHttpOpen(L"KROM-Editor/1", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,
                                WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    if (!session.value)
    {
        response.error = LastError("WinHttpOpen");
        return response;
    }
    const int timeout = static_cast<int>(timeoutMs);
    WinHttpSetTimeouts(session.value, timeout, timeout, timeout, timeout);
    Handle connection;
    connection.value = WinHttpConnect(session.value, host, parts.nPort, 0);
    if (!connection.value)
    {
        response.error = LastError("WinHttpConnect");
        return response;
    }
    const std::wstring object = std::wstring(path) + extra;
    HttpRequestScope request(cancel, WinHttpOpenRequest(connection.value, L"POST", object.c_str(), nullptr,
                                                        WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES,
                                                        https ? WINHTTP_FLAG_SECURE : 0));
    if (!request.Valid())
    {
        response.error = cancel && cancel->Cancelled() ? "cancelled" : LastError("WinHttpOpenRequest");
        return response;
    }
    std::wstring headerText;
    for (const auto& [name, value] : headers)
        headerText += Widen(name) + L": " + Widen(value) + L"\r\n";
    const BOOL sent = WinHttpSendRequest(request.request, headerText.empty() ? WINHTTP_NO_ADDITIONAL_HEADERS : headerText.c_str(),
                                         headerText.empty() ? 0 : static_cast<DWORD>(-1L),
                                         const_cast<char*>(body.data()), static_cast<DWORD>(body.size()),
                                         static_cast<DWORD>(body.size()), 0);
    if (!sent || !WinHttpReceiveResponse(request.request, nullptr))
    {
        response.error = cancel && cancel->Cancelled() ? "cancelled" : LastError("sending the request");
        return response;
    }
    DWORD status = 0, statusSize = sizeof(status);
    WinHttpQueryHeaders(request.request, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                        WINHTTP_HEADER_NAME_BY_INDEX, &status, &statusSize, WINHTTP_NO_HEADER_INDEX);
    response.status = static_cast<int>(status);
    for (;;)
    {
        DWORD available = 0;
        if (!WinHttpQueryDataAvailable(request.request, &available))
        {
            response.error = cancel && cancel->Cancelled() ? "cancelled" : LastError("reading the answer");
            return response;
        }
        if (available == 0)
            break;
        const size_t offset = response.body.size();
        response.body.resize(offset + available);
        DWORD read = 0;
        if (!WinHttpReadData(request.request, response.body.data() + offset, available, &read))
        {
            response.error = cancel && cancel->Cancelled() ? "cancelled" : LastError("reading the answer");
            return response;
        }
        response.body.resize(offset + read);
        if (response.body.size() > kMaxResponseBytes)
        {
            response.error = "the answer is too large";
            return response;
        }
    }
    return response;
}

#else // !_WIN32

struct HttpCancelToken::State { bool cancelled = false; };
HttpCancelToken::HttpCancelToken() : m_state(std::make_unique<State>()) {}
HttpCancelToken::~HttpCancelToken() = default;
void HttpCancelToken::Cancel() { m_state->cancelled = true; }
bool HttpCancelToken::Cancelled() const { return m_state->cancelled; }

HttpResponse HttpPost(const std::string&, const HttpHeaders&, const std::string&, HttpCancelToken*, uint32_t)
{
    HttpResponse response;
    response.error = "HTTP is only implemented for Windows so far";
    return response;
}

#endif

} // namespace engine::ai
