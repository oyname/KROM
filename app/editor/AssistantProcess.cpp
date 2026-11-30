// =============================================================================
// KROM Engine - app/editor/AssistantProcess.cpp
// =============================================================================
#include "app/editor/AssistantProcess.hpp"

#include "app/editor/BuildProcess.hpp"
#include "core/PathUtf8.hpp"

#include <algorithm>
#include <cstdlib>
#include <system_error>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace engine::app {

namespace {
constexpr size_t kMaxStderr = 8u * 1024u;
constexpr size_t kMaxQueuedLines = 20000u;
}

#ifdef _WIN32

struct AssistantProcess::Handles
{
    HANDLE job = nullptr;
    HANDLE process = nullptr;
    HANDLE stdinWrite = nullptr;
    HANDLE stdoutRead = nullptr;
    HANDLE stderrRead = nullptr;
};

AssistantProcess::AssistantProcess() = default;

AssistantProcess::~AssistantProcess()
{
    Stop();
}

bool AssistantProcess::Start(const std::filesystem::path& executable, const std::vector<std::string>& arguments,
                             const std::filesystem::path& workingDirectory, std::string& outError)
{
    Stop();
    auto handles = std::make_unique<Handles>();
    SECURITY_ATTRIBUTES security{sizeof(SECURITY_ATTRIBUTES), nullptr, TRUE};
    HANDLE stdinRead = nullptr, stdoutWrite = nullptr, stderrWrite = nullptr;
    const auto closeChildEnds = [&] {
        if (stdinRead) CloseHandle(stdinRead);
        if (stdoutWrite) CloseHandle(stdoutWrite);
        if (stderrWrite) CloseHandle(stderrWrite);
        stdinRead = stdoutWrite = stderrWrite = nullptr;
    };
    const auto fail = [&](const char* what) {
        outError = std::string(what) + " (Windows " + std::to_string(GetLastError()) + ")";
        closeChildEnds();
        for (HANDLE h : {handles->job, handles->process, handles->stdinWrite, handles->stdoutRead, handles->stderrRead})
            if (h) CloseHandle(h);
        return false;
    };
    // Our ends must not be inherited by the child.
    if (!CreatePipe(&stdinRead, &handles->stdinWrite, &security, 0) ||
        !SetHandleInformation(handles->stdinWrite, HANDLE_FLAG_INHERIT, 0) ||
        !CreatePipe(&handles->stdoutRead, &stdoutWrite, &security, 0) ||
        !SetHandleInformation(handles->stdoutRead, HANDLE_FLAG_INHERIT, 0) ||
        !CreatePipe(&handles->stderrRead, &stderrWrite, &security, 0) ||
        !SetHandleInformation(handles->stderrRead, HANDLE_FLAG_INHERIT, 0))
        return fail("CreatePipe");

    handles->job = CreateJobObjectW(nullptr, nullptr);
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
    limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
    if (!handles->job || !SetInformationJobObject(handles->job, JobObjectExtendedLimitInformation, &limits, sizeof(limits)))
        return fail("CreateJobObject");

    std::wstring commandLine = build::QuoteWindowsArgument(executable.wstring());
    for (const auto& argument : arguments)
        commandLine += L" " + build::QuoteWindowsArgument(WideFromUtf8(argument));

    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    startup.dwFlags = STARTF_USESTDHANDLES;
    startup.hStdInput = stdinRead;
    startup.hStdOutput = stdoutWrite;
    startup.hStdError = stderrWrite;
    PROCESS_INFORMATION process{};
    const std::wstring directory = workingDirectory.wstring();
    if (!CreateProcessW(executable.c_str(), commandLine.data(), nullptr, nullptr, TRUE,
                        CREATE_SUSPENDED | CREATE_NO_WINDOW, nullptr,
                        directory.empty() ? nullptr : directory.c_str(), &startup, &process))
        return fail("CreateProcess");
    handles->process = process.hProcess;
    if (!AssignProcessToJobObject(handles->job, process.hProcess))
    {
        TerminateProcess(process.hProcess, 1);
        CloseHandle(process.hThread);
        return fail("AssignProcessToJobObject");
    }
    ResumeThread(process.hThread);
    CloseHandle(process.hThread);
    // Only the child holds these now, so reads end when it exits.
    closeChildEnds();

    {
        std::lock_guard lock(m_mutex);
        m_partialLine.clear();
        m_lines.clear();
        m_stderr.clear();
    }
    m_handles = std::move(handles);
    m_stdoutThread = std::thread([this, pipe = m_handles->stdoutRead] { ReadLoop(pipe, true); });
    m_stderrThread = std::thread([this, pipe = m_handles->stderrRead] { ReadLoop(pipe, false); });
    return true;
}

bool AssistantProcess::WriteLine(const std::string& line)
{
    if (!m_handles || !m_handles->stdinWrite)
        return false;
    const std::string data = line + "\n";
    size_t written = 0u;
    while (written < data.size())
    {
        DWORD count = 0;
        if (!WriteFile(m_handles->stdinWrite, data.data() + written, static_cast<DWORD>(data.size() - written), &count, nullptr))
            return false;
        written += count;
    }
    return true;
}

