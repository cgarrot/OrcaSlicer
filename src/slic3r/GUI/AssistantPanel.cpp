#include "AssistantPanel.hpp"

#include "AssistantProcess.hpp"
#include "GUI.hpp"
#include "GUI_App.hpp"
#include "I18N.hpp"
#include "MainFrame.hpp"
#include "Mcp/McpEndpoint.hpp"
#include "Mcp/McpTools.hpp"
#include "Mcp/WindowNames.hpp"
#include "Plater.hpp"
#include "Widgets/WebView.hpp"
#include "Widgets/WebViewHostDialog.hpp"
#include "format.hpp"
#include "libslic3r/AppConfig.hpp"
#include "libslic3r/Utils.hpp"

#include <boost/filesystem/fstream.hpp>
#include <boost/filesystem/operations.hpp>
#include <boost/filesystem/path.hpp>
#include <boost/program_options/parsers.hpp>
#include <boost/process/environment.hpp>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <cstdlib>
#include <fstream>
#include <wx/app.h>
#include <wx/filefn.h>
#include <wx/filename.h>
#include <wx/panel.h>
#include <wx/stdpaths.h>

namespace fs = boost::filesystem;
using json   = nlohmann::json;

namespace Slic3r { namespace GUI {

namespace {

// The adapter and what it is given, when the person set no preference: the lab's Pi adapter.
const char *kDefaultAdapter      = "~/.hermes/node/bin/node ~/cad-lab/vibecad/acp/vibecad-acp.mjs";
const char *kDefaultPromptFiles  = "~/cad-lab/orca-agent/INSTRUCTIONS.md|~/cad-lab/orca-agent/skills/orca-printing/SKILL.md";
const char *kDefaultSessionsDir  = "~/cad-lab/orca-agent/sessions";
const char *kDefaultSessionsList = "~/cad-lab/vibecad/agent/acp-sessions.json";
const char *kDefaultMeshAlias    = "slicer";

// `~/` at the start names the person's home folder.
std::string expand_user(const std::string &path)
{
    if (path.size() > 1 && path[0] == '~' && (path[1] == '/' || path[1] == '\\'))
        return (fs::path(into_u8(wxGetHomeDir())) / path.substr(2)).string();
    return path;
}

std::string preference(const char *key, const char *fallback)
{
    const std::string value = wxGetApp().app_config ? wxGetApp().app_config->get(key) : std::string();
    return value.empty() ? std::string(fallback) : value;
}

// The translated strings the page shows, as every bundled page's host hands them (WebViewHostDialog).
json page_strings()
{
    return {
        {"pane", _u8L("Assistant")},
        {"model", _u8L("Model")},
        // TRN Assistant pane: the agent's reasoning level (off, low, high…).
        {"thinking", _u8L("Reasoning")},
        // TRN Assistant pane: a button listing the project's past conversations.
        {"history", _u8L("Conversations")},
        // TRN Assistant pane: a button that starts a new conversation.
        {"new", _u8L("New")},
        // TRN Assistant pane: the empty conversation.
        {"empty", _u8L("Write to the assistant: it works on the open project with OrcaSlicer's own commands, and asks before anything reaches a printer or a file.")},
        // TRN Assistant pane: the message box.
        {"placeholder", _u8L("Message the assistant — Enter sends, Shift+Enter breaks the line, Esc stops")},
        // TRN Assistant pane: a button that takes back the last message and what the agent did for it.
        {"undo", _u8L("Undo last message")},
        // TRN Assistant pane: a button that stops the agent.
        {"stop", _u8L("Stop")},
        // TRN Assistant pane: a button that sends the message.
        {"send", _u8L("Send")},
        // TRN Assistant pane: the agent's reasoning, folded.
        {"thought", _u8L("Thought")},
        // TRN Assistant pane: an approval's buttons.
        {"approve", _u8L("Approve")},
        {"refuse", _u8L("Refuse")},
        {"approved", _u8L("Approved")},
        {"refused", _u8L("Refused")},
        {"no_history", _u8L("No conversation yet")},
        // TRN Assistant pane: the status line.
        {"starting", _u8L("Starting…")},
        {"stopping", _u8L("Stopping…")},
    };
}

} // namespace

// The panel's dock pane: a web view on the page, hidden from the automation tools with everything inside it.
class AssistantPane : public wxPanel
{
public:
    AssistantPane(wxWindow *parent, AssistantPanel &owner);
    ~AssistantPane() override;
    AssistantPane(const AssistantPane &)            = delete;
    AssistantPane &operator=(const AssistantPane &) = delete;

