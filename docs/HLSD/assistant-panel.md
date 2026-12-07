# Assistant pane

The Assistant pane is where a Pi agent drives OrcaSlicer through the app's own MCP server at a person's
request: the person writes in the pane, the agent works on the open project with the server's commands, and
the pane shows what it says and does as it happens — text, thoughts, tool calls with their arguments and
result, screenshots — and lets the person stop it, approve what reaches beyond the project, take a message
back, and resume a project's conversation where it left off. Agents on the lab's Pi Mesh reach the same agent,
so the CAD agent's `print_job` lands in the pane as a message from a peer and starts a turn.

The server itself, its commands, guards, jobs and journal are in [mcp-server.md](mcp-server.md) and
[mcp-tools.md](mcp-tools.md). This document is the pane: the child process it drives, the page it shows, the
approval gate it adds to the server, the undo it keeps per message, and the sessions it resumes.

## Terms

- **Adapter**: the program the pane runs as a child process, `vibecad-acp.mjs` (the lab's, outside this
  repository), which starts a Pi agent in RPC mode with the app's MCP server registered, and speaks ACP
  (Agent Client Protocol) over its stdin and stdout: one JSON-RPC message per line.
- **Turn**: one run of the agent, started by the person's prompt or by a peer's message, ending with
  `turn_ended` or the reply to the prompt (`stopReason`).
- **Message**: what the person sends; it owns the turn it starts and the changes that turn made.
- **Approval**: a person's click in the pane on a call the server refuses to run on an agent's word alone.
- **Session**: the agent's conversation, kept by the adapter under the sessions folder as a Pi session file,
  named by the id `session/new` returns; `session/load` resumes it and replays it into the pane.

## Architecture

```
 person ──types──▶ AssistantPane (dock pane: wxWebView on resources/web/dialog/Assistant)
                      │ page → host: postMessage(payload)      host → page: HandleStudio(payload)
                      ▼
                AssistantPanel (one per app, GUI_App-owned)  ──▶ AssistantTurnLog (undo per message)
                      │ JSON-RPC lines (stdin/stdout), reader thread → CallAfter
                      ▼
                AssistantProcess ──child──▶ node vibecad-acp.mjs ──▶ pi --mode rpc (Pi, tools mcp__orcaslicer__*)
                                                                                 │ HTTP + bearer token
                                                                                 ▼
                                                                   McpEndpoint ──▶ McpCore ──▶ ApprovalPolicy
                                                                                                  (gate) ──▶ commands
```

| Component | Its job | Code |
|---|---|---|
| `AssistantPanel` | Owns the pane and the process: shows and hides the pane (View > Assistant), builds the adapter's environment and the `session/new` request (the server's URL and token, the working folder, the prompt files), keeps the session id per project, tracks the turn's changes for the undo, decides approvals the person clicks, and rebuilds the pane after a language change | `GUI/AssistantPanel.cpp` |
| `AssistantPane` | A `wxPanel` named `kHiddenFromAutomation` holding the web view `WebViewHostDialog::create_pane_web_view` makes on the bundled page; delivers the page's messages to the panel and the panel's payloads to the page | `GUI/AssistantPanel.cpp` |
| `AssistantProcess` | Runs the adapter with `boost::process` and two pipes; frames JSON-RPC (a line per message), matches replies to requests, hands notifications to the panel on the UI thread, and ends the child at shutdown or when the pane goes | `GUI/Mcp/AssistantProcess.cpp` |
| The page | The conversation as the person sees it: messages, streaming text, folded thoughts, collapsible tool cards, peer messages ("From @x"), approval cards, agent info, the input (Enter sends, Shift+Enter breaks the line, Esc stops), a queue of messages typed while the agent works, Stop, past sessions | `resources/web/dialog/Assistant/` |
| `ApprovalPolicy` | The gate inside the core: the commands whose call by an agent waits for a person, the wait itself, and the decision | `libslic3r_automation` (`Mcp/ApprovalPolicy.*`), used by `McpCore` |
| `AssistantTurnLog` | What a message changed, to take it back in one step | `GUI/Mcp/AssistantTurnLog.*` |

The pane follows the Agent Activity pane's design (one per app, owned by `GUI_App`, built on first use, hidden
from automation, a web page in a dock pane, `Plater::show_dock_pane`), because the constraints are the same: the
pane must outlive the main window a language change rebuilds, no tool may act in it, and a conversation with
rich text, cards and approvals is a page, not a stack of native widgets.

## The child process