void AssistantProcess::Stop()
{
    if (!m_handles)
        return;
    TerminateJobObject(m_handles->job, 1);
    WaitForSingleObject(m_handles->process, 5000);
    // The reads fail once the child's pipe ends are gone.
    if (m_stdoutThread.joinable()) m_stdoutThread.join();
    if (m_stderrThread.joinable()) m_stderrThread.join();
    for (HANDLE h : {m_handles->stdinWrite, m_handles->stdoutRead, m_handles->stderrRead, m_handles->process, m_handles->job})
        if (h) CloseHandle(h);
    m_handles.reset();
}

bool AssistantProcess::IsRunning() const
{
    return m_handles && WaitForSingleObject(m_handles->process, 0) == WAIT_TIMEOUT;
}

void AssistantProcess::ReadLoop(void* pipe, bool isStdout)
{
    char buffer[8192];
    for (;;)
    {
        DWORD count = 0;
        if (!ReadFile(static_cast<HANDLE>(pipe), buffer, sizeof(buffer), &count, nullptr) || count == 0)
            break;
        std::lock_guard lock(m_mutex);
        if (!isStdout)
        {
            m_stderr.append(buffer, count);
            if (m_stderr.size() > kMaxStderr)
                m_stderr.erase(0, m_stderr.size() - kMaxStderr);
            continue;
        }
        m_partialLine.append(buffer, count);
        size_t start = 0u, end = 0u;
        while ((end = m_partialLine.find('\n', start)) != std::string::npos)
        {
            std::string line = m_partialLine.substr(start, end - start);
            if (!line.empty() && line.back() == '\r') line.pop_back();
            if (m_lines.size() < kMaxQueuedLines) m_lines.push_back(std::move(line));
            start = end + 1u;
        }
        m_partialLine.erase(0, start);
    }
}

std::filesystem::path AssistantProcess::FindClaude(const std::string& overridePath)
{
    std::error_code error;
    if (!overridePath.empty())
    {
        const auto path = PathFromUtf8(overridePath);
        return std::filesystem::is_regular_file(path, error) ? path : std::filesystem::path{};
    }
    wchar_t found[MAX_PATH];
    if (SearchPathW(nullptr, L"claude.exe", nullptr, MAX_PATH, found, nullptr) > 0)
        return std::filesystem::path(found);
    std::vector<std::filesystem::path> candidates;
    if (const wchar_t* profile = _wgetenv(L"USERPROFILE"))
        candidates.push_back(std::filesystem::path(profile) / ".local" / "bin" / "claude.exe");
    for (const auto& candidate : candidates)
        if (std::filesystem::is_regular_file(candidate, error))
            return candidate;
    // Claude desktop app: %APPDATA%\Claude\claude-code\<version>\<build>\claude.exe; take the newest file.
    if (const wchar_t* appData = _wgetenv(L"APPDATA"))
    {
        const auto root = std::filesystem::path(appData) / "Claude" / "claude-code";
        std::filesystem::path best;
        std::filesystem::file_time_type bestTime{};
        for (const auto& version : std::filesystem::directory_iterator(root, error))
        {
            if (!version.is_directory(error)) continue;
            for (const auto& buildDir : std::filesystem::directory_iterator(version.path(), error))
            {
                const auto exe = buildDir.path() / "claude.exe";
                if (!std::filesystem::is_regular_file(exe, error)) continue;
                const auto time = std::filesystem::last_write_time(exe, error);
                if (best.empty() || time > bestTime)
                {
                    best = exe;
                    bestTime = time;
                }
            }
        }
        if (!best.empty())
            return best;
    }
    return {};
}

#else // !_WIN32

struct AssistantProcess::Handles {};
AssistantProcess::AssistantProcess() = default;
AssistantProcess::~AssistantProcess() = default;
bool AssistantProcess::Start(const std::filesystem::path&, const std::vector<std::string>&,
                             const std::filesystem::path&, std::string& outError)
{
    outError = "the assistant is only implemented for Windows so far";
    return false;
}
bool AssistantProcess::WriteLine(const std::string&) { return false; }
void AssistantProcess::Stop() {}
bool AssistantProcess::IsRunning() const { return false; }
void AssistantProcess::ReadLoop(void*, bool) {}
std::filesystem::path AssistantProcess::FindClaude(const std::string&) { return {}; }

#endif

std::vector<std::string> AssistantProcess::TakeLines()
{
    std::lock_guard lock(m_mutex);
    std::vector<std::string> lines(std::make_move_iterator(m_lines.begin()), std::make_move_iterator(m_lines.end()));
    m_lines.clear();
    return lines;
}

std::string AssistantProcess::StderrTail() const
{
    std::lock_guard lock(m_mutex);
    return m_stderr;
}

} // namespace engine::app
