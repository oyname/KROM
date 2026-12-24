#include "app/editor/BuildProcess.hpp"
#include "core/PathUtf8.hpp"
#include <algorithm>
#include <cstdint>
#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#else
#include <cerrno>
#include <csignal>
#include <cstring>
#include <fcntl.h>
#include <poll.h>
#include <sys/prctl.h>
#include <sys/wait.h>
#include <unistd.h>
extern char** environ;
#endif

namespace engine::app::build {
#ifdef _WIN32
namespace {
struct Handle
{
    HANDLE value = nullptr;
    ~Handle() { if (value && value != INVALID_HANDLE_VALUE) CloseHandle(value); }
};

std::wstring QuoteArgument(const std::wstring& argument)
{
    std::wstring quoted = L"\"";
    size_t slashes = 0;
    for (wchar_t ch : argument)
    {
        if (ch == L'\\') { ++slashes; continue; }
        quoted.append(ch == L'"' ? slashes * 2 + 1 : slashes, L'\\');
        quoted += ch;
        slashes = 0;
    }
    quoted.append(slashes * 2, L'\\');
    quoted += L'"';
    return quoted;
}

ProcessResult RunWindowsProcess(const ProcessCommand& command, std::wstring commandLine,
                               const ProcessOutput& output, const std::atomic<bool>* cancel,
                               std::chrono::milliseconds timeout)
{
    ProcessResult result;
    auto fail = [&](const char* operation) {
        result.error = std::string(operation) + " (Windows " + std::to_string(GetLastError()) + ")";
        return result;
    };
    if (cancel && cancel->load(std::memory_order_acquire))
    {
        result.cancelled = true;
        return result;
    }
    Handle readPipe, writePipe, job, processHandle, threadHandle;
    SECURITY_ATTRIBUTES security{sizeof(SECURITY_ATTRIBUTES), nullptr, TRUE};
    // The loop below sleeps up to 25 ms whenever the pipe is empty. With the default
    // (about 4 KB) buffer a child with megabytes of output blocks on every chunk and
    // each chunk costs one sleep (`ninja -t deps`: 9 s instead of 0.8 s). A large
    // buffer lets the child keep writing while the reader waits.
    constexpr DWORD kPipeBufferSize = 1u << 20;
    if (!CreatePipe(&readPipe.value, &writePipe.value, &security, kPipeBufferSize) ||
        !SetHandleInformation(readPipe.value, HANDLE_FLAG_INHERIT, 0))
        return fail("CreatePipe");
    job.value = CreateJobObjectW(nullptr, nullptr);
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
    limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
    if (!job.value || !SetInformationJobObject(job.value, JobObjectExtendedLimitInformation, &limits, sizeof(limits)))
        return fail("CreateJobObject");

    std::vector<std::wstring> entries;
    for (const auto& entry : command.environment) entries.push_back(WideFromUtf8(entry));
    std::sort(entries.begin(), entries.end(), [](const auto& a, const auto& b) {
        return _wcsicmp(a.c_str(), b.c_str()) < 0;
    });
    std::vector<wchar_t> block;
    for (const auto& entry : entries)
    {
        block.insert(block.end(), entry.begin(), entry.end());
        block.push_back(L'\0');
    }
    block.push_back(L'\0');

    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    startup.dwFlags = STARTF_USESTDHANDLES;
    startup.hStdOutput = writePipe.value;
    startup.hStdError = writePipe.value;
    PROCESS_INFORMATION process{};
    const auto workingDirectory = command.workingDirectory.wstring();
    if (!CreateProcessW(command.executable.c_str(), commandLine.data(), nullptr, nullptr, TRUE,
                        CREATE_SUSPENDED | CREATE_NO_WINDOW | CREATE_UNICODE_ENVIRONMENT,
                        entries.empty() ? nullptr : block.data(),
                        workingDirectory.empty() ? nullptr : workingDirectory.c_str(), &startup, &process))
        return fail("CreateProcess");
    processHandle.value = process.hProcess;
    threadHandle.value = process.hThread;
    if (!AssignProcessToJobObject(job.value, process.hProcess))
    {
        const auto failure = fail("AssignProcessToJobObject");
        TerminateProcess(process.hProcess, 1);
        WaitForSingleObject(process.hProcess, INFINITE);
        return failure;
    }
    if (ResumeThread(process.hThread) == DWORD(-1)) return fail("ResumeThread");
    CloseHandle(writePipe.value);
    writePipe.value = nullptr;
    const auto started = std::chrono::steady_clock::now();
    std::vector<char> buffer(64u * 1024u);
    for (;;)
    {
        if ((cancel && cancel->load(std::memory_order_acquire)) ||
            (timeout.count() > 0 && std::chrono::steady_clock::now() - started >= timeout))
        {
            result.cancelled = true;
            if (!(cancel && cancel->load(std::memory_order_acquire))) result.error = "Process timed out";
            TerminateJobObject(job.value, 1);
            WaitForSingleObject(process.hProcess, INFINITE);
            break;
        }
        DWORD available = 0;
        if (PeekNamedPipe(readPipe.value, nullptr, 0, nullptr, &available, nullptr) && available)
        {
            DWORD count = 0;
            if (ReadFile(readPipe.value, buffer.data(), (std::min)(available, DWORD(buffer.size())), &count, nullptr) && count)
            {
                if (output) output(std::string(buffer.data(), count));
                continue;
            }
        }
        if (WaitForSingleObject(process.hProcess, 25) == WAIT_OBJECT_0)
        {
            DWORD tail = 0;
            if (PeekNamedPipe(readPipe.value, nullptr, 0, nullptr, &tail, nullptr) && tail) continue;
            break;
        }
    }
    DWORD exitCode = 1;
    GetExitCodeProcess(process.hProcess, &exitCode);
    result.exitCode = static_cast<int>(exitCode);
    return result;
}
} // namespace

std::wstring QuoteWindowsArgument(const std::wstring& argument)
{
    return QuoteArgument(argument);
}
#endif

#ifdef _WIN32
ProcessResult RunProcess(const ProcessCommand& command, const ProcessOutput& output,
                         const std::atomic<bool>* cancel, std::chrono::milliseconds timeout)
{
    auto commandLine = QuoteArgument(command.executable.wstring());
    for (const auto& argument : command.arguments) commandLine += L" " + QuoteArgument(WideFromUtf8(argument));
    return RunWindowsProcess(command, std::move(commandLine), output, cancel, timeout);
}
#else
namespace {
// Everything the child needs, built before fork: between fork and exec only
// async-signal-safe calls are allowed.
struct PosixLaunch
{
    std::string executable;
    std::string directory;
    std::vector<std::string> arguments;
    std::vector<std::string> environment;
    std::vector<char*> argv;
    std::vector<char*> envp;