The adapter is a program of the lab's, found by the `assistant_adapter` preference (its default is the
lab's Node 22 and `vibecad-acp.mjs`); the pane never contains agent code. It gets its configuration from the
environment the panel builds — the app name (`VIBECAD_APP=orcaslicer`, which names the tools
`mcp__orcaslicer__*`), the prompt files (the agent's instructions and its skill), the sessions folder, the
session name, the mesh alias and rooms — and from `session/new`: the working folder, the system note and the
MCP server as `{name, url, headers}`, the URL and bearer token of the endpoint running in this process. The
token is built here and never crosses into the page.

Protocol, as the adapter defines it: `initialize`; `session/new {cwd, mcpServers, systemPrompt}` →
`{sessionId, configOptions, _meta.pi}`; `session/load {sessionId, cwd, mcpServers}` → the same, after the
history is replayed as `session/update` notifications; `session/prompt {sessionId, prompt}` → `{stopReason}`
when the turn ends; `session/cancel {sessionId}`, a notification; `session/set_config_option {sessionId,
configId, value}` for the model and the reasoning level. Notifications `session/update {sessionId, update}` carry
`agent_message_chunk`, `agent_thought_chunk`, `tool_call` (with `rawInput`), `tool_call_update` (status and
content), `peer_message` (a peer's id and text), `turn_ended` and `user_message_chunk` (a replayed message).
`_meta.pi` names the agent: its Pi session and file, its mesh alias and rooms, its model and reasoning.

A reply to a prompt arrives when the turn ends; everything the person sees before that comes from the
notifications. A prompt sent while a turn runs steers it (the adapter decides), which is why the input keeps a
queue rather than refusing: Enter during a turn queues the message for the next one unless the person asks to
steer. Esc or Stop sends `session/cancel`, and the panel also cancels the app job the turn started (a slice or
an export), since `session/cancel` ends the agent's turn and not the app's work.

Only the main thread touches wx: the process's reader thread hands every line to `CallAfter`, whose lambda
re-checks the panel's alive flag before it touches the pane. The child ends when the panel closes its stdin
(the adapter stops its Pi) and, past a grace delay, with a signal; at shutdown the panel goes before the
endpoint, so a call still waiting for an approval is refused as "shutting down" with the rest.

## Sessions

The adapter keeps the conversations under the sessions folder (`VIBECAD_SESSIONS_DIR`), one Pi session file
per chat, and indexes them; the panel remembers the session id of each project path in `AppConfig`
(`assistant_sessions`), so reopening a project resumes its conversation: `session/load` replays it into the
pane as it happened live. The pane's history lists the adapter's sessions (what `_meta.pi.sessionFile` names)
with their first message and date; a new conversation is a `session/new`. A design without a project file keeps
its session in memory only.

## The approval gate

The server runs inside the app, so the gate is in the server, between the request and the command, and holds
for every route that is not a person's own pick: an HTTP client, `tool_call`, a replay step, a script, a
plugin. `McpCore::call` asks `ApprovalPolicy` after the arguments are checked and before anything runs. A
call of a gated command by anyone but a person becomes an **approval**: the core stops the call, tells the
panel (or whatever approval surface is registered; without one the call is refused, saying why), and replies
`{status: "awaiting_approval", approval}` as a job the caller may cancel. The pane shows the card — the
command, its arguments in words, what it reaches (the printer, a file that exists, the unsaved project) — and
the person clicks Approve or Refuse; the call then runs or fails with `refused_by_person`. No argument of any
command answers an approval, no auto-answer rule and no tool reaches the pane (`kHiddenFromAutomation`), and
`dialog_answer` has no dialog to answer: an agent never approves for the person, nor for another agent.

Gated commands: `printer_send`, `print_start`, `print_pause`, `print_resume`, `print_stop`; a file written over
one that exists (`project_export` and `project_save` with `overwrite`, `replay_export`, a screenshot or a
recording with `overwrite`); a project replaced with unsaved changes (`project_open` and `project_new` with
`discard_changes`); `preset_delete`, `printer_uninstall`, `filament_uninstall`, `plugin_uninstall`. The set is
the policy's, listed by `app_state.approvals`, so a page and a test read one source.

## Undo per message

Every command that changes the objects, parts or plates is one undo step of the project, settings and preset
changes are none, and a turn can make dozens of each. A message owns its turn, and the person takes a message
back in one step: when a turn starts, `AssistantTurnLog` records the project's place in its undo history
(`Plater::undo_to` takes it back to that place) and a copy of the edited process, printer and filament
presets' values; the undo of the message restores the presets whose values changed, through the same write
`settings_set` makes (checked as a whole, journaled), then `undo_to` the recorded place. The change count of
the turn is kept for the limit below; a turn that changed nothing has no undo, and the pane shows a message
that cannot be taken back as such.

**A message is a bounded number of changes.** The policy counts the `Mutate` calls of a turn that ran; past
`assistant_max_changes_per_message` (20 by default) the core refuses the next one with `change_limit_reached`
and the pane tells the person, so a runaway agent stops at a bounded amount of work, each step visible in the
pane's cards.

## Configuration

- `assistant_enabled` (off): nothing of the pane exists, no process, no thread, no policy check beyond a
  boolean, and the server behaves as without this feature. `--assistant` shows the pane for one run without
  writing the preference, as `--mcp` opens the server.
- The adapter: `assistant_adapter` (its command line: a program and its arguments; the default is the lab's Node and
  `vibecad-acp.mjs`), `assistant_path` (folders added to the child's PATH, since an app started from the desktop has
  the bare one and the adapter runs `pi` by name; Homebrew's, `/usr/local/bin` and every Node under `~/.nvm` are
  added regardless), `assistant_workdir` (the agent's folder: the project's, else the person's documents),
  `assistant_prompt_files` (the agent's instructions and skill, `|`-separated), `assistant_sessions_dir`,
  `assistant_sessions_list` (the adapter's index of conversations), `assistant_mesh_alias`. Each of these is
  also read from the environment when the person's shell sets it, which wins over the default.
- `assistant_max_changes_per_message`: the limit above.
- The endpoint: the pane needs the MCP server; when the person opens the pane with the server off, the pane
  turns the endpoint on for this run (it is in-process, on loopback, with the datadir's token) and says so;
  it never changes the `mcp_enabled` preference.

## Testing

The page's conversation model is tested in Node as the Agent Activity page's is (`assistant_model.test.js`):
streaming chunks join a message, tool calls update in place, a replayed history renders as a live one would,
peer messages and approvals become their items. `ApprovalPolicy` is tested in `automation_tests`, which links
no GUI: a gated call by an agent waits, a person's call runs, a refusal fails the call, a cancel ends the
wait, the change limit refuses. The pane's payloads to the page are tested in `slic3rutils_tests` for the
words they carry in the UI's language. The pane's states — streaming, a tool card, an approval, Stop, a
resumed session, a peer's message, the undo of a message, agent info — are captured by hand on each platform
and kept with the pull request.
