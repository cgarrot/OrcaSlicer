// The Assistant page, laid out like a chat panel: a header (title, agent, history, new), the conversation, and a
// composer whose footer holds the model and reasoning, the context buttons, the status and the send/stop button.
// Built from what the host forwards of the adapter's ACP session/update notifications, and sending the person's
// messages, attachments, approvals and choices to the host. The pure logic is assistant_model.js.
"use strict";

const M = AssistantModel;
const conv = M.createConversation();
const draft = M.createDraft();
let configOptions = [];
let history = [];
let undoIndex = null;      // the host's handle of the last message's undo, or null
let selectionCount = 0;    // what is selected in the 3D view (the host says), for the Selection button's badge
let dictation = "idle";   // the dictation program's state
let sendAfterTranscript = false;
const expanded = new Set(); // groups the person opened by hand

function $(id) { return document.getElementById(id); }
function send(command, extra) { SendWXMessage(JSON.stringify(Object.assign({ command }, extra || {}))); }
function T2(key, fallback, ...args) {
  if (typeof T === "function") return T(key, fallback, ...args);
  let text = fallback; args.forEach((a) => { text = text.replace("%s", () => String(a)); }); return text;
}

function esc(s) { return String(s === undefined || s === null ? "" : s).replace(/[&<>"']/g, (c) => ({ "&": "&amp;", "<": "&lt;", ">": "&gt;", '"': "&quot;", "'": "&#39;" }[c])); }
function el(tag, className, text) {
  const node = document.createElement(tag);
  if (className) node.className = className;
  if (text !== undefined) node.textContent = text;
  return node;
}
function fmtDuration(ms) {
  if (ms === null || ms === undefined) return "";
  if (ms < 10000) return (ms / 1000).toFixed(1) + " s";
  const s = Math.round(ms / 1000);
  return s < 60 ? s + " s" : Math.floor(s / 60) + " min " + String(s % 60).padStart(2, "0") + " s";
}
function chip(label, picture, onRemove) {
  const node = el("span", "chip");
  if (picture) { const img = el("img", "thumb"); img.src = "data:" + (picture.mimeType || "image/jpeg") + ";base64," + picture.data; node.append(img); }
  node.append(el("span", "chip-label", label));
  if (onRemove) { const x = el("button", "x", "×"); x.type = "button"; x.title = T2("remove", "Remove"); x.addEventListener("click", onRemove); node.append(x); }
  return node;
}

// ---- the conversation ---------------------------------------------------------------------------------------------

function userNode(item) {
  const node = el("div", "msg user");
  const bubble = el("div", "bubble");
  if (item.attachments && item.attachments.length) {
    const pics = el("div", "attachments");
    for (const a of item.attachments) {
      if (a.type === "image") pics.append(chip(T2("view_chip", "3D view"), a));
      else if (a.type === "selection") pics.append(chip(T2("selection_chip", "Selection · %s", a.count)));
    }
    if (pics.childNodes.length) bubble.append(pics);
  }
  if (item.text) { const body = el("div"); body.className = "md"; body.innerHTML = M.markdown(item.text); bubble.append(body); }
  node.append(bubble);
  return node;
}

// A mini button that copies text through the host (the page's clipboard is the app's).
function copyButton(text, label) {
  const b = el("button", "mini", label || T2("copy", "Copy"));
  b.type = "button";
  b.addEventListener("click", () => { send("copy", { text }); const before = b.textContent; b.textContent = T2("copied", "Copied"); b.disabled = true; setTimeout(() => { b.textContent = before; b.disabled = false; }, 1500); });
  return b;
}

function assistantNode(item) {
  const node = el("div", "msg assistant");
  if (item.thought) {
    const d = el("details", "thought");
    d.append(el("summary", "", T2("thought", "Reasoning")));
    const body = el("div", "thought-text md"); body.innerHTML = M.markdown(item.thought); d.append(body);
    node.append(d);
  }
  if (item.text) {
    const body = el("div", "md"); body.innerHTML = M.markdown(item.text); node.append(body);
    if (item.closed) { const bar = el("div", "bar"); bar.append(copyButton(item.text)); node.append(bar); }
  }
  if (!item.text && !item.thought && !item.closed) node.append(el("div", "typing", "<span></span><span></span><span></span>"));
  return node;
}

function toolRow(tool) {
  const row = el("div", "step " + M.toolState(tool));
  row.tabIndex = 0;
  row.setAttribute("role", "button");
  row.dataset.tool = tool.id;
  row.append(el("span", "icon", M.toolIcon(tool.title)));
  row.append(el("span", "name", M.humanize(tool.title)));
  const args = M.argsLine(tool.input);
  if (args) row.append(el("span", "args", args));
  row.append(el("span", "dur", fmtDuration(M.durationMs(tool))));
  const toggle = () => {
    const shown = row.nextElementSibling && row.nextElementSibling.classList.contains("out-wrap");
    const parent = row.parentNode;
    for (const o of parent.querySelectorAll(":scope > .out-wrap")) o.remove();
    if (shown) return;
    const wrap = el("div", "out-wrap");
    const pre = el("pre", "out");
    pre.textContent = M.outputText(tool, 2000) || T2("no_output", "(no result)");
    const bar = el("div", "bar"); bar.append(copyButton(tool.output || "", T2("copy_result", "Copy result")));
    wrap.append(pre, bar);
    parent.insertBefore(wrap, row.nextSibling);
  };
  row.addEventListener("click", toggle);
  row.addEventListener("keydown", (e) => { if (e.key === "Enter" || e.key === " ") { e.preventDefault(); toggle(); } });
  return row;
}

// Consecutive tool calls: while they run, the steps show; once done they fold into "✓ N actions · duration".
function groupNode(group) {
  const failed = group.tools.some((t) => M.toolState(t) === "failed");
  const open = group.running || group.last || expanded.has(groupKey(group));
  const node = el("div", "activity" + (group.running ? " running" : "") + (failed ? " has-failed" : "") + (open ? " open" : ""));
  const head = el("button", "activity-head");
  head.type = "button";
  head.setAttribute("aria-expanded", open ? "true" : "false");
  head.append(el("span", "icon", group.running ? "⚙" : failed ? "⚠" : "✓"));
  head.append(el("span", "activity-title", (group.running ? T2("actions_running", "Working") + " — " : "") + T2("actions", "%s action(s)", group.tools.length) + (failed ? " · " + T2("with_errors", "%s failed", group.tools.filter((t) => M.toolState(t) === "failed").length) : "")));
  head.append(el("span", "activity-time", fmtDuration(group.started ? (group.running ? Date.now() - group.started : (group.ended ? group.ended - group.started : null)) : null)));
  head.append(el("span", "chev", open ? "⌃" : "⌄"));
  head.addEventListener("click", () => { const k = groupKey(group); if (expanded.has(k)) expanded.delete(k); else expanded.add(k); render(); });
  node.append(head);
  const rows = el("div", "steps");
  for (const tool of group.tools) rows.append(toolRow(tool));
  node.append(rows);
  return node;
}
// A group's place in the conversation, to remember the ones opened by hand across renders.
function groupKey(group) { return "g" + conv.items.indexOf(group.tools[0]); }

// The model thinks: nothing comes for a while after the person's message or a call's result. Said, with its clock.
function thinkingNode() {
  const node = el("div", "thinking");
  node.append(el("span", "dots", "<span></span><span></span><span></span>"));
  node.append(el("span", "thinking-text", T2("thinking", "The model is thinking…")));
  node.append(el("span", "thinking-clock", M.quietFor(conv) + " s"));
  return node;
}

function itemNode(item) {
  switch (item.kind) {
    case "user": return userNode(item);
    case "assistant": return assistantNode(item);
    case "group": return groupNode(item);
    case "peer": {
      const node = el("div", "msg peer");
      const bubble = el("div", "bubble");
      bubble.append(el("div", "from", item.name || item.from));
      const body = el("div", "md"); body.innerHTML = M.markdown(item.text); bubble.append(body);
      node.append(bubble);
      return node;
    }
    case "approval": {
      const node = el("div", "card approval " + (item.decision || "waiting"));
      const title = el("div", "title"); title.append(el("span", "icon", "⚠")); title.append(el("code", "", item.tool)); title.append(el("span", "", item.what));
      node.append(title);
      const pre = el("pre", "io"); pre.textContent = item.summary; node.append(pre);
      const buttons = el("div", "buttons");
      if (item.decision) buttons.append(el("span", "decided", item.decision === "approve" ? T2("approved", "Approved") : T2("refused", "Refused")));
      else {
        const refuse = el("button", "btn", T2("refuse", "Refuse")); refuse.type = "button";
        refuse.addEventListener("click", () => send("approval", { id: item.id, decision: "refuse" }));
        const approve = el("button", "btn primary", T2("approve", "Approve")); approve.type = "button";
        approve.addEventListener("click", () => send("approval", { id: item.id, decision: "approve" }));
        buttons.append(refuse, approve);
      }
      node.append(buttons);
      return node;
    }
    case "notice": return el("div", "msg notice " + esc(item.level), item.text);
    default: return el("div", "msg", JSON.stringify(item));
  }
}

function statusLine() {
  const status = conv.status;
  if (!status) return "";
  const s = M.elapsed(conv);
  const clock = String(Math.floor(s / 60)).padStart(2, "0") + ":" + String(s % 60).padStart(2, "0");
  switch (status.state) {
    case "starting": return T2("status_starting", "Starting…");
    case "streaming": {
      const level = conv.agent && conv.agent.thinking ? T2("reasoning_level", "· reasoning %s", conv.agent.thinking) : "";
      return T2("status_streaming", "Working %s", clock) + (level ? " " + level : "");
    }
    case "stopping": return T2("stopping", "Stopping…");
    case "ready": return T2("status_ready", "Ready");
    case "stopped": return T2("status_stopped", "Stopped");
    case "error": return T2("status_error", "Error") + (status.text ? " — " + status.text : "");
    default: return status.text || status.state;
  }
}

function renderChips() {
  const chips = $("chips");
  chips.replaceChildren();
  if (draft.view) chips.append(chip(T2("view_chip", "3D view"), draft.view, () => { draft.view = null; render(); }));
  if (draft.selection) chips.append(chip(T2("selection_chip", "Selection · %s", draft.selection.count), null, () => { draft.selection = null; render(); }));
  chips.hidden = chips.childNodes.length === 0;
}

function render() {
  const wrap = $("list-wrap");
  const stick = wrap.scrollHeight - wrap.scrollTop - wrap.clientHeight < 48;
  const list = $("list");
  list.replaceChildren();
  if (!conv.items.length) {
    const intro = el("div", "intro md");
    intro.innerHTML = M.markdown(T2("intro", "I am the lab's printing assistant: I work on the open project with OrcaSlicer's own commands — import, presets, settings, orientation, slicing, exports — and I show you what I do.\n\n**Nothing goes to a printer, and no file is written over, without your approval here.**\n\nAsk about the plate below. Attach the 3D view (📷) or what is selected (⌖) when your question is about them."));
    list.append(intro);
  }
  const items = M.groups(conv);
  for (let i = 0; i < items.length; i++) { const item = items[i]; if (item.kind === "group") item.last = items.slice(i + 1).every((x) => x.kind !== "group"); list.append(itemNode(item)); }
  if (M.thinking(conv)) list.append(thinkingNode());
  if (stick || M.inTurn(conv)) wrap.scrollTop = wrap.scrollHeight;

  const running = M.inTurn(conv);
  const mic = $("mic");
  mic.classList.toggle("recording", dictation === "recording");
  mic.classList.toggle("transcribing", dictation === "transcribing");
  mic.title = dictation === "recording" ? T2("dictation_stop", "Stop dictation") : dictation === "transcribing" ? T2("dictation_transcribing", "Transcribing…") : T2("dictation_start", "Dictate");
  $("stop").hidden = !running;
  $("send").hidden = running;
  $("undo").hidden = undoIndex === null || running;
  $("queue").hidden = conv.queue.length === 0;
  $("queue").textContent = conv.queue.length ? T2("queued", "%s queued", conv.queue.length) : "";
  const badge = $("selection-badge");
  badge.hidden = !(selectionCount > 0);
  badge.textContent = String(selectionCount);
  const status = $("status");
  status.textContent = statusLine();
  status.className = "status " + (conv.status ? conv.status.state : "");
  const agent = conv.agent;
  $("agent").textContent = agent ? [agent.meshAlias ? "@" + agent.meshAlias : "", agent.model].filter(Boolean).join(" · ") : "";
  $("agent").title = agent ? [agent.meshAlias, agent.model, agent.thinking, agent.sessionId].filter(Boolean).join("\n") : "";
  renderOptions();
  renderChips();
}

// The running turn's clock and the durations of the calls in progress, once a second.
setInterval(() => {
  if (!M.inTurn(conv)) return;
  $("status").textContent = statusLine();
  const clock = document.querySelector(".thinking .thinking-clock");
  if (clock) {
    if (M.thinking(conv)) clock.textContent = M.quietFor(conv) + " s";
    else clock.parentNode.remove();
  } else if (M.thinking(conv) && !document.querySelector(".thinking")) {
    $("list").append(thinkingNode());
    const wrap = $("list-wrap"); wrap.scrollTop = wrap.scrollHeight;
  }
  const runningGroup = M.groups(conv).find((g) => g.kind === "group" && g.running);
  document.querySelectorAll(".activity.running .activity-time").forEach((n) => { if (runningGroup && runningGroup.started) n.textContent = fmtDuration(Date.now() - runningGroup.started); });
  for (const item of conv.items) {
    if (item.kind !== "tool" || !M.running(item)) continue;
    document.querySelectorAll('.step[data-tool="' + String(item.id).replace(/"/g, "") + '"] .dur').forEach((n) => { n.textContent = fmtDuration(M.durationMs(item)); });
  }
}, 1000);

function renderOptions() {
  for (const opt of configOptions || []) {
    const select = $(opt.id === "model" ? "model" : opt.id === "thinkingLevel" ? "thinking" : "");
    if (!select) continue;
    const current = select.value;
    select.replaceChildren(...(opt.options || []).map((o) => { const n = el("option", "", o.name || o.value); n.value = o.value; return n; }));
    select.value = current || opt.currentValue || "";
    if (select.value !== opt.currentValue && !current) select.value = opt.currentValue || "";
  }
}

// ---- host messages ------------------------------------------------------------------------------------------------

function handle(msg) {
  switch (msg.command) {
    case "status":
      M.setStatus(conv, msg.state, msg.text);
      // The person's prompt ends with the host's status: the turn ends with it; a turn the host says is running is one.
      if ((msg.state === "ready" || msg.state === "stopped" || msg.state === "error") && M.inTurn(conv)) M.endTurn(conv, msg.state === "stopped" ? "cancelled" : "end_turn");
      if (msg.state === "streaming" && !M.inTurn(conv)) M.beginTurn(conv);
      break;
    case "dictation": onDictation(msg); break;
    case "session":
      configOptions = msg.configOptions || [];
      M.setAgent(conv, msg.agent || null);
      undoIndex = msg.undo === undefined ? null : msg.undo;
      sessionInfo = { sessionId: msg.sessionId || sessionInfo.sessionId, serverUrl: msg.serverUrl || sessionInfo.serverUrl, adapter: msg.adapter || sessionInfo.adapter, agentName: msg.agentName || sessionInfo.agentName };
      break;
    case "update": M.apply(conv, msg.update); break;
    case "approval": M.addApproval(conv, msg.approval); break;
    case "approval_decided": M.decideApproval(conv, msg.id, msg.decision); break;
    case "notice": M.addNotice(conv, msg.level || "info", msg.text); break;
    case "undo": undoIndex = msg.index === undefined ? null : msg.index; break;
    case "history": history = msg.sessions || []; renderHistoryMenu(); break;
    case "attached_view": M.attachView(draft, msg.data ? { data: msg.data, mimeType: msg.mimeType, width: msg.width, height: msg.height } : null); break;
    case "selection": selectionCount = msg.count | 0; if (msg.attach) M.attachSelection(draft, { count: msg.count, text: msg.text }); break;
    case "clear": conv.items.length = 0; conv.byTool.clear(); conv.queue.length = 0; M.endTurn(conv, "end_turn"); undoIndex = null; M.clearDraft(draft); expanded.clear(); break;
  }
  render();
}
function HandleStudio(msg) { try { handle(msg); } catch (e) { console.error("assistant page:", e); } }

// ---- the person's actions -----------------------------------------------------------------------------------------

function submit() {
  const input = $("input");
  const text = input.value.trim();
  if (!text && !draft.view && !draft.selection) return;
  if (M.inTurn(conv)) { M.enqueue(conv, text || T2("queued_attachments", "(with attachments)")); input.value = ""; input.style.height = "auto"; return; }
  const attachments = [];
  if (draft.view) attachments.push(draft.view);
  if (draft.selection) attachments.push(draft.selection);
  M.pushUser(conv, text, attachments);
  M.beginTurn(conv);
  const blocks = M.promptBlocks(text, draft);
  M.clearDraft(draft);
  input.value = "";
  input.style.height = "auto";
  M.setStatus(conv, "streaming");
  render();
  send("prompt", { text: blocks[0].text, view: blocks.find((b) => b.type === "image") || null });
}
function stop() { send("cancel"); M.setStatus(conv, "stopping"); render(); }

// ---- dictation --------------------------------------------------------------------------------------------------------

// The dictation program the host runs: it records until the microphone button is pressed again, then the transcript
// lands in the box; Enter while it records stops it and sends; Esc cancels with no transcript.
function onDictation(msg) {
  dictation = msg.state || "idle";
  if (dictation === "idle") {
    if (msg.error) M.addNotice(conv, "error", T2("dictation_error", "Dictation: %s", msg.error));
    else if (msg.text) {
      const input = $("input");
      input.value = (input.value ? input.value.replace(/\s+$/, "") + " " : "") + msg.text;
      input.dispatchEvent(new Event("input"));
    }
    if (sendAfterTranscript) { sendAfterTranscript = false; submit(); }
  }
  render();
}
function toggleDictation() {
  if (dictation === "idle") send("dictate", { action: "start" });
  else if (dictation === "recording") send("dictate", { action: "stop" });
}
function onKey(e) {
  if (e.key === "Enter" && dictation === "recording") { e.preventDefault(); sendAfterTranscript = true; send("dictate", { action: "stop" }); return; }
  if (e.key === "Enter" && !e.shiftKey && !e.ctrlKey && !e.metaKey && !e.altKey) { e.preventDefault(); submit(); }
  else if (e.key === "Escape") {
    if (dictation === "recording") { e.preventDefault(); send("dictate", { action: "cancel" }); return; }
    if (M.inTurn(conv)) { e.preventDefault(); stop(); }
    else if ($("input").value || draft.view || draft.selection) { e.preventDefault(); $("input").value = ""; M.clearDraft(draft); render(); }
  }
}

function renderHistoryMenu() {
  const menu = $("history-menu");
  menu.replaceChildren();
  if (!history.length) menu.append(el("div", "menu-empty", T2("no_history", "No conversation yet")));
  for (const s of history) {
    const b = el("button", "menu-item", s.label || s.sessionId);
    b.type = "button"; b.setAttribute("role", "menuitem"); b.title = s.path || s.sessionId || "";
    b.addEventListener("click", () => { menu.hidden = true; $("history-btn").setAttribute("aria-expanded", "false"); send("load", { sessionId: s.sessionId }); });
    menu.append(b);
  }
}

function closeMenus() { $("history-menu").hidden = true; $("history-btn").setAttribute("aria-expanded", "false"); }

let sessionInfo = { sessionId: "", serverUrl: "", adapter: "", agentName: "" };   // what the host says of the session

// What the agent is: its adapter, its Pi session, its place on the mesh, its model, the app's server; a copy button a line.
function renderInfo() {
  const pop = $("info-pop");
  pop.replaceChildren();
  const a = conv.agent || {};
  const rows = [
    [T2("info_agent", "Agent"), sessionInfo.agentName],
    [T2("info_alias", "Mesh alias"), a.meshAlias ? "@" + a.meshAlias : "", (a.meshRooms || []).length ? T2("info_rooms", "Rooms: %s", a.meshRooms.join(", ")) : ""],
    [T2("info_model", "Model"), [a.model, a.thinking].filter(Boolean).join(" · ")],
    [T2("info_session", "ACP session"), sessionInfo.sessionId],
    [T2("info_pi_session", "Pi session"), a.sessionId],
    [T2("info_pi_file", "Session file"), a.sessionFile],
    [T2("info_server", "OrcaSlicer MCP server"), sessionInfo.serverUrl],
    [T2("info_adapter", "Adapter"), sessionInfo.adapter],
  ];
  for (const [label, value, note] of rows) {
    const row = el("div", "info-row");
    row.append(el("span", "info-label", label));
    const v = el("span", "info-value", value || "—");
    if (value) { v.title = value; row.append(v); if (value.length > 60) v.classList.add("long"); row.append(copyButton(value, T2("copy_short", "⧉"))); }
    else row.append(v);
    pop.append(row);
    if (note) pop.append(el("div", "info-note", note));
  }
}

function toggleInfo() {
  const pop = $("info-pop");
  if (!pop.hidden) { pop.hidden = true; return; }
  renderInfo();
  pop.hidden = false;
}

function OnInit() {
  TranslatePage();
  $("send").addEventListener("click", submit);
  $("stop").addEventListener("click", stop);
  $("mic").addEventListener("click", toggleDictation);
  $("input").addEventListener("keydown", onKey);
  $("input").addEventListener("input", () => { const t = $("input"); t.style.height = "auto"; t.style.height = Math.min(t.scrollHeight, 220) + "px"; });
  $("undo").addEventListener("click", () => { if (undoIndex !== null) { send("undo_message", { index: undoIndex }); undoIndex = null; render(); } });
  $("new").addEventListener("click", () => { send("new"); });
  $("attach-view").addEventListener("click", () => { send("attach_view"); M.addNotice(conv, "info", T2("capturing", "Capturing the 3D view…")); });
  $("attach-selection").addEventListener("click", () => { send("selection", { attach: true }); });
  $("info-btn").addEventListener("click", (e) => { e.stopPropagation(); closeMenus(); toggleInfo(); });
  $("info-pop").addEventListener("click", (e) => e.stopPropagation());
  $("history-btn").addEventListener("click", (e) => {
    $("info-pop").hidden = true;
    e.stopPropagation();
    const menu = $("history-menu");
    if (!menu.hidden) { closeMenus(); return; }
    send("history");
    renderHistoryMenu();
    menu.hidden = false;
    $("history-btn").setAttribute("aria-expanded", "true");
  });
  document.addEventListener("click", (e) => {
    if (!$("history-menu").contains(e.target) && !$("history-btn").contains(e.target)) closeMenus();
    if (!$("info-pop").contains(e.target) && !$("info-btn").contains(e.target)) $("info-pop").hidden = true;
  });
  $("model").addEventListener("change", () => send("config", { id: "model", value: $("model").value }));
  $("thinking").addEventListener("change", () => send("config", { id: "thinkingLevel", value: $("thinking").value }));
  M.setStatus(conv, "starting");
  render();
  send("init");
  // What is selected in the 3D view, for the Selection badge.
  setInterval(() => { if (!M.inTurn(conv)) send("selection", { attach: false }); }, 3000);
}
