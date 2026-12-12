#include "AssistantPanel.hpp"

#include "AssistantProcess.hpp"
#include "3DScene.hpp"
#include "GUI.hpp"
#include "GUI_App.hpp"
#include "I18N.hpp"
#include "MainFrame.hpp"
#include "Selection.hpp"
#include "Mcp/McpEndpoint.hpp"
#include "Mcp/McpTools.hpp"
#include "Mcp/AutomationRuntime.hpp"
#include "Mcp/ScreenCapture.hpp"
#include "Mcp/WindowNames.hpp"
#include "Plater.hpp"
#include "Widgets/WebView.hpp"
#include "Widgets/WebViewHostDialog.hpp"
#include "format.hpp"
#include "libslic3r/AppConfig.hpp"
#include "libslic3r/Model.hpp"
#include "libslic3r/Utils.hpp"

#include <boost/beast/core/detail/base64.hpp>
#include <boost/filesystem/fstream.hpp>
#include <boost/filesystem/operations.hpp>
#include <boost/filesystem/path.hpp>
#include <boost/algorithm/string/trim.hpp>
#include <boost/program_options/parsers.hpp>
#include <boost/process/environment.hpp>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <cstdlib>
#include <fstream>
#include <optional>
#include <sstream>
#include <wx/app.h>
#include <wx/clipbrd.h>
#include <wx/dataobj.h>
#include <wx/filefn.h>
#include <wx/filename.h>
#include <wx/mstream.h>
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
        {"title", _u8L("Assistant")},
        // TRN Assistant pane header: the buttons listing past conversations and starting a new one.
        {"history_title", _u8L("Past conversations")},
        {"new_title", _u8L("New conversation")},
        // TRN Assistant pane: the model and the reasoning level pickers in the composer's footer.
        {"model", _u8L("Model")},
        // TRN Assistant pane: the agent's reasoning level (off, low, high…).
        {"thinking", _u8L("Reasoning")},
        // TRN Assistant pane: the buttons that attach the 3D view's capture, and what is selected in it.
        {"attach_view_title", _u8L("Attach a capture of the 3D view")},
        {"attach_selection_title", _u8L("Attach what is selected in the 3D view")},
        {"undo_title", _u8L("Undo the last message and what the agent did for it")},
        {"stop_title", _u8L("Stop")},
        {"send_title", _u8L("Send")},
        {"remove", _u8L("Remove")},
        // TRN Assistant pane: the message box.
        {"placeholder", _u8L("Ask about the plate, a setting, a print… (Enter sends, Shift+Enter breaks the line, Esc stops)")},
        // TRN Assistant pane: the chips above the message box.
        {"view_chip", _u8L("3D view")},
        {"selection_chip", _u8L("Selection · %s")},
        // TRN Assistant pane: the introduction of an empty conversation.
        {"intro", _u8L("I am the lab's printing assistant: I work on the open project with OrcaSlicer's own commands — import, presets, settings, orientation, slicing, exports — and I show you what I do.\n\n**Nothing goes to a printer, and no file is written over, without your approval here.**\n\nAsk about the plate below. Attach the 3D view (📷) or what is selected (⌖) when your question is about them.")},
        // TRN Assistant pane: the status line while the agent works, with the turn's clock.
        {"status_starting", _u8L("Starting…")},
        {"status_streaming", _u8L("Working %s")},
        {"stopping", _u8L("Stopping…")},
        {"status_ready", _u8L("Ready")},
        {"status_stopped", _u8L("Stopped")},
        {"status_error", _u8L("Error")},
        {"capturing", _u8L("Capturing the 3D view…")},
        // TRN Assistant pane: a run of consecutive tool calls (it folds into one line once done).
        // TRN %s is a number of tool calls.
        {"actions", _u8L("%s action(s)")},
        {"actions_running", _u8L("Working")},
        // TRN %s is a number of failed tool calls.
        {"with_errors", _u8L("%s failed")},
        {"no_output", _u8L("(no result)")},
        // TRN %s is a number of messages waiting for the agent.
        {"queued", _u8L("%s queued")},
        {"queued_attachments", _u8L("(with attachments)")},
        {"history", _u8L("Conversations")},
        {"new", _u8L("New")},
        {"thought", _u8L("Reasoning")},
        {"approve", _u8L("Approve")},
        {"refuse", _u8L("Refuse")},
        {"approved", _u8L("Approved")},
        {"refused", _u8L("Refused")},
        {"no_history", _u8L("No conversation yet")},
        // TRN Assistant pane: the row shown while the model thinks, after the person's message or a call's result.
        {"thinking", _u8L("The model is thinking…")},
        // TRN Assistant pane: the status line names the agent's reasoning level; %s is the level.
        {"reasoning_level", _u8L("· reasoning %s")},
        // TRN Assistant pane: the microphone button (a dictation program records and transcribes into the box).
        {"dictation_start", _u8L("Dictate")},
        {"dictation_stop", _u8L("Stop dictation")},
        {"dictation_transcribing", _u8L("Transcribing…")},
        // TRN Assistant pane: the dictation program failed; %s is its message.
        {"dictation_error", _u8L("Dictation: %s")},
        // TRN Assistant pane: the copy buttons under an answer and a tool's result.
        {"copy", _u8L("Copy")},
        {"copied", _u8L("Copied")},
        {"copy_result", _u8L("Copy result")},
        {"copy_short", _u8L("Copy")},
        // TRN Assistant pane: the ⓘ button and what it lists about the agent.
        {"info_title", _u8L("About the agent")},
        {"info_agent", _u8L("Agent")},
        {"info_alias", _u8L("Mesh alias")},
        // TRN %s is a list of room names.
        {"info_rooms", _u8L("Rooms: %s")},
        {"info_model", _u8L("Model")},
        {"info_session", _u8L("ACP session")},
        {"info_pi_session", _u8L("Pi session")},
        {"info_pi_file", _u8L("Session file")},
        {"info_server", _u8L("OrcaSlicer MCP server")},
        {"info_adapter", _u8L("Adapter")},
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

