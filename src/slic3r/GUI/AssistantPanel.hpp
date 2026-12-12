#pragma once

#include <nlohmann/json.hpp>

#include <atomic>
#include <functional>
#include <map>
#include <memory>
#include <string>

namespace Slic3r { namespace GUI {

class AssistantPane;
class AssistantProcess;

// The Assistant pane: a dock pane on the right of the 3D view where a Pi agent drives the app through its MCP server
// at a person's request (docs/HLSD/assistant-panel.md). Its page shows the conversation and sends the person's
// messages and decisions; the panel runs the adapter (AssistantProcess), speaks ACP to it, forwards its notifications
// to the page and gives it the server's URL and token, which never reach the page. One per app, owned by GUI_App, so
// it outlives the pane, which a main-window rebuild destroys and the panel builds again. The pane and everything in
// it are hidden from the automation tools. Nothing of it exists while the `assistant_enabled` preference is off.
// UI thread, except the adapter's reader thread, whose messages arrive through CallAfter.
class AssistantPanel
{
public:
    AssistantPanel();
    ~AssistantPanel();
    AssistantPanel(const AssistantPanel &)            = delete;
    AssistantPanel &operator=(const AssistantPanel &) = delete;

    // Whether the person turned the pane on (Preferences > General > AI features).
    static bool enabled();

    // Hides the pane when it is on screen, else shows it, as View > Assistant does.
    void toggle();
    // Builds the pane on first use and shows it, selecting Prepare when the pane is docked and the current tab is
    // neither Prepare nor Preview. Starts the app's MCP endpoint when it is off: the agent needs it.
    void show();
    // The pane's window is shown on screen.
    bool on_screen() const;

    // MainFrame::shutdown(), before the dock panes go: the pane goes and the adapter is stopped.
    void main_window_closing();
    // The end of GUI_App::recreate_GUI(): the pane comes back if it was on screen, once the old main window is deleted.
    void main_window_rebuilt();
    // The app closes: the adapter goes before the endpoint it talks to.
    void shutdown();

private:
    friend class AssistantPane;

    void        pane_destroyed(AssistantPane *pane);
    // The page → the host.
    void        handle(const nlohmann::json &payload);
    // The host → the page, once the page has loaded (queued until then).
    void        send(const nlohmann::json &payload);
    void        set_status(const std::string &state, const std::string &text = {});

    // The adapter.
    bool        ensure_started();
    void        start_session(bool resume);
    void        request(const std::string &method, nlohmann::json params, std::function<void(const nlohmann::json &)> done);
    void        notify(const std::string &method, nlohmann::json params);
    void        on_message(const nlohmann::json &message);
    void        on_exit(int code, const std::string &tail);

    // What the adapter is given.
    std::string                        workdir() const;
    nlohmann::json                     mcp_servers() const;
    std::map<std::string, std::string> adapter_env() const;
    // The PATH the pane's children get (the app's, then the tool folders), and a command line's program resolved on it.
    std::string                        tool_path() const;
    std::string                        resolve_program(const std::string &program) const;
    // A capture of the 3D view for the message (the page's View button): a JPEG in base64, or a notice.
    void                               attach_view();
    // What is selected in the 3D view, one object or part a line, in the agent's words; `count` its lines.
    std::string                        selection_description(int &count) const;
    // Stops the jobs the agent left running in the app (a slice, an export): what Stop asks beyond the agent's turn.
    void                               cancel_agent_jobs();
    // The dictation program, started by the page's microphone button; it records until a line comes on its stdin.
    std::vector<std::string>           dictation_command() const;
    void                               dictation_start();
    void                               dictation_stop(bool cancel);
    // What the page knows of the session, as its ⓘ shows it.
    nlohmann::json                     session_payload(bool with_undo) const;
    // The adapter's conversations for this app (`history`, a method of its own), newest first as the page lists them;
    // an adapter without the method is answered from its index file.
    void                               fetch_history();
    nlohmann::json                     history_from_index() const;
    // The session remembered for the project open now (AppConfig, by project path).
    std::string                        remembered_session() const;
    void                               remember_session(const std::string &session_id);

    std::shared_ptr<std::atomic<bool>>     m_alive;
    AssistantPane *                         m_pane = nullptr;
    std::unique_ptr<AssistantProcess>       m_process;
    // The dictation program while it records or transcribes, and whether its transcript came.
    std::unique_ptr<AssistantProcess>       m_dictation;
    bool                                    m_dictation_text = false;
    bool                                    m_wanted         = false;
    // The main window was rebuilt and the pane is wanted back: built at the next idle.
    bool                                    m_rebuild_pending = false;
    bool                                    m_page_ready     = false;
    std::vector<nlohmann::json>             m_queued;
    std::string                             m_session_id;
    nlohmann::json                          m_agent = nlohmann::json::object();
    nlohmann::json                          m_config_options = nlohmann::json::array();
    int                                     m_next_id        = 1;
    std::map<int, std::function<void(const nlohmann::json &)>> m_pending;
    // What the adapter calls itself (its initialize reply).
    std::string                             m_adapter_info;
    std::string                             m_status_state;
    std::string                             m_status_text;
};

}} // namespace Slic3r::GUI