    explicit PosixLaunch(const ProcessCommand& command)
    {
        std::error_code ec;
        auto absolute = std::filesystem::absolute(command.executable, ec);
        executable = PathToUtf8(ec ? command.executable : absolute);
        directory = PathToUtf8(command.workingDirectory);
        arguments.reserve(command.arguments.size() + 1);
        arguments.push_back(executable);
        arguments.insert(arguments.end(), command.arguments.begin(), command.arguments.end());
        for (auto& argument : arguments) argv.push_back(argument.data());
        argv.push_back(nullptr);
        environment = command.environment;
        for (auto& entry : environment) envp.push_back(entry.data());
        envp.push_back(nullptr);
    }
    char* const* Environment() const { return environment.empty() ? environ : const_cast<char* const*>(envp.data()); }
};

// In the child: stdin from /dev/null, optional stdout/stderr redirection, working
// directory, exec. On failure the errno goes through errorPipe (close-on-exec).
[[noreturn]] void ExecChild(const PosixLaunch& launch, int outputFd, int errorPipe)
{
    const int null = ::open("/dev/null", O_RDONLY);
    if (null >= 0) { ::dup2(null, STDIN_FILENO); if (null != STDIN_FILENO) ::close(null); }
    if (outputFd >= 0)
    {
        ::dup2(outputFd, STDOUT_FILENO);
        ::dup2(outputFd, STDERR_FILENO);
        if (outputFd != STDOUT_FILENO && outputFd != STDERR_FILENO) ::close(outputFd);
    }
    if (!launch.directory.empty() && ::chdir(launch.directory.c_str()) != 0)
    {
        const int error = errno;
        (void)!::write(errorPipe, &error, sizeof(error));
        ::_exit(127);
    }
    ::execve(launch.executable.c_str(), launch.argv.data(), launch.Environment());
    const int error = errno;
    (void)!::write(errorPipe, &error, sizeof(error));
    ::_exit(127);
}

// Reads the child's exec errno; 0 once the pipe closed because exec succeeded.
int ReadExecError(int errorPipe)
{
    int error = 0;
    ssize_t count;
    do count = ::read(errorPipe, &error, sizeof(error));
    while (count < 0 && errno == EINTR);
    return count == sizeof(error) ? error : 0;
}

struct Fd
{
    int value = -1;
    ~Fd() { Close(); }
    void Close() { if (value >= 0) ::close(value); value = -1; }
};

std::string ErrnoText(const char* operation, int error)
{
    return std::string(operation) + " (" + std::strerror(error) + ")";
}
} // namespace

ProcessResult RunProcess(const ProcessCommand& command, const ProcessOutput& output,
                         const std::atomic<bool>* cancel, std::chrono::milliseconds timeout)
{
    ProcessResult result;
    if (cancel && cancel->load(std::memory_order_acquire))
    {
        result.cancelled = true;
        return result;
    }
    const PosixLaunch launch(command);
    int outputPipe[2], errorPipe[2];
    if (::pipe2(outputPipe, O_CLOEXEC) != 0) { result.error = ErrnoText("pipe", errno); return result; }
    Fd readEnd{outputPipe[0]}, writeEnd{outputPipe[1]};
    if (::pipe2(errorPipe, O_CLOEXEC) != 0) { result.error = ErrnoText("pipe", errno); return result; }
    Fd errorRead{errorPipe[0]}, errorWrite{errorPipe[1]};
    const pid_t parent = ::getpid();
    const pid_t pid = ::fork();
    if (pid < 0) { result.error = ErrnoText("fork", errno); return result; }
    if (pid == 0)
    {
        // Own process group: cancel stops ninja and the compilers it started.
        ::setpgid(0, 0);
        // Like the Windows kill-on-close job: the build ends with the editor.
        ::prctl(PR_SET_PDEATHSIG, SIGKILL);
        if (::getppid() != parent) ::_exit(127);
        ExecChild(launch, writeEnd.value, errorWrite.value);
    }
    ::setpgid(pid, pid);
    writeEnd.Close();
    errorWrite.Close();
    if (const int error = ReadExecError(errorRead.value))
    {
        int status = 0;
        while (::waitpid(pid, &status, 0) < 0 && errno == EINTR) {}
        result.error = ErrnoText(("exec " + launch.executable).c_str(), error);
        return result;
    }
    ::fcntl(readEnd.value, F_SETFL, ::fcntl(readEnd.value, F_GETFL) | O_NONBLOCK);
    const auto started = std::chrono::steady_clock::now();
    std::vector<char> buffer(64u * 1024u);
    // Reads what is in the pipe now; false at end of file.
    auto drain = [&] {
        for (;;)
        {
            const ssize_t count = ::read(readEnd.value, buffer.data(), buffer.size());
            if (count > 0) { if (output) output(std::string(buffer.data(), size_t(count))); continue; }
            if (count < 0 && errno == EINTR) continue;
            return count < 0 && (errno == EAGAIN || errno == EWOULDBLOCK);
        }
    };
    int status = 0;
    bool open = true;
    for (;;)
    {
        if ((cancel && cancel->load(std::memory_order_acquire)) ||
            (timeout.count() > 0 && std::chrono::steady_clock::now() - started >= timeout))
        {
            result.cancelled = true;
            if (!(cancel && cancel->load(std::memory_order_acquire))) result.error = "Process timed out";
            ::kill(-pid, SIGKILL);
            while (::waitpid(pid, &status, 0) < 0 && errno == EINTR) {}
            return result;
        }
        if (open)
        {
            pollfd poll{readEnd.value, POLLIN, 0};
            if (::poll(&poll, 1, 25) > 0) open = drain();
        }
        else
            ::usleep(25000);
        const pid_t done = ::waitpid(pid, &status, WNOHANG);
        if (done == pid)
        {
            // Output still buffered in the pipe belongs to the process; a grandchild
            // that keeps the pipe open must not keep the build waiting.
            if (open) drain();
            break;
        }
        if (done < 0 && errno != EINTR) { result.error = ErrnoText("waitpid", errno); return result; }
    }
    result.exitCode = WIFEXITED(status) ? WEXITSTATUS(status) : 128 + (WIFSIGNALED(status) ? WTERMSIG(status) : 0);
    return result;
}
#endif

ProcessResult CaptureProcessOutput(const ProcessCommand& command, std::string& output)
{
    output.clear();
    return RunProcess(command, [&](const std::string& chunk) { output += chunk; }, nullptr, std::chrono::seconds(30));
}

ProcessResult LaunchProcess(const ProcessCommand& command)
{
#ifdef _WIN32
    auto commandLine = QuoteArgument(command.executable.wstring());
    for (const auto& argument : command.arguments) commandLine += L" " + QuoteArgument(WideFromUtf8(argument));
    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    PROCESS_INFORMATION process{};
    const auto directory = command.workingDirectory.wstring();
    // Launches inherit the host environment; explicit build environments belong
    // to RunProcess, whose complete quoting/cancellation contract is shared.
    if (!command.environment.empty()) return {-1, false, "LaunchProcess requires inherited environment"};
    if (!CreateProcessW(command.executable.c_str(), commandLine.data(), nullptr, nullptr, FALSE,
                        CREATE_NO_WINDOW, nullptr, directory.empty() ? nullptr : directory.c_str(), &startup, &process))
        return {-1, false, "CreateProcess (Windows " + std::to_string(GetLastError()) + ")"};
    CloseHandle(process.hThread);
    CloseHandle(process.hProcess);
    return {0, false, {}};
#else
    // Detached like CreateProcess without a job: the game outlives the editor, gets
    // its own session and is reaped by init (double fork, no zombie in the editor).
    const PosixLaunch launch(command);
    int errorPipe[2];
    if (::pipe2(errorPipe, O_CLOEXEC) != 0) return {-1, false, ErrnoText("pipe", errno)};
    Fd errorRead{errorPipe[0]}, errorWrite{errorPipe[1]};
    const pid_t pid = ::fork();
    if (pid < 0) return {-1, false, ErrnoText("fork", errno)};
    if (pid == 0)
    {
        ::setsid();
        const pid_t game = ::fork();
        if (game < 0)
        {
            const int error = errno;
            (void)!::write(errorWrite.value, &error, sizeof(error));
            ::_exit(127);
        }
        if (game > 0) ::_exit(0);
        ExecChild(launch, -1, errorWrite.value);
    }
    errorWrite.Close();
    int status = 0;
    while (::waitpid(pid, &status, 0) < 0 && errno == EINTR) {}
    if (const int error = ReadExecError(errorRead.value))
        return {-1, false, ErrnoText(("exec " + launch.executable).c_str(), error)};
    return {0, false, {}};
#endif
}

bool ReadMsvcEnvironment(const std::filesystem::path& setupScript, const std::string& toolset,
                         std::vector<std::string>& environment, std::string& error)
{
#ifdef _WIN32
    // The toolset is written into the cmd line verbatim: allow version characters only.
    if (!std::all_of(toolset.begin(), toolset.end(), [](char ch) { return (ch >= '0' && ch <= '9') || ch == '.'; }))
    {
        error = "Invalid MSVC toolset name: " + toolset;
        return false;
    }
    wchar_t systemDirectory[MAX_PATH]{};
    if (!GetSystemDirectoryW(systemDirectory, MAX_PATH)) { error = "GetSystemDirectory failed"; return false; }
    ProcessCommand command;
    command.executable = std::filesystem::path(systemDirectory) / "cmd.exe";
    const auto* inherited = GetEnvironmentStringsW();
    if (!inherited) { error = "GetEnvironmentStrings failed"; return false; }
    for (const wchar_t* entry = inherited; *entry; entry += wcslen(entry) + 1)
    {
        if (_wcsnicmp(entry, L"KROM_BUILD_VS_SETUP=", 19) != 0)
            command.environment.push_back(PathToUtf8(std::filesystem::path(entry)));
    }
    FreeEnvironmentStringsW(const_cast<wchar_t*>(inherited));
    command.environment.push_back("KROM_BUILD_VS_SETUP=" + PathToUtf8(setupScript));
    // /u makes SET's output UTF-16LE, independent of the user's console code page.
    // Disable delayed expansion so exclamation marks in installation paths survive.
    // Expand the path once through an environment variable. Literal percent
    // sequences in the installation path must not be interpreted as variables.
    const std::wstring toolsetArgument = toolset.empty() ? L"" : L" -vcvars_ver=" + WideFromUtf8(toolset);
    const auto commandLine = QuoteArgument(command.executable.wstring()) +
        L" /d /u /v:off /s /c \"\"%KROM_BUILD_VS_SETUP%\" -arch=x64 -host_arch=x64" + toolsetArgument +
        L" >nul && set\"";
    std::string bytes;
    const auto result = RunWindowsProcess(command, commandLine,
        [&](const std::string& chunk) { bytes += chunk; }, nullptr, std::chrono::seconds(30));
    if (!result.Succeeded() || bytes.size() % 2)
    {
        error = result.error.empty() ? "VsDevCmd failed (exit " + std::to_string(result.exitCode) + ")" : result.error;
        return false;
    }
    std::wstring decoded;
    for (size_t i = 0; i < bytes.size(); i += 2)
        decoded += wchar_t(uint8_t(bytes[i]) | (uint16_t(uint8_t(bytes[i + 1])) << 8));
    environment.clear();
    size_t start = 0;
    while (start < decoded.size())
    {
        const auto end = decoded.find(L'\n', start);
        auto entry = decoded.substr(start, end == std::wstring::npos ? end : end - start);
        if (!entry.empty() && entry.back() == L'\r') entry.pop_back();
        if (entry.find(L'=', 1) != std::wstring::npos && _wcsnicmp(entry.c_str(), L"KROM_BUILD_VS_SETUP=", 19) != 0)
            environment.push_back(PathToUtf8(std::filesystem::path(entry)));
        if (end == std::wstring::npos) break;
        start = end + 1;
    }
    return !environment.empty();
#else
    (void)setupScript; (void)toolset; (void)environment;
    error = "MSVC environment setup is only available on Windows";
    return false;
#endif
}
} // namespace engine::app::build
