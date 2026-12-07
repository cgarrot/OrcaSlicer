// The Assistant page's pure logic: the conversation the person sees, built from the ACP session/update
// notifications the adapter sends (and replays on session/load), the turn's state, the queue of messages typed while
// the agent works, the approvals the person decides and the agent's info. Loaded by the page as a script and by
// assistant_model.test.js as a module.
(function (root, factory) {
  "use strict";
  const api = factory();
  if (typeof module === "object" && module.exports) module.exports = api;
  else root.AssistantModel = api;
})(typeof globalThis === "object" ? globalThis : this, function () {
  "use strict";

  // ---- the conversation -------------------------------------------------------------------------------------------

  // items, oldest first: {kind: "user"|"assistant"|"tool"|"peer"|"approval"|"notice", ...}. `open` is the index of the
  // assistant item being streamed (null: none); `turn` is the turn in progress or the last one: {stopReason} once ended.
  function createConversation() {
    return { items: [], byTool: new Map(), open: null, turn: null, agent: null, queue: [], status: null };
  }

  function last(conv) { return conv.items.length ? conv.items[conv.items.length - 1] : null; }

  function pushUser(conv, text) {
    const t = String(text || "").trim();
    if (!t) return null;
    const item = { kind: "user", text: t };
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
                      status: update.status || "pending", input: update.rawInput === undefined ? null : update.rawInput, output: "" };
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
    conv.turn = { stopReason: null };
  }

  function endTurn(conv, stopReason) {
    closeAssistant(conv);
    conv.turn = { stopReason: stopReason || "end_turn" };
  }

  function inTurn(conv) { return !!(conv.turn && !conv.turn.stopReason); }

  // ---- the queue ---------------------------------------------------------------------------------------------------

  // A message typed while the agent works waits for the next turn, oldest first.
  function enqueue(conv, text) {
    const t = String(text || "").trim();
    if (!t) return conv.queue.length;
    conv.queue.push(t);
    return conv.queue.length;
  }
  function dequeue(conv) { return conv.queue.length ? conv.queue.shift() : null; }

  // ---- approvals ---------------------------------------------------------------------------------------------------

  // An approval the server waits on: {id, tool, summary (the arguments in a line), what (what it reaches)}.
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

  // ---- info and notices --------------------------------------------------------------------------------------------

  // _meta.pi from the adapter: {sessionId, sessionFile, meshAlias, meshRooms, model, thinking}.
  function setAgent(conv, meta) { conv.agent = meta ? Object.assign({}, meta) : null; }
  function setStatus(conv, state, text) { conv.status = state ? { state, text: text || "" } : null; }
  function addNotice(conv, level, text) {
    const item = { kind: "notice", level: level || "info", text: String(text || "") };
    conv.items.push(item);
    return item;
  }

  // ---- what the page shows -----------------------------------------------------------------------------------------

  // The tool's one line: its title and its state in words; the card's body is its input and output.
  function toolState(item) {
    return { pending: "pending", in_progress: "running", completed: "done", failed: "failed" }[item.status] || item.status;
  }

  // Whether an item has something to show beyond its title: a tool with input or output, an assistant with a thought.
  function hasBody(item) {
    if (item.kind === "tool") return !!(item.input !== null && item.input !== undefined || item.output);
    if (item.kind === "assistant") return !!item.thought;
    return false;
  }

  // The count of changes a turn made, for the limit the host keeps: the tool calls that ran to the end.
  function toolCount(conv) { return conv.items.filter((i) => i.kind === "tool").length; }

  return { createConversation, pushUser, apply, beginTurn, endTurn, inTurn, enqueue, dequeue, addApproval, decideApproval,
           setAgent, setStatus, addNotice, toolState, hasBody, toolCount, contentText, closeAssistant };
});