AssistantPanel::AssistantPanel() : m_alive(std::make_shared<std::atomic<bool>>(true)), m_process(std::make_unique<AssistantProcess>()), m_dictation(std::make_unique<AssistantProcess>())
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
    if (m_dictation)
        m_dictation->stop(1);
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
        // The message: its text, then the capture of the 3D view the person attached, as a picture.
        json blocks = json::array({json{{"type", "text"}, {"text", Mcp::arg_string(payload, "text")}}});
        if (payload.contains("view") && payload["view"].is_object() && payload["view"].value("data", std::string()).size() > 0)
            blocks.push_back({{"type", "image"}, {"data", payload["view"]["data"]}, {"mimeType", payload["view"].value("mimeType", "image/jpeg")}});
        request("session/prompt",
                {{"sessionId", m_session_id}, {"prompt", blocks}},
                [this, alive = m_alive](const json &reply) {
                    if (!alive->load())
                        return;
                    if (reply.contains("error")) {
                        set_status("error", reply.value("error", std::string("the prompt was refused")));
                        return;
                    }
                    set_status(reply.value("stopReason", "end_turn") == "cancelled" ? "stopped" : "ready");
                });
    } else if (command == "cancel") {
        if (!m_session_id.empty())
            notify("session/cancel", {{"sessionId", m_session_id}});
        // The agent's turn ends; the work it started in the app (a slice, an export) goes on unless it is stopped too.
        cancel_agent_jobs();
    } else if (command == "dictate") {
        const std::string action = Mcp::arg_string(payload, "action");
        if (action == "start")
            dictation_start();
        else if (action == "stop")
            dictation_stop(false);
        else if (action == "cancel")
            dictation_stop(true);
    } else if (command == "config") {
        request("session/set_config_option",
                {{"sessionId", m_session_id}, {"configId", Mcp::arg_string(payload, "id")}, {"value", Mcp::arg_string(payload, "value")}},
                [this, alive = m_alive](const json &reply) {
                    if (!alive->load())
                        return;
                    m_config_options = reply.value("configOptions", json::array());
                    if (reply.contains("_meta"))
                        m_agent = reply["_meta"].value("pi", json::object());
                    send(session_payload(false));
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
    } else if (command == "attach_view") {
        attach_view();
    } else if (command == "copy") {
        // The page's clipboard is the app's: a text the person copies goes through the app's clipboard.
        const std::string text = Mcp::arg_string(payload, "text");
        if (!text.empty() && wxTheClipboard != nullptr && wxTheClipboard->Open()) {
            wxTheClipboard->SetData(new wxTextDataObject(from_u8(text)));
            wxTheClipboard->Close();
        }
    } else if (command == "selection") {
        int         count = 0;
        const json  selection = selection_description(count);
        json reply  = {{"command", "selection"}, {"count", count}, {"text", selection}};
        if (payload.value("attach", false))
            reply["attach"] = true;
        send(reply);
    }
}

// ---- the app's work under the agent's turn --------------------------------------------------------------------------

// Stops the jobs the agent started and left running (a slice, an export), as Stop asks: the person's own jobs stay.
void AssistantPanel::cancel_agent_jobs()
{
    Mcp::AutomationRuntime *runtime = wxGetApp().automation_if_started();
    if (runtime == nullptr)
        return;
    // The operations running (a slice, an export started by a call): stopped as job_cancel stops them.
    for (const std::string &id : runtime->jobs().running_operations())
        runtime->cancel_operations_of(id);
}

// ---- dictation --------------------------------------------------------------------------------------------------------

// The dictation program (pi-voice-stt by default): it records the microphone until a line comes on its stdin, then
// transcribes, one JSON object a line on its stdout ({"recording":true}, {"transcribing":true}, {"text":"…"}, {"error":"…"}).
std::vector<std::string> AssistantPanel::dictation_command() const
{
    std::vector<std::string> words;
    try {
        for (std::string &word : boost::program_options::split_unix(preference("assistant_dictation_command", "pi-voice-stt dictate")))
            words.push_back(expand_user(word));
    } catch (const std::exception &) {
        words.clear();
    }
    if (words.empty())
        words.push_back("pi-voice-stt");
    return words;
}

void AssistantPanel::dictation_start()
{
    if (m_dictation && m_dictation->running())
        return;
    const std::vector<std::string> words = dictation_command();
    std::string                     error;
    const fs::path                 exe = fs::path(resolve_program(words.front()));
    const std::vector<std::string> args(words.begin() + 1, words.end());
    m_dictation->start(
        exe, args, fs::path(workdir()), adapter_env(),
        [this, alive = m_alive](const json &message) {
            wxGetApp().CallAfter([this, alive, message] {
                if (!alive->load())
                    return;
                if (message.value("recording", false))
                    send({{"command", "dictation"}, {"state", "recording"}});
                else if (message.value("transcribing", false))
                    send({{"command", "dictation"}, {"state", "transcribing"}});
                else if (message.contains("text")) {
                    m_dictation_text = true;
                    send({{"command", "dictation"}, {"state", "idle"}, {"text", message.value("text", std::string())}});
                } else if (message.contains("error"))
                    send({{"command", "dictation"}, {"state", "idle"}, {"error", message.value("error", std::string())}});
            });
        },
        // Its end: what it wrote that was not JSON is an error only when no transcript came.
        [this, alive = m_alive](int, const std::string &tail) {
            wxGetApp().CallAfter([this, alive, tail] {
                if (!alive->load())
                    return;
                const bool failed = !std::exchange(m_dictation_text, false);
                send({{"command", "dictation"}, {"state", "idle"}, {"error", failed ? tail : std::string()}});
            });
        },
        error);
    if (!error.empty())
        send({{"command", "dictation"}, {"state", "idle"}, {"error", error}});
}

// Ends the recording: a line on the program's stdin asks for the transcript; `cancel` kills it with no transcript.
void AssistantPanel::dictation_stop(bool cancel)
{
    if (m_dictation == nullptr || !m_dictation->running())
        return;
    if (cancel) {
        m_dictation->stop(1);
        return;
    }
    m_dictation->send(json{{"op", "stop"}});
}

// A capture of the Prepare view's 3D canvas, as a JPEG under 1600 px on its long side (what the agent needs to see
// the model), in base64: the picture the person attaches to a message.
void AssistantPanel::attach_view()
{
    Plater *plater = wxGetApp().plater();
    if (plater == nullptr || plater->get_view3D_canvas3D() == nullptr)
        return;
    std::string error;
    const std::optional<Mcp::Capture> capture = Mcp::capture_canvas(*plater->get_view3D_canvas3D(), error);
    if (!capture || !capture->image.IsOk()) {
        send({{"command", "attached_view"}, {"data", nullptr}});
        send({{"command", "notice"}, {"level", "error"}, {"text", error.empty() ? std::string("The 3D view could not be captured") : error}});
        return;
    }
    wxImage image = capture->image;
    const long side = std::max(image.GetWidth(), image.GetHeight());
    if (side > 1600)
        image.Rescale(image.GetWidth() * 1600 / side, image.GetHeight() * 1600 / side, wxIMAGE_QUALITY_HIGH);
    wxMemoryOutputStream stream;
    image.SetOption(wxIMAGE_OPTION_QUALITY, 85);
    if (!image.SaveFile(stream, wxBITMAP_TYPE_JPEG)) {
        send({{"command", "attached_view"}, {"data", nullptr}});
        send({{"command", "notice"}, {"level", "error"}, {"text", "The capture could not be encoded"}});
        return;
    }
    const std::string jpeg(static_cast<const char *>(stream.GetOutputStreamBuffer()->GetBufferStart()), stream.GetSize());
    std::string encoded(boost::beast::detail::base64::encoded_size(jpeg.size()), '\0');
    encoded.resize(boost::beast::detail::base64::encode(&encoded[0], jpeg.data(), jpeg.size()));
    send({{"command", "attached_view"}, {"data", encoded}, {"mimeType", "image/jpeg"}, {"width", image.GetWidth()}, {"height", image.GetHeight()}});
}

// What is selected in the 3D view, in the agent's words: the parts one a line when parts are selected, else the
// objects with their instances. Empty with nothing selected; `count` counts the lines.
std::string AssistantPanel::selection_description(int &count) const
{
    count = 0;
    Plater *plater = wxGetApp().plater();
    if (plater == nullptr)
        return {};
    const Selection &selection = plater->get_selection();
    const Model &    model      = plater->model();
    if (selection.is_empty() || selection.is_wipe_tower())
        return {};
    const auto in_model = [&model](int object) { return object >= 0 && std::size_t(object) < model.objects.size(); };
    std::string out;
    const bool  parts = selection.get_mode() == Selection::Volume && !selection.is_single_full_instance() && !selection.is_multiple_full_instance() &&
                        !selection.is_single_full_object() && !selection.is_multiple_full_object();
    if (parts) {
        for (unsigned int index : selection.get_volume_idxs()) {
            const GLVolume *volume = selection.get_volume(index);
            if (volume == nullptr || volume->is_wipe_tower || !in_model(volume->object_idx()))
                continue;
            const ModelObject *object = model.objects[std::size_t(volume->object_idx())];
            const ModelVolume *part   = volume->volume_idx() >= 0 && std::size_t(volume->volume_idx()) < object->volumes.size() ? object->volumes[std::size_t(volume->volume_idx())] : nullptr;
            out += format(_u8L("object %1% '%2%' (instance %3%)"), volume->object_idx(), object->name, volume->instance_idx());
            if (part != nullptr)
                out += format(_u8L(", part %1% '%2%'"), volume->volume_idx(), part->name);
            out += "\n";
            ++count;
        }
    } else {
        for (const auto &[object, instances] : selection.get_content()) {
            if (!in_model(object))
                continue;
            const bool whole = instances.size() == model.objects[std::size_t(object)]->instances.size();
            out += format(_u8L("object %1% '%2%' (instances: %3%)"), object, model.objects[std::size_t(object)]->name, whole ? std::string("all") : std::to_string(instances.size())) + "\n";
            ++count;
        }
    }
    return out;
}

// What the page knows of the session: the agent (its Pi session, mesh alias, model), the ACP session, the app's server
// address (never its token), the adapter and what it calls itself.
json AssistantPanel::session_payload(bool with_undo) const
{
    json servers = mcp_servers();
    json payload = {{"command", "session"},
                    {"agent", m_agent},
                    {"configOptions", m_config_options},
                    {"sessionId", m_session_id},
                    {"serverUrl", servers.is_array() && !servers.empty() ? servers[0].value("url", std::string()) : std::string()},
                    {"adapter", preference("assistant_adapter", kDefaultAdapter)},
                    {"agentName", m_adapter_info}};
    if (with_undo)
        payload["undo"] = nullptr;
    return payload;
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
    const fs::path exe = fs::path(resolve_program(words.front()));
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
    request("initialize", {{"protocolVersion", 1}, {"clientCapabilities", json::object()}}, [this, alive = m_alive](const json &reply) {
        if (!alive->load())
            return;
        // What the adapter calls itself: "vibecad-pi 0.1.0 (Pi (vibecad))".
        const json info = reply.value("agentInfo", json::object());
        m_adapter_info  = info.value("name", std::string()) + (info.contains("version") ? " " + info.value("version", std::string()) : std::string()) +
                         (info.contains("title") ? " (" + info.value("title", std::string()) + ")" : std::string());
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
            [this, alive = m_alive, load](const json &reply) {
                if (!alive->load())
                    return;
                if (reply.contains("error")) {
                    const std::string message = reply.value("error", std::string("the adapter refused the request"));
                    if (load) {
                        // The remembered conversation is gone (the adapter forgets old ones): a new one starts.
                        m_session_id.clear();
                        remember_session("");
                        send({{"command", "notice"}, {"level", "warning"}, {"text", _u8L("The earlier conversation could not be resumed; a new one starts.")}});
                        start_session(false);
                        return;
                    }
                    set_status("error", message);
                    send({{"command", "notice"}, {"level", "error"}, {"text", message}});
                    return;
                }
                m_session_id     = reply.value("sessionId", std::string());
                m_config_options = reply.value("configOptions", json::array());
                m_agent          = reply.contains("_meta") ? reply["_meta"].value("pi", json::object()) : json::object();
                remember_session(m_session_id);
                send(session_payload(true));
                set_status("ready");
                // The reasoning level the person chose for the pane (a level remembered from another chat, such as
                // "max", answers in minutes between two calls): asked of the agent unless it is the current one.
                const std::string level = preference("assistant_thinking", "medium");
                if (!level.empty() && m_agent.value("thinking", std::string()) != level)
                    request("session/set_config_option", {{"sessionId", m_session_id}, {"configId", "thinkingLevel"}, {"value", level}},
                            [this, alive = m_alive](const json &reply) {
                                if (!alive->load() || reply.contains("error"))
                                    return;
                                m_config_options = reply.value("configOptions", json::array());
                                if (reply.contains("_meta"))
                                    m_agent = reply["_meta"].value("pi", json::object());
                                send(session_payload(false));
                            });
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
        // The reasoning level the agent starts with: the person's Pi may have left "max", which answers in minutes.
        {"VIBECAD_THINKING", preference("assistant_thinking", "medium")},
        {"MESH_ALIAS", preference("assistant_mesh_alias", kDefaultMeshAlias)},
    };
    std::map<std::string, std::string> env;
    for (const auto &[key, value] : wanted)
        if (std::getenv(key) == nullptr)
            env[key] = value;
    const std::string path = tool_path();
    if (!path.empty())
        env["PATH"] = path;
    if (Mcp::McpEndpoint *endpoint = wxGetApp().mcp_endpoint(); endpoint != nullptr && endpoint->serving())
        env["ORCA_MCP_TOKEN"] = endpoint->token();
    return env;
}

// The PATH the pane's children get: this process's, then the tool folders a desktop-started app lacks. The
// adapter runs `pi` and `node` by name, and the dictation program is a Node script.
std::string AssistantPanel::tool_path() const
{
    std::string              path = boost::this_process::environment()["PATH"].to_string();
    auto                     append = [&path](const std::string &dir) {
        if (dir.empty() || (":" + path + ":").find(":" + dir + ":") != std::string::npos)
            return;
        path += path.empty() ? dir : ":" + dir;
    };
    for (const std::string &dir : boost::program_options::split_unix(preference("assistant_path", "")))
        append(expand_user(dir));
    const fs::path home = fs::path(into_u8(wxGetHomeDir()));
    append("/opt/homebrew/bin");
    append("/usr/local/bin");
    append((home / ".local" / "bin").string());          // pi-voice-stt, the dictation program
    append((home / ".hermes" / "node" / "bin").string()); // the Node the lab's adapter runs on
    std::vector<std::string>  nodes;
    boost::system::error_code ec;
    if (fs::exists(home / ".nvm" / "versions" / "node", ec))
        for (const fs::directory_entry &entry : fs::directory_iterator(home / ".nvm" / "versions" / "node"))
            if (entry.is_directory())
                nodes.push_back((entry.path() / "bin").string());
    std::sort(nodes.begin(), nodes.end()); // the newest Node's folder last
    for (const std::string &dir : nodes)
        append(dir);
    return path;
}

// A program named on a command line: a path as it is (its `~` expanded); a bare name, looked up in the children's PATH.
std::string AssistantPanel::resolve_program(const std::string &program) const
{
    const std::string expanded = expand_user(program);
    if (expanded.find('/') != std::string::npos)
        return expanded;
    boost::system::error_code ec;
    std::string               path = tool_path(), dir;
    std::stringstream         dirs(path);
    while (std::getline(dirs, dir, ':')) {   // the PATH's separator on every platform the pane builds it for
        if (dir.empty())
            continue;
        const fs::path candidate = fs::path(dir) / expanded;
        if (fs::exists(candidate, ec))
            return candidate.string();
    }
    return expanded;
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
