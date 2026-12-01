#pragma once
// =============================================================================
// KROM Engine - core/LogFile.hpp
// Log file instead of a console window: every line that Debug prints also goes
// to logs/<exe name>.log next to the executable, flushed per line, so it can
// be read after the program has ended (also after a crash). The file of the
// previous run is kept as <exe name>.previous.log.
// =============================================================================
#include <filesystem>

namespace engine {

// logs/<stem>.log next to the given executable.
[[nodiscard]] std::filesystem::path LogFilePathForExecutable(const std::filesystem::path& exePath);

// Path of the running executable (empty if unknown).
[[nodiscard]] std::filesystem::path CurrentExecutablePath();

// Opens the log file of the running executable and routes Debug output into
// it. Safe to call more than once (later calls do nothing). False if the file
// could not be opened; logging then only goes to stdout/stderr.
bool InstallLogFileNextToExecutable();

} // namespace engine
