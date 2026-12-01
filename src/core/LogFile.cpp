#include "core/LogFile.hpp"

#include "core/Debug.hpp"

#include <chrono>
#include <cstdio>
#include <ctime>
#include <mutex>
#include <string>
#include <system_error>

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#elif defined(__APPLE__)
#include <mach-o/dyld.h>
#endif

namespace engine {
namespace {

std::mutex g_logFileMutex;
FILE* g_logFile = nullptr;

[[nodiscard]] const char* LevelPrefix(LogLevel level) noexcept
{
    switch (level)
    {
        case LogLevel::Verbose: return "[VERB] ";
        case LogLevel::Info:    return "[INFO] ";
        case LogLevel::Warning: return "[WARN] ";
        case LogLevel::Error:   return "[ERR ] ";
        case LogLevel::Fatal:   return "[FATL] ";
    }
    return "";
}

void WriteLogLine(LogLevel level, const char* message)
{
    std::lock_guard<std::mutex> lock(g_logFileMutex);
    if (!g_logFile)
        return;
    // Same line format as the console ("[ERR ] ..." at the line start: the
    // editor's export reads the warm-up log by it).
    std::fprintf(g_logFile, "%s%s\n", LevelPrefix(level), message ? message : "");
    std::fflush(g_logFile);
}

[[nodiscard]] FILE* OpenForWriting(const std::filesystem::path& path) noexcept
{
#if defined(_WIN32)
    return _wfopen(path.c_str(), L"wb");
#else
    return std::fopen(path.c_str(), "wb");
#endif
}

} // namespace

std::filesystem::path LogFilePathForExecutable(const std::filesystem::path& exePath)
{
    return exePath.parent_path() / "logs" / (exePath.stem().native() + std::filesystem::path(".log").native());
}

std::filesystem::path CurrentExecutablePath()
{
#if defined(_WIN32)
    wchar_t buffer[1024]{};
    const DWORD length = ::GetModuleFileNameW(nullptr, buffer, 1024u);
    if (length == 0u || length >= 1024u)
        return {};
    return std::filesystem::path(buffer);
#elif defined(__APPLE__)
    char buffer[1024]{};
    uint32_t size = sizeof(buffer);
    if (_NSGetExecutablePath(buffer, &size) != 0)
        return {};
    return std::filesystem::path(buffer);
#else
    std::error_code ec;
    const std::filesystem::path path = std::filesystem::read_symlink("/proc/self/exe", ec);
    return ec ? std::filesystem::path{} : path;
#endif
}

bool InstallLogFileNextToExecutable()
{
    {
        std::lock_guard<std::mutex> lock(g_logFileMutex);
        if (g_logFile)
            return true;
    }

    const std::filesystem::path exePath = CurrentExecutablePath();
    if (exePath.empty())
        return false;

    const std::filesystem::path logPath = LogFilePathForExecutable(exePath);
    std::error_code ec;
    std::filesystem::create_directories(logPath.parent_path(), ec);

    // Keep the previous run's log.
    std::filesystem::path previous = logPath;
    previous.replace_extension(".previous.log");
    if (std::filesystem::exists(logPath, ec))
    {
        std::filesystem::remove(previous, ec);
        std::filesystem::rename(logPath, previous, ec);
    }

    FILE* file = OpenForWriting(logPath);
    if (!file)
    {
        Debug::LogWarning("LogFile.cpp: could not open the log file");
        return false;
    }

    {
        std::lock_guard<std::mutex> lock(g_logFileMutex);
        g_logFile = file;
    }

    const std::time_t now = std::chrono::system_clock::to_time_t(std::chrono::system_clock::now());
    char stamp[64]{};
    std::tm local{};
#if defined(_WIN32)
    localtime_s(&local, &now);
#else
    localtime_r(&now, &local);
#endif
    std::strftime(stamp, sizeof(stamp), "%Y-%m-%d %H:%M:%S", &local);
    WriteLogLine(LogLevel::Info, (std::string("Log started ") + stamp).c_str());

    Debug::SetLogFileSink(&WriteLogLine);
    return true;
}

} // namespace engine
