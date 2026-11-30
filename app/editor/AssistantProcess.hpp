#pragma once
// =============================================================================
// KROM Engine - app/editor/AssistantProcess.hpp
//
// Long-running child process with pipes for the editor's assistant window:
// Claude Code in print mode with stream-json on stdin and stdout. Reader
// threads collect stdout lines and the stderr tail; the main thread drains
// them every frame. The process belongs to a kill-on-close job, so it never
// outlives the editor.
// =============================================================================
#include "app/editor/AssistantBackend.hpp"

#include <deque>
#include <filesystem>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace engine::app {

class AssistantProcess final : public IAssistantBackend
{
public:
    AssistantProcess();
    ~AssistantProcess() override;
    AssistantProcess(const AssistantProcess&) = delete;
    AssistantProcess& operator=(const AssistantProcess&) = delete;

    // Arguments are UTF-8. Returns false with an error text when the process
    // could not be started.
    bool Start(const std::filesystem::path& executable, const std::vector<std::string>& arguments,
               const std::filesystem::path& workingDirectory, std::string& outError);
    // Writes one line (a newline is appended).
    bool WriteLine(const std::string& line) override;
    // Ends the process and its children; safe to call when not running.
    void Stop();

    [[nodiscard]] bool IsRunning() const override;
    // Complete stdout lines since the last call.
    [[nodiscard]] std::vector<std::string> TakeLines() override;
    // Last stderr output (for error messages), at most a few KB.
    [[nodiscard]] std::string StderrTail() const override;

    // Finds claude.exe: the override when set, else PATH, ~/.local/bin and the
    // newest copy bundled with the Claude desktop app. Empty when not found.
    [[nodiscard]] static std::filesystem::path FindClaude(const std::string& overridePath);

private:
    void ReadLoop(void* pipe, bool isStdout);

    struct Handles;
    std::unique_ptr<Handles>  m_handles;
    std::thread               m_stdoutThread;
    std::thread               m_stderrThread;
    mutable std::mutex        m_mutex;
    std::string               m_partialLine;
    std::deque<std::string>   m_lines;
    std::string               m_stderr;
};

} // namespace engine::app
