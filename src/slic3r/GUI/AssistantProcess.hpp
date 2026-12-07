#pragma once

#include <nlohmann/json.hpp>

#include <atomic>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>
#include <boost/filesystem/path.hpp>
#include <boost/process.hpp>
#include <boost/process/pipe.hpp>

namespace Slic3r { namespace GUI {

// The Assistant pane's adapter, run as a child process and spoken to over ACP: one JSON-RPC message per line on its
// stdin and stdout (docs/HLSD/assistant-panel.md, The child process). A reader thread hands each message to the
// handler given to start(), from that thread: the pane marshals to the UI thread. No wx here.
class AssistantProcess
{
public:
    using MessageHandler = std::function<void(const nlohmann::json &)>;
    // Once the adapter is gone, from the reader thread: its exit code, or -1 when it was terminated or unknown, and
    // the last lines it wrote that were not JSON (its stderr).
    using ExitHandler = std::function<void(int exit_code, const std::string &tail)>;

    AssistantProcess();
    ~AssistantProcess();
    AssistantProcess(const AssistantProcess &)            = delete;
    AssistantProcess &operator=(const AssistantProcess &) = delete;

    // Runs `exe` with `args` in `cwd`, with `env` added to this process's environment. False, with `error` filled,
    // when the program cannot run: missing, or the pipes cannot be made. A second start while one runs is refused.
    bool start(const boost::filesystem::path &            exe,
               const std::vector<std::string> &           args,
               const boost::filesystem::path &            cwd,
               const std::map<std::string, std::string> & env,
               MessageHandler                             on_message,
               ExitHandler                                on_exit,
               std::string &                              error);
    // Writes one message as a line. False when nothing runs or the pipe is gone.
    bool send(const nlohmann::json &message);
    // Ends the adapter: its stdin is closed, which makes it stop its agent and exit; an adapter still running
    // `grace_s` seconds later is terminated, and one still running after that is killed.
    void stop(unsigned grace_s = 3);
    // The adapter was started and has not ended.
    bool running() const;

private:
    void read_lines();
    void handle_line(const std::string &line);
    // Waits for the child, terminating it past the grace; the one place the child is waited on, from the reader thread.
    void reap(unsigned grace_s);

    std::unique_ptr<boost::process::child>   m_child;
    // The adapter's stdin, written by send(), and its stdout and stderr, read by the reader thread.
    std::unique_ptr<boost::process::opstream> m_in;
    std::unique_ptr<boost::process::ipstream> m_out;
    std::thread                               m_reader;
    MessageHandler                            m_on_message;
    ExitHandler                               m_on_exit;
    std::string                               m_tail;
    std::atomic<bool>                         m_exited{true};
    // m_child, m_in and m_tail: the reader thread and the UI thread both reach them.
    mutable std::mutex                        m_mutex;
};

}} // namespace Slic3r::GUI
