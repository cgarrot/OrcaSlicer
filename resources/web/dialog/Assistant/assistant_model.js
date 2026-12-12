// The Assistant page's pure logic: the conversation the person sees, built from the ACP session/update
// notifications the adapter sends (and replays on session/load), the turn's state, the queue of messages typed while
// the agent works, the approvals the person decides, the attachments of the next message and the agent's info.
// Loaded by the page as a script and by assistant_model.test.js as a module.
(function (root, factory) {
  "use strict";
  const api = factory();
  if (typeof module === "object" && module.exports) module.exports = api;
  else root.AssistantModel = api;
})(typeof globalThis === "object" ? globalThis : this, function () {
  "use strict";

  const now = () => (typeof Date !== "undefined" ? Date.now() : 0);

  // ---- the conversation -------------------------------------------------------------------------------------------

  // items, oldest first: {kind: "user"|"assistant"|"tool"|"peer"|"approval"|"notice", ...}. `open` is the index of the
  // assistant item being streamed (null: none); `turn` is the turn in progress or the last one: {stopReason} once
  // ended, `started` when it began.
  function createConversation() {
    return { items: [], byTool: new Map(), open: null, turn: null, agent: null, queue: [], status: null, lastEvent: 0 };
  }

  function last(conv) { return conv.items.length ? conv.items[conv.items.length - 1] : null; }

  function pushUser(conv, text, attachments) {
    const t = String(text || "").trim();
    const item = { kind: "user", text: t, attachments: attachments || [] };
    conv.items.push(item);
    conv.open = null;
    return item;
  }

  // The assistant item being streamed, opened when none is: a text or a thought after a tool call is a new item.
  function openAssistant(conv) {
    if (conv.open !== null && conv.items[conv.open] && !conv.items[conv.open].closed) return conv.items[conv.open];
    const item = { kind: "assistant", text: "", thought: "", closed: false };
    conv.items.push(item);
    conv.open = conv.items.length - 1;
    return item;
  }

  function closeAssistant(conv) {
    if (conv.open !== null && conv.items[conv.open]) conv.items[conv.open].closed = true;
    conv.open = null;
  }

  // The text of a tool_call_update's content blocks: [{type: "content", content: {type: "text", text}}].
  function contentText(content) {
    if (!Array.isArray(content)) return "";
    return content.map((c) => (c && c.type === "content" && c.content && typeof c.content.text === "string" ? c.content.text :
                               c && typeof c.text === "string" ? c.text : "")).join("\n");
  }

  // One session/update {sessionUpdate, ...} (the adapter's shapes, live and replayed alike). Returns the item it
  // touched, or null.
  function apply(conv, update) {
    if (!update || !update.sessionUpdate) return null;
    conv.lastEvent = now();
    const kind = update.sessionUpdate;
    switch (kind) {
      case "user_message_chunk": {
        const text = update.content && update.content.text || "";
        // Replayed: each user message is one chunk. A chunk that continues the last user item appends to it.
        const l = last(conv);
        if (l && l.kind === "user" && !l.closed) { l.text += text; return l; }
        const item = pushUser(conv, text);
        if (item) item.closed = false;
        return item;
      }
      case "agent_message_chunk": {
        const item = openAssistant(conv);
        item.text += (update.content && update.content.text) || "";
        return item;
      }
      case "agent_thought_chunk": {
        const item = openAssistant(conv);
        item.thought += (update.content && update.content.text) || "";
        return item;
      }
      case "tool_call": {
        closeAssistant(conv);
        const item = { kind: "tool", id: update.toolCallId, title: update.title || "", type: update.kind || "other",
                      status: update.status || "pending", input: update.rawInput === undefined ? null : update.rawInput, output: "",
                      started: now(), ended: null };
        conv.items.push(item);
        conv.byTool.set(update.toolCallId, conv.items.length - 1);
        return item;
      }
      case "tool_call_update": {
        const idx = conv.byTool.get(update.toolCallId);
        if (idx === undefined) return null;
        const item = conv.items[idx];
        if (update.status) item.status = update.status;
        const text = contentText(update.content);
        if (text) item.output = item.output ? item.output + "\n" + text : text;
        if (item.status === "completed" || item.status === "failed") item.ended = now();
        return item;
      }
      case "peer_message": {
        closeAssistant(conv);
        const peer = update.peer || {};
        const item = { kind: "peer", from: peer.id || peer.name || "", name: peer.name || peer.id || "",
                       text: (update.content && update.content.text) || "" };
        conv.items.push(item);
        return item;
      }
      case "turn_ended":
        endTurn(conv, update.stopReason || "end_turn");
        return null;
      default:
        return null;
    }
  }

  // A turn starts: the person's message (already pushed by the host, or pushed here) opens a turn.
  function beginTurn(conv) {
    conv.turn = { stopReason: null, started: now() };
    conv.lastEvent = now();
  }

  function endTurn(conv, stopReason) {
    closeAssistant(conv);
    // A tool still marked running when the turn ended (a cancel) is over too.
    for (const item of conv.items) if (item.kind === "tool" && item.ended === null) { item.ended = now(); item.status = item.status === "pending" || item.status === "in_progress" ? "cancelled" : item.status; }
    conv.turn = { stopReason: stopReason || "end_turn", started: conv.turn ? conv.turn.started : now(), ended: now() };
  }

  function inTurn(conv) { return !!(conv.turn && !conv.turn.stopReason); }

  // The model is thinking: the turn runs, no call is in progress, and nothing came for `quietMs`.
  function thinking(conv, quietMs) {
    if (!inTurn(conv)) return false;
    if (conv.items.some((item) => item.kind === "tool" && running(item))) return false;
    return now() - (conv.lastEvent || (conv.turn && conv.turn.started) || 0) >= (quietMs === undefined ? 1500 : quietMs);
  }
  // Seconds since the last thing that happened in the turn.
  function quietFor(conv) { return Math.max(0, Math.round((now() - (conv.lastEvent || (conv.turn && conv.turn.started) || now())) / 1000)); }

  // Seconds the current (or last) turn ran so far, for the timer the page shows.
  function elapsed(conv) {
    if (!conv.turn || !conv.turn.started) return 0;
    return Math.max(0, Math.round(((conv.turn.ended || now()) - conv.turn.started) / 1000));
  }

  // ---- what a tool call reads like -------------------------------------------------------------------------------------

// The adapter prefixes the app's tools with the app name: `mcp__orcaslicer__plate_slice {…}`.
  function humanize(title) {
    return String(title || "")
      .replace(/^mcp__[a-z0-9]+__/i, "")
      .replace(/\s*\{[\s\S]*$/, "")
      .replace(/_/g, " ")
      .trim();
  }
  // The arguments as one short line, without the braces: `plates: current · preview: true`.
  function argsLine(input) {
    if (input === null || input === undefined || input === "") return "";
    let obj = input;
    if (typeof input === "string") { try { obj = JSON.parse(input); } catch { return input.length > 80 ? input.slice(0, 79) + "…" : input; } }
    if (typeof obj !== "object" || Array.isArray(obj)) return String(obj).slice(0, 80);
    const parts = [];
    for (const [key, value] of Object.entries(obj)) {
      const text = typeof value === "object" ? JSON.stringify(value) : String(value);
      parts.push(key + ": " + (text.length > 40 ? text.slice(0, 39) + "…" : text));
      if (parts.length >= 3) break;
    }
    const more = Object.keys(obj).length - parts.length;
    return parts.join(" · ") + (more > 0 ? " · +" + more : "");
  }
  function toolState(item) {
    return { pending: "pending", in_progress: "running", completed: "done", failed: "failed", cancelled: "cancelled" }[item.status] || item.status;
  }
  function running(item) { return item.status === "pending" || item.status === "in_progress"; }
  function durationMs(item) {
    if (!item.started) return null;
    return Math.max(0, (item.ended || now()) - item.started);
  }
  // The output as the card shows it: pretty JSON when it parses, else the text; cut to `max` characters.
  function outputText(item, max) {
    let text = String(item.output || "").trim();
    try { const parsed = JSON.parse(text); if (parsed !== null && typeof parsed === "object") text = JSON.stringify(parsed, null, 1); } catch { /* not JSON */ }
    max = max || 2000;
    return text.length > max ? text.slice(0, max) + "\n…" : text;
  }

  // ---- activity groups ------------------------------------------------------------------------------------------------

  // The conversation's items with each run of consecutive tool calls folded into one group: {kind: "group", tools:
  // [...], running: bool, started, ended}; the other items as they are, in order.
  function groups(conv) {
    const out = [];
    let group = null;
    for (const item of conv.items) {
      if (item.kind === "tool") {
        if (!group) { group = { kind: "group", tools: [], running: false, started: item.started, ended: null }; out.push(group); }
        group.tools.push(item);
        if (running(item)) group.running = true;
        else if (item.ended) group.ended = group.ended ? Math.max(group.ended, item.ended) : item.ended;
      } else {
        group = null;
        out.push(item);
      }
    }
    return out;
  }

  // ---- the queue, approvals, info -------------------------------------------------------------------------------------

  function enqueue(conv, text) {
    const t = String(text || "").trim();
    if (!t) return conv.queue.length;
    conv.queue.push(t);
    return conv.queue.length;
  }
  function dequeue(conv) { return conv.queue.length ? conv.queue.shift() : null; }

  function addApproval(conv, approval) {
    closeAssistant(conv);
    const item = { kind: "approval", id: approval.id, tool: approval.tool || "", summary: approval.summary || "",
                   what: approval.what || "", decision: null };
    conv.items.push(item);
    conv.byTool.set("approval:" + approval.id, conv.items.length - 1);
    return item;
  }
  function decideApproval(conv, id, decision) {
    const idx = conv.byTool.get("approval:" + id);
    if (idx === undefined) return null;
    conv.items[idx].decision = decision === "approve" ? "approve" : "refuse";
    return conv.items[idx];
  }

  function setAgent(conv, meta) { conv.agent = meta ? Object.assign({}, meta) : null; }
  function setStatus(conv, state, text) { conv.status = state ? { state, text: text || "" } : null; }
  function addNotice(conv, level, text) {
    const item = { kind: "notice", level: level || "info", text: String(text || "") };
    conv.items.push(item);
    return item;
  }

  // ---- the next message's attachments ---------------------------------------------------------------------------------

  // The chips above the box: a picture ({type: "image", data, mimeType, width, height}) and the selection ({type:
  // "selection", text, count}). A message carries at most one of each.
  function createDraft() { return { view: null, selection: null }; }
  function attachView(draft, picture) { draft.view = picture ? Object.assign({ type: "image", mimeType: "image/png" }, picture) : null; }
  function attachSelection(draft, selection) { draft.selection = selection && selection.count > 0 ? Object.assign({ type: "selection" }, selection) : null; }
  function clearDraft(draft) { draft.view = null; draft.selection = null; }

  // The ACP prompt blocks of a message: its text with the selection described at the end, then the picture.
  function promptBlocks(text, draft) {
    let full = String(text || "");
    if (draft && draft.selection) full += (full ? "\n\n" : "") + "[Selected in OrcaSlicer right now]\n" + draft.selection.text;
    const blocks = [{ type: "text", text: full }];
    if (draft && draft.view && draft.view.data) blocks.push({ type: "image", data: draft.view.data, mimeType: draft.view.mimeType || "image/png" });
    return blocks;
  }

  function toolCount(conv) { return conv.items.filter((i) => i.kind === "tool").length; }

  // ---- what the agent says: a little Markdown ----------------------------------------------------------------------

  // Fenced code blocks, inline code, bold, italic, headings, bullet and numbered lists, line breaks in a paragraph.
  // Links are shown as text: the page goes nowhere but itself.
  function markdown(text) {
    const escapeHtml = (s) => String(s).replace(/[&<>"']/g, (c) => ({ "&": "&amp;", "<": "&lt;", ">": "&gt;", '"': "&quot;", "'": "&#39;" }[c]));
    const inline = (s) => escapeHtml(s)
      .replace(/`([^`]+)`/g, "<code>$1</code>")
      .replace(/\*\*([^*]+)\*\*/g, "<strong>$1</strong>")
      .replace(/(^|[^*\w])\*([^*\n]+)\*(?![\w*])/g, "$1<em>$2</em>")
      .replace(/\[([^\]]+)\]\((https?:\/\/[^)\s]+)\)/g, '<span class="link">$1</span>');
    const lines = String(text || "").replace(/\r\n?/g, "\n").split("\n");
    let html = "", list = null, para = [];
    const flushPara = () => { if (para.length) { html += "<p>" + para.map(inline).join("<br>") + "</p>"; para = []; } };
    const closeList = () => { if (list) { html += "</" + list + ">"; list = null; } };
    for (let i = 0; i < lines.length;) {
      const line = lines[i];
      const fence = line.match(/^```(\w*)\s*$/);
      if (fence) {
        flushPara(); closeList();
        const code = [];
        for (i++; i < lines.length && !/^```\s*$/.test(lines[i]); i++) code.push(lines[i]);
        i++;
        html += '<pre class="code"' + (fence[1] ? ' data-lang="' + escapeHtml(fence[1]) + '"' : "") + ">" + escapeHtml(code.join("\n")) + "</pre>";
        continue;
      }
      const heading = line.match(/^(#{1,4})\s+(.*)$/);
      if (heading) { flushPara(); closeList(); const level = heading[1].length + 2; html += "<h" + level + ">" + inline(heading[2]) + "</h" + level + ">"; i++; continue; }
      const bullet = line.match(/^\s*[-*•]\s+(.*)$/);
      if (bullet) { flushPara(); if (list !== "ul") { closeList(); html += "<ul>"; list = "ul"; } html += "<li>" + inline(bullet[1]) + "</li>"; i++; continue; }
      const numbered = line.match(/^\s*\d+[.)]\s+(.*)$/);
      if (numbered) { flushPara(); if (list !== "ol") { closeList(); html += "<ol>"; list = "ol"; } html += "<li>" + inline(numbered[1]) + "</li>"; i++; continue; }
      if (line.trim() === "") { flushPara(); closeList(); i++; continue; }
      closeList(); para.push(line.trim()); i++;
    }
    flushPara(); closeList();
    return html;
  }

  // An icon for a tool call, by what it does: reads, settings, geometry, slicing, files, the printer, captures.
  function toolIcon(title) {
    const name = humanize(title);
    if (/screenshot|recording|view set|camera/.test(name)) return "📷";
    if (/printer |print (start|stop|pause|resume)/.test(name)) return "🖨";
    if (/export|save|project (new|open|import)|replay/.test(name)) return "💾";
    if (/slice|stats/.test(name)) return "🔪";
    if (/settings|preset|filament|calibration/.test(name)) return "⚙️";
    if (/^object |^part |^plate /.test(name)) return "✥";
    if (/undo|redo|job cancel|dialog/.test(name)) return "↶";
    return "👁";
  }

  return { createConversation, pushUser, apply, beginTurn, endTurn, inTurn, elapsed, enqueue, dequeue, addApproval, decideApproval,
           setAgent, setStatus, addNotice, groups, humanize, argsLine, toolState, running, durationMs, outputText, contentText,
           createDraft, attachView, attachSelection, clearDraft, promptBlocks, toolCount, closeAssistant, openAssistant,
           markdown, toolIcon, thinking, quietFor };
});