    // HandleStudio(payload) on the page, after the current event and only while the pane lives.
    void send(const json &payload);

private:
    AssistantPanel &                    m_owner;
    wxWebView *                         m_web = nullptr;
    wxFileName                          m_page;
    std::shared_ptr<std::atomic<bool>>  m_alive = std::make_shared<std::atomic<bool>>(true);
};

AssistantPane::AssistantPane(wxWindow *parent, AssistantPanel &owner)
    : wxPanel(parent, wxID_ANY, wxDefaultPosition, wxDefaultSize, wxTAB_TRAVERSAL, Mcp::kHiddenFromAutomation), m_owner(owner)
{
    const fs::path page = fs::path(resources_dir()) / "web" / "dialog" / "Assistant" / "index.html";
    m_page              = wxFileName(from_path(page));
    m_web               = WebViewHostDialog::create_pane_web_view(
        this, page, page_strings(), m_alive, [owner = &m_owner](const json &payload) { owner->handle(payload); },
        // The page goes nowhere but its own loads.
        [this](wxWebViewEvent &event) {
            if (WebViewHostDialog::own_page_navigation(event.GetURL(), m_page))
                event.Skip();
            else
                event.Veto();
        });
}

AssistantPane::~AssistantPane()
{
    m_alive->store(false);
    m_owner.pane_destroyed(this);
}

void AssistantPane::send(const json &payload)
{
    wxString script = "HandleStudio(" + wxString::FromUTF8(payload.dump(-1, ' ', false, json::error_handler_t::replace)) + ")";
    wxGetApp().CallAfter([this, script = std::move(script), alive = m_alive] {
        if (alive->load() && m_web != nullptr)
            WebView::RunScript(m_web, script);
    });
}

bool AssistantPanel::enabled()
{
    return wxGetApp().app_config != nullptr &&
           (wxGetApp().app_config->get_bool("assistant_enabled") || wxGetApp().assistant_set_for_run());
}

AssistantPanel::AssistantPanel() : m_alive(std::make_shared<std::atomic<bool>>(true)), m_process(std::make_unique<AssistantProcess>())
{
    // The pane comes back after a rebuild once the old main window is gone, as the Agent Activity pane's does.
    wxGetApp().Bind(wxEVT_IDLE, [this, alive = m_alive](wxIdleEvent &event) {
        event.Skip();
        if (!alive->load() || !std::exchange(m_rebuild_pending, false))
            return;
        wxGetApp().CallAfter([this, alive] {
            if (alive->load() && m_wanted && m_pane == nullptr && enabled())
                show();
        });
    });
}

AssistantPanel::~AssistantPanel()
{
    m_alive->store(false);
    shutdown();
}

void AssistantPanel::toggle()
{
    if (on_screen()) {
        m_wanted = false;
        if (Plater *plater = wxGetApp().plater(); plater != nullptr)
            plater->show_dock_pane(m_pane, false);
    } else
        show();
}

void AssistantPanel::show()
{
    MainFrame *frame  = wxGetApp().mainframe;
    Plater *   plater = wxGetApp().plater();
    if (!enabled() || frame == nullptr || plater == nullptr)
        return;
    m_wanted = true;
    // The agent talks to the app's own server: it runs for this session even when the person keeps it off.
    std::string error;
    if (wxGetApp().mcp_endpoint() == nullptr || !wxGetApp().mcp_endpoint()->serving())
        wxGetApp().open_mcp_endpoint(&error);
    const bool floating = m_pane != nullptr && plater->is_dock_pane_floating(m_pane);
    if (!floating && !frame->is_prepare_or_preview_tab())
        frame->select_tab(wxString(TAB_ID_PREPARE));
    if (m_pane == nullptr) {
        m_pane = new AssistantPane(plater, *this);
        plater->add_dock_pane(
            m_pane, "assistant", _L("Assistant"), "right", wxSize(440, 640),
            [this, alive = m_alive] {
                if (alive->load())
                    m_wanted = false;
            },
            true, true);
        m_page_ready = false;
    } else
        plater->show_dock_pane(m_pane, true);
    if (!error.empty()) {
        set_status("error", error);
        send({{"command", "notice"}, {"level", "error"}, {"text", error}});
    }
    if (m_page_ready)
        ensure_started();
}

bool AssistantPanel::on_screen() const { return m_pane != nullptr && m_pane->IsShownOnScreen(); }

void AssistantPanel::main_window_closing()
{
    m_pane = nullptr;
    m_page_ready = false;
}

void AssistantPanel::main_window_rebuilt()
{
    m_rebuild_pending = m_wanted;
    if (m_rebuild_pending)
        wxWakeUpIdle();
}

void AssistantPanel::shutdown()
{
    if (m_process)
        m_process->stop();
    m_pending.clear();
}

void AssistantPanel::pane_destroyed(AssistantPane *pane)
{
    if (m_pane == pane) {
        m_pane       = nullptr;
        m_page_ready = false;
    }
}

// ---- the page --------------------------------------------------------------------------------------------------------

void AssistantPanel::send(const json &payload)
{
    if (m_pane == nullptr || !m_page_ready) {
        m_queued.push_back(payload);
        if (m_queued.size() > 500)
            m_queued.erase(m_queued.begin());
        return;
    }
    m_pane->send(payload);
}

void AssistantPanel::set_status(const std::string &state, const std::string &text)
{
    m_status_state = state;
    m_status_text  = text;
    send({{"command", "status"}, {"state", state}, {"text", text}});
}

void AssistantPanel::handle(const json &payload)
{
    const std::string command = Mcp::arg_string(payload, "command");
    if (command == "init") {
        m_page_ready = true;
        std::vector<json> queued;
        queued.swap(m_queued);
        for (const json &q : queued)
            send(q);
        ensure_started();
    } else if (command == "prompt") {
        if (m_session_id.empty()) {
            set_status("error", _u8L("The assistant is not connected."));
            return;
        }
        set_status("streaming");
        const std::string text = Mcp::arg_string(payload, "text");
        request("session/prompt",
                {{"sessionId", m_session_id}, {"prompt", json::array({json{{"type", "text"}, {"text", text}}})}},
                [this, alive = m_alive](const json &reply) {
                    if (!alive->load())
                        return;
                    set_status(reply.value("stopReason", "end_turn") == "cancelled" ? "stopped" : "ready");
                });
    } else if (command == "cancel") {
        if (!m_session_id.empty())
            notify("session/cancel", {{"sessionId", m_session_id}});
    } else if (command == "config") {
        request("session/set_config_option",
                {{"sessionId", m_session_id}, {"configId", Mcp::arg_string(payload, "id")}, {"value", Mcp::arg_string(payload, "value")}},
                [this, alive = m_alive](const json &reply) {
                    if (!alive->load())
                        return;
                    m_config_options = reply.value("configOptions", json::array());
                    if (reply.contains("_meta"))
                        m_agent = reply["_meta"].value("pi", json::object());
                    send({{"command", "session"}, {"agent", m_agent}, {"configOptions", m_config_options}});
                });
    } else if (command == "history") {
        fetch_history();
    } else if (command == "load") {
        // The conversation a project had: the page is shown it again as the adapter replays it.
        send({{"command", "clear"}});
        m_session_id = Mcp::arg_string(payload, "sessionId");
        remember_session(m_session_id);
        if (m_process && m_process->running())
            start_session(true);
        else
            ensure_started();
    } else if (command == "new") {
        send({{"command", "clear"}});
        m_session_id.clear();
        remember_session("");
        if (m_process && m_process->running())
            start_session(false);
        else
            ensure_started();
    } else if (command == "approval") {
        // The approval gate comes with the server's approval policy (docs/HLSD/assistant-panel.md).
        send({{"command", "approval_decided"}, {"id", Mcp::arg_string(payload, "id")}, {"decision", "refuse"}});
    }
}

// ---- the adapter ------------------------------------------------------------------------------------------------------

bool AssistantPanel::ensure_started()
{
    if (!enabled())
        return false;
    if (m_process && m_process->running()) {
        if (m_session_id.empty())
            start_session(true);
        return true;
    }
    // The adapter's command line: a program and its arguments, as the person wrote them.
    std::vector<std::string> words;
    try {
        for (std::string &word : boost::program_options::split_unix(preference("assistant_adapter", kDefaultAdapter)))
            words.push_back(expand_user(word));
    } catch (const std::exception &) {
        words.clear();
    }
    if (words.empty()) {
        set_status("error", _u8L("No assistant adapter is set (Preferences > Assistant)."));
        return false;
    }
    set_status("starting");
    std::string error;
    const fs::path exe = fs::path(words.front());
    std::vector<std::string> args(words.begin() + 1, words.end());
    const bool ok = m_process->start(
        exe, args, fs::path(workdir()), adapter_env(),
        [this, alive = m_alive](const json &message) {
            // The reader thread: the UI thread handles it, if the panel lives.
            wxGetApp().CallAfter([this, alive, message] {
                if (alive->load())
                    on_message(message);
            });
        },
        [this, alive = m_alive](int code, const std::string &tail) {
            wxGetApp().CallAfter([this, alive, code, tail] {
                if (alive->load())
                    on_exit(code, tail);
            });
        },
        error);
    if (!ok) {
        set_status("error", error);
        send({{"command", "notice"}, {"level", "error"}, {"text", error}});
        return false;
    }
    request("initialize", {{"protocolVersion", 1}, {"clientCapabilities", json::object()}}, [this, alive = m_alive](const json &) {
        if (alive->load())
            start_session(true);
    });
    return true;
}

void AssistantPanel::start_session(bool resume)
{
    // The project's remembered conversation, resumed when there is one.
    if (resume && m_session_id.empty())
        m_session_id = remembered_session();
    const json servers = mcp_servers();
    const bool load    = resume && !m_session_id.empty();
    if (!load)
        m_session_id.clear();
    request(load ? "session/load" : "session/new",
            {{"sessionId", m_session_id},
             {"cwd", workdir()},
             {"mcpServers", servers},
             {"systemPrompt", {{"content", json::array({json{{"type", "text"}, {"text", "You are the lab's slicer assistant inside OrcaSlicer. Answer in the person's language, briefly."}}})}}}},
            [this, alive = m_alive](const json &reply) {
                if (!alive->load())
                    return;
                m_session_id     = reply.value("sessionId", std::string());
                m_config_options = reply.value("configOptions", json::array());
                m_agent          = reply.contains("_meta") ? reply["_meta"].value("pi", json::object()) : json::object();
                remember_session(m_session_id);
                send({{"command", "session"}, {"agent", m_agent}, {"configOptions", m_config_options}, {"undo", nullptr}});
                set_status("ready");
            });
}

void AssistantPanel::request(const std::string &method, json params, std::function<void(const json &)> done)
{
    if (!m_process || !m_process->running()) {
        done(json{{"error", "the adapter is not running"}});
        return;
    }
    const int id   = m_next_id++;
    m_pending[id]  = std::move(done);
    json message   = {{"jsonrpc", "2.0"}, {"id", id}, {"method", method}, {"params", params}};
    if (!m_process->send(message)) {
        m_pending.erase(id);
        set_status("error", _u8L("The assistant stopped answering."));
    }
}

void AssistantPanel::notify(const std::string &method, json params)
{
    if (m_process && m_process->running())
        m_process->send({{"jsonrpc", "2.0"}, {"method", method}, {"params", params}});
}

void AssistantPanel::on_message(const json &message)
{
    if (message.contains("id") && message.at("id").is_number_integer()) {
        const auto it = m_pending.find(message.at("id").get<int>());
        if (it == m_pending.end())
            return;
        std::function<void(const json &)> done;
        done.swap(it->second);
        m_pending.erase(it);
        if (message.contains("error"))
            done(json{{"error", message["error"].value("message", std::string("the adapter refused the request"))}});
        else
            done(message.value("result", json::object()));
        return;
    }
    // A notification: what the adapter streams about the conversation reaches the page as it comes.
    if (message.value("method", std::string()) == "session/update" && message.contains("params"))
        send({{"command", "update"}, {"update", message["params"].value("update", json::object())}});
}

void AssistantPanel::on_exit(int code, const std::string &tail)
{
    for (auto &[id, done] : m_pending)
        done(json{{"error", "the adapter ended"}});
    m_pending.clear();
    // The session stays remembered for the project: the next start resumes it.
    const bool failed = code != 0 && code != -1;
    set_status(failed ? "error" : "stopped", failed ? format(_u8L("The assistant ended (code %1%)."), code) : std::string());
    if (!tail.empty())
        send({{"command", "notice"}, {"level", "warning"}, {"text", tail}});
}

// ---- what the adapter is given -----------------------------------------------------------------------------------------

std::string AssistantPanel::workdir() const
{
    std::string dir = expand_user(preference("assistant_workdir", ""));
    if (dir.empty()) {
        // The project's folder, else the person's documents.
        if (Plater *plater = wxGetApp().plater(); plater != nullptr && !plater->get_project_filename().empty())
            dir = fs::path(into_path(plater->get_project_filename())).parent_path().string();
        else
            dir = into_u8(wxStandardPaths::Get().GetDocumentsDir());
    }
    return dir;
}

json AssistantPanel::mcp_servers() const
{
    json servers = json::array();
    if (Mcp::McpEndpoint *endpoint = wxGetApp().mcp_endpoint(); endpoint != nullptr && endpoint->serving())
        servers.push_back({{"name", "orcaslicer"},
                           {"url", "http://127.0.0.1:" + std::to_string(endpoint->port()) + "/mcp"},
                           {"headers", {{"Authorization", "Bearer " + endpoint->token()}}}});
    return servers;
}

std::map<std::string, std::string> AssistantPanel::adapter_env() const
{
    // Each is set only when the person's environment does not carry it: a shell may override the defaults.
    const std::pair<const char *, std::string> wanted[] = {
        {"VIBECAD_APP", "orcaslicer"},
        {"VIBECAD_PROMPT_FILES", expand_user(preference("assistant_prompt_files", kDefaultPromptFiles))},
        {"VIBECAD_SESSIONS_DIR", expand_user(preference("assistant_sessions_dir", kDefaultSessionsDir))},
        {"VIBECAD_SESSION_NAME", "OrcaSlicer"},
        {"VIBECAD_MCP_DESCRIPTION", "OrcaSlicer, the open slicer: projects, plates, presets, slicing, export."},
        {"VIBECAD_ACP_PROFILE", "lab"},
        {"MESH_ALIAS", preference("assistant_mesh_alias", kDefaultMeshAlias)},
    };
    std::map<std::string, std::string> env;
    for (const auto &[key, value] : wanted)
        if (std::getenv(key) == nullptr)
            env[key] = value;
    // The adapter runs `pi` and `node` by name, and an app started from the desktop has the bare PATH: the tool
    // folders come last, the preference's first among them.
    std::string path = boost::this_process::environment()["PATH"].to_string();
    auto              append = [&path](const std::string &dir) {
        if (dir.empty() || (":" + path + ":").find(":" + dir + ":") != std::string::npos)
            return;
        path += path.empty() ? dir : ":" + dir;
    };
    for (const std::string &dir : boost::program_options::split_unix(preference("assistant_path", "")))
        append(expand_user(dir));
    const fs::path home = fs::path(into_u8(wxGetHomeDir()));
    append("/opt/homebrew/bin");
    append("/usr/local/bin");
    std::vector<std::string> nodes;
    boost::system::error_code    ec;
    if (fs::exists(home / ".nvm" / "versions" / "node", ec))
        for (const fs::directory_entry &entry : fs::directory_iterator(home / ".nvm" / "versions" / "node"))
            if (entry.is_directory())
                nodes.push_back((entry.path() / "bin").string());
    std::sort(nodes.begin(), nodes.end());   // the newest Node's folder last: it wins nothing on `node`, which the adapter names in full
    for (const std::string &dir : nodes)
        append(dir);
    if (!path.empty())
        env["PATH"] = path;
    if (Mcp::McpEndpoint *endpoint = wxGetApp().mcp_endpoint(); endpoint != nullptr && endpoint->serving())
        env["ORCA_MCP_TOKEN"] = endpoint->token();
    return env;
}

void AssistantPanel::fetch_history()
{
    request("history", {{"cwd", workdir()}, {"limit", 50}},
            [this, alive = m_alive](const json &reply) {
                if (!alive->load())
                    return;
                json sessions = json::array();
                if (reply.contains("sessions") && reply["sessions"].is_array()) {
                    // {sessionId, title, file, cwd, last, pi}, newest first; the title is the first message's first line.
                    for (const json &entry : reply["sessions"]) {
                        const std::string id = entry.value("sessionId", std::string());
                        const std::string file = entry.value("file", std::string());
                        if (id.empty())
                            continue;
                        std::string label = entry.value("title", std::string());
                        if (label.empty())
                            label = fs::path(file).filename().string();
                        sessions.push_back({{"sessionId", id}, {"path", file}, {"label", label}});
                    }
                } else
                    sessions = history_from_index();
                send({{"command", "history"}, {"sessions", sessions}});
            });
}

json AssistantPanel::history_from_index() const
{
    // The adapter's index of conversations: its id, and the file that holds it. Read as it lies; an index that
    // cannot be read lists nothing.
    json sessions = json::array();
    const fs::path index = fs::path(expand_user(preference("assistant_sessions_list", kDefaultSessionsList)));
    boost::system::error_code ec;
    if (!fs::exists(index, ec))
        return sessions;
    try {
        std::ifstream in(index.string());
        json          data;
        in >> data;
        auto add = [&sessions](const std::string &id, const json &entry) {
            const std::string file = entry.is_object() ? entry.value("file", entry.value("path", std::string())) : std::string();
            if (id.empty() || file.empty())
                return;
            sessions.push_back({{"sessionId", id}, {"path", file}, {"label", fs::path(file).filename().string()}});
        };
        if (data.is_object())
            for (auto it = data.begin(); it != data.end(); ++it)
                add(it.key(), it.value());
        else if (data.is_array())
            for (const json &entry : data)
                add(entry.value("sessionId", entry.value("id", std::string())), entry);
    } catch (const std::exception &) {
    }
    return sessions;
}

std::string AssistantPanel::remembered_session() const
{
    if (wxGetApp().app_config == nullptr)
        return {};
    const std::map<std::string, std::string> &sessions = wxGetApp().app_config->get_section("assistant_sessions");
    const auto it = sessions.find(workdir());
    return it == sessions.end() ? std::string() : it->second;
}

void AssistantPanel::remember_session(const std::string &session_id)
{
    if (wxGetApp().app_config == nullptr)
        return;
    std::map<std::string, std::string> sessions = wxGetApp().app_config->get_section("assistant_sessions");
    const std::string                   key      = workdir();
    if (session_id.empty())
        sessions.erase(key);
    else
        sessions[key] = session_id;
    wxGetApp().app_config->set_section("assistant_sessions", sessions);
}

}} // namespace Slic3r::GUI
