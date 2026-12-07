#include "AssistantProcess.hpp"

#include <boost/nowide/convert.hpp>
#include <boost/process/environment.hpp>

#include <chrono>
#include <exception>
#include <iostream>

namespace Slic3r { namespace GUI {

namespace fs = boost::filesystem;
namespace bp = boost::process;
using json   = nlohmann::json;

AssistantProcess::AssistantProcess() = default;

AssistantProcess::~AssistantProcess()
{
    stop();
    if (m_reader.joinable())
        m_reader.join();
}

bool AssistantProcess::start(const fs::path &              exe,
                             const std::vector<std::string> &args,
                             const fs::path &              cwd,
                             const std::map<std::string, std::string> &env,
                             MessageHandler                 on_message,
                             ExitHandler                    on_exit,
                             std::string &                 error)
{
    if (running()) {
        error = "The adapter is already running";
        return false;
    }
    if (m_reader.joinable())
        m_reader.join();
    if (!fs::exists(exe)) {
        error = "Not found: " + exe.string();
        return false;
    }
    bp::environment environment = boost::this_process::environment();
    for (const auto &[key, value] : env)
        environment[key] = value;

    auto in  = std::make_unique<bp::opstream>();
    auto out = std::make_unique<bp::ipstream>();
    std::unique_ptr<bp::child> child;
    try {
#ifdef _WIN32
        std::vector<std::wstring> wide_args;
        for (const std::string &arg : args)
            wide_args.push_back(boost::nowide::widen(arg));
        child = std::make_unique<bp::child>(bp::exe = exe.wstring(), bp::args = wide_args, bp::start_dir = cwd.wstring(), bp::env = environment,
                                            (bp::std_out & bp::std_err) > *out, bp::std_in < *in, bp::windows::create_no_window);
#else
        child = std::make_unique<bp::child>(bp::exe = exe.string(), bp::args = args, bp::start_dir = cwd.string(), bp::env = environment,
                                            (bp::std_out & bp::std_err) > *out, bp::std_in < *in);
#endif
    } catch (const std::exception &e) {
        error = e.what();
        return false;
    }
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_child = std::move(child);
        m_in    = std::move(in);
        m_out   = std::move(out);
        m_tail.clear();
    }
    m_on_message = std::move(on_message);
    m_on_exit    = std::move(on_exit);
    m_exited.store(false);
    m_reader     = std::thread([this] { read_lines(); });
    return true;
}

bool AssistantProcess::running() const
{
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_child != nullptr && !m_exited.load();
}

bool AssistantProcess::send(const json &message)
{
    std::lock_guard<std::mutex> lock(m_mutex);
    if (m_child == nullptr || m_in == nullptr || m_exited.load() || m_in->fail())
        return false;
    try {
        (*m_in) << message.dump() << '\n';
        m_in->flush();
    } catch (const std::exception &) {
        return false;
    }
    return !m_in->fail();
}

void AssistantProcess::stop(unsigned grace_s)
{
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (m_in != nullptr && !m_in->fail())
            m_in->close();
    }
    // An adapter that ignores its stdin closing and keeps its stdout open holds the reader in its read: it is
    // terminated from here, past twice the grace, and the reader reaps it.
    if (!m_exited.load() && m_reader.joinable()) {
        std::thread([this, grace_s] {
            std::this_thread::sleep_for(std::chrono::seconds(2 * grace_s));
            if (m_exited.load())
                return;
            std::lock_guard<std::mutex> lock(m_mutex);
            if (m_child != nullptr && !m_exited.load()) {
                try {
                    m_child->terminate();
                } catch (const std::exception &) {
                }
            }
        }).detach();
    }
}

void AssistantProcess::read_lines()
{
    std::string line;
    try {
        while (std::getline(*m_out, line))
            handle_line(line);
    } catch (const std::exception &) {
    }
    reap(3);
    int         code = -1;
    std::string tail;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        tail = m_tail;
        if (m_child != nullptr && m_child->valid())
            code = m_child->exit_code();
    }
    if (m_on_exit)
        m_on_exit(code, tail);
}

// Waits for the child, terminating it past the grace. The one place the child is waited on, from the reader thread.
void AssistantProcess::reap(unsigned grace_s)
{
    std::lock_guard<std::mutex> lock(m_mutex);
    if (m_child == nullptr)
        return;
    try {
        if (!m_child->wait_for(std::chrono::seconds(grace_s))) {
            m_child->terminate();
            m_child->wait();
        }
    } catch (const std::exception &) {
    }
    m_exited.store(true);
}

void AssistantProcess::handle_line(const std::string &line)
{
    const auto first = line.find_first_not_of(" \t");
    if (first != std::string::npos && line[first] == '{') {
        try {
            json message = json::parse(line);
            if (m_on_message)
                m_on_message(message);
            return;
        } catch (const std::exception &) {
            // not JSON after all: kept with the rest of the output
        }
    }
    std::lock_guard<std::mutex> lock(m_mutex);
    m_tail.append(line).append("\n");
    if (m_tail.size() > 4000)
        m_tail.erase(0, m_tail.size() - 4000);
}

}} // namespace Slic3r::GUI
