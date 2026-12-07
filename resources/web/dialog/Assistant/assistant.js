// The Assistant page: the conversation with the agent, built from what the host forwards of the adapter's ACP
// session/update notifications, and the person's messages, approvals and choices sent to the host. The pure logic is
// assistant_model.js; this file is the DOM.
"use strict";

const M = AssistantModel;
const conv = M.createConversation();
let configOptions = [];
let history = [];
let undoIndex = null;      // the host's handle of the last message's undo, or null

function $(id) { return document.getElementById(id); }
function send(command, extra) { SendWXMessage(JSON.stringify(Object.assign({ command }, extra || {}))); }

// ---- text ---------------------------------------------------------------------------------------------------------

function esc(s) {
  return String(s === undefined || s === null ? "" : s).replace(/[&<>"']/g, (c) => ({ "&": "&amp;", "<": "&lt;", ">": "&gt;", '"': "&quot;", "'": "&#39;" }[c]));
}
// A little of Markdown: `code`, **bold**, line breaks. Everything else stays as written.
function rich(s) {
  return esc(s).replace(/`([^`\n]+)`/g, "<code>$1</code>").replace(/\*\*([^*\n]+)\*\*/g, "<strong>$1</strong>").replace(/\n/g, "<br>");
}
function oneLine(s, n) { s = String(s || "").replace(/\s+/g, " "); return s.length > n ? s.slice(0, n - 1) + "…" : s; }
function pretty(input) {
  if (input === null || input === undefined || input === "") return "";
  try { return JSON.stringify(typeof input === "string" ? JSON.parse(input) : input, null, 1); } catch { return String(input); }
}

// ---- rendering ----------------------------------------------------------------------------------------------------

function el(tag, className, html) {
  const node = document.createElement(tag);
  if (className) node.className = className;
  if (html !== undefined) node.innerHTML = html;
  return node;
}

function itemNode(item) {
  switch (item.kind) {
    case "user":
      return el("div", "msg user", '<div class="bubble">' + rich(item.text) + "</div>");
    case "assistant": {
      const node = el("div", "msg assistant");
      if (item.thought) {
        const d = el("details", "thought");
        d.append(el("summary", "", '<span data-i18n="thought">Thought</span>'));
        d.append(el("div", "thought-text", rich(item.thought)));
        node.append(d);
      }
      if (item.text) node.append(el("div", "bubble", rich(item.text)));
      else if (!item.thought) node.append(el("div", "bubble typing", "<span></span><span></span><span></span>"));
      return node;
    }
    case "tool": {
      const d = el("details", "card tool " + M.toolState(item));
      d.append(el("summary", "", '<span class="dot"></span><span class="title">' + esc(oneLine(item.title, 160)) + "</span>"));
      if (item.input !== null && item.input !== undefined) d.append(el("pre", "io", esc(pretty(item.input))));
      if (item.output) d.append(el("pre", "io out", esc(oneLine(item.output, 4000))));
      return d;
    }
    case "peer":
      return el("div", "msg peer", '<div class="bubble"><span class="from">' + esc(item.name || item.from) + "</span> " + rich(item.text) + "</div>");
    case "approval": {
      const node = el("div", "card approval " + (item.decision || "waiting"));
      node.append(el("div", "title", '<span class="dot"></span><code>' + esc(item.tool) + "</code> " + esc(item.what)));
      node.append(el("pre", "io", esc(pretty(item.summary))));
      const buttons = el("div", "buttons");
      if (item.decision) buttons.append(el("span", "decided", item.decision === "approve" ? T("approved", "Approved") : T("refused", "Refused")));
      else {
        const refuse = el("button", "btn", T("refuse", "Refuse")); refuse.type = "button"; refuse.id = "approval-refuse-" + item.id;
        refuse.addEventListener("click", () => send("approval", { id: item.id, decision: "refuse" }));
        const approve = el("button", "btn primary", T("approve", "Approve")); approve.type = "button"; approve.id = "approval-approve-" + item.id;
        approve.addEventListener("click", () => send("approval", { id: item.id, decision: "approve" }));
        buttons.append(refuse, approve);
      }
      node.append(buttons);
      return node;
    }
    case "notice":
      return el("div", "msg notice " + esc(item.level), rich(item.text));
    default:
      return el("div", "msg", esc(JSON.stringify(item)));
  }
}

function render() {
  const wrap = $("list-wrap");
  const stick = wrap.scrollHeight - wrap.scrollTop - wrap.clientHeight < 40;
  const list = $("list");
  list.replaceChildren();
  if (!conv.items.length) list.append(el("p", "empty", T("empty", "Write to the assistant: it works on the open project with OrcaSlicer's own commands, and asks before anything reaches a printer or a file.")));
  for (const item of conv.items) list.append(itemNode(item));
  $("empty") && TranslatePage();
  if (stick || M.inTurn(conv)) wrap.scrollTop = wrap.scrollHeight;

  const running = M.inTurn(conv);
  $("stop").hidden = !running;
  $("send").hidden = running;
  $("undo").hidden = undoIndex === null || running;
  $("queue").hidden = conv.queue.length === 0;
  $("queue").textContent = conv.queue.length ? T("queued", "%s message(s) queued", conv.queue.length) : "";
  const status = conv.status;
  $("status").textContent = status ? (status.text || T("status_" + status.state, status.state)) : "";
  $("status").className = "status " + (status ? status.state : "");
  const agent = conv.agent;
  $("agent").textContent = agent ? [agent.meshAlias ? "@" + agent.meshAlias : "", agent.model, agent.thinking].filter(Boolean).join(" · ") : "";
  $("agent").title = agent ? [agent.meshAlias, agent.model, agent.thinking, agent.sessionId].filter(Boolean).join("\n") : "";
  renderOptions();
}

function renderOptions() {
  for (const opt of configOptions || []) {
    const select = $(opt.id === "model" ? "model" : opt.id === "thinkingLevel" ? "thinking" : "");
    if (!select) continue;
    const current = select.value;
    select.replaceChildren(...(opt.options || []).map((o) => { const n = el("option", "", esc(o.name || o.value)); n.value = o.value; return n; }));
    select.value = current || opt.currentValue || "";
    if (select.value !== opt.currentValue && !current) select.value = opt.currentValue || "";
  }
}

// ---- host messages ------------------------------------------------------------------------------------------------

function handle(msg) {
  switch (msg.command) {
    case "status": M.setStatus(conv, msg.state, msg.text); break;
    case "session":
      configOptions = msg.configOptions || [];
      M.setAgent(conv, msg.agent || null);
      history = msg.history || [];
      undoIndex = msg.undo === undefined ? null : msg.undo;
      break;
    case "update": M.apply(conv, msg.update); break;
    case "approval": M.addApproval(conv, msg.approval); break;
    case "approval_decided": M.decideApproval(conv, msg.id, msg.decision); break;
    case "notice": M.addNotice(conv, msg.level || "info", msg.text); break;
    case "undo": undoIndex = msg.index === undefined ? null : msg.index; break;
    case "history": history = msg.sessions || []; renderHistoryMenu(); break;
  }
  render();
}
function HandleStudio(msg) { try { handle(msg); } catch (e) { console.error("assistant page:", e); } }

// ---- the person's actions -----------------------------------------------------------------------------------------

function submit() {
  const input = $("input");
  const text = input.value.trim();
  if (!text) return;
  if (M.inTurn(conv)) { M.enqueue(conv, text); input.value = ""; render(); return; }
  M.pushUser(conv, text);
  M.beginTurn(conv);
  input.value = "";
  render();
  send("prompt", { text });
}
function stop() { send("cancel"); M.setStatus(conv, "stopping", T("stopping", "Stopping…")); render(); }
function onKey(e) {
  if (e.key === "Enter" && !e.shiftKey && !e.ctrlKey && !e.metaKey && !e.altKey) { e.preventDefault(); submit(); }
  else if (e.key === "Escape") {
    if (M.inTurn(conv)) { e.preventDefault(); stop(); }
    else if ($("input").value) { e.preventDefault(); $("input").value = ""; }
  }
}

function renderHistoryMenu() {
  const menu = $("history-menu");
  menu.replaceChildren();
  if (!history.length) menu.append(el("div", "menu-empty", T("no_history", "No conversation yet")));
  for (const s of history) {
    const b = el("button", "menu-item", esc(s.label || s.sessionId));
    b.type = "button"; b.setAttribute("role", "menuitem");
    b.title = s.path || s.sessionId || "";
    b.addEventListener("click", () => { menu.hidden = true; $("history-btn").setAttribute("aria-expanded", "false"); send("load", { sessionId: s.sessionId }); });
    menu.append(b);
  }
}

function OnInit() {
  TranslatePage();
  $("send").addEventListener("click", submit);
  $("stop").addEventListener("click", stop);
  $("input").addEventListener("keydown", onKey);
  $("input").addEventListener("input", () => { const t = $("input"); t.style.height = "auto"; t.style.height = Math.min(t.scrollHeight, 240) + "px"; });
  $("undo").addEventListener("click", () => { if (undoIndex !== null) { send("undo_message", { index: undoIndex }); undoIndex = null; render(); } });
  $("new").addEventListener("click", () => { conv.items.length = 0; conv.byTool.clear(); conv.queue.length = 0; M.endTurn(conv, "end_turn"); undoIndex = null; render(); send("new"); });
  $("history-btn").addEventListener("click", (e) => {
    e.stopPropagation();
    const menu = $("history-menu");
    if (!menu.hidden) { menu.hidden = true; $("history-btn").setAttribute("aria-expanded", "false"); return; }
    send("history");
    renderHistoryMenu();
    menu.hidden = false;
    $("history-btn").setAttribute("aria-expanded", "true");
  });
  document.addEventListener("click", (e) => { if (!$("history-menu").contains(e.target) && e.target !== $("history-btn")) { $("history-menu").hidden = true; $("history-btn").setAttribute("aria-expanded", "false"); } });
  $("model").addEventListener("change", () => send("config", { id: "model", value: $("model").value }));
  $("thinking").addEventListener("change", () => send("config", { id: "thinkingLevel", value: $("thinking").value }));
  M.setStatus(conv, "starting", T("starting", "Starting…"));
  render();
  send("init");
}
