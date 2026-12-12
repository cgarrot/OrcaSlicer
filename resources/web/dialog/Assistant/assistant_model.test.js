"use strict";
const { test } = require("node:test");
const assert = require("node:assert/strict");
const m = require("./assistant_model.js");

const chunk = (text) => ({ sessionUpdate: "agent_message_chunk", content: { type: "text", text } });
const thought = (text) => ({ sessionUpdate: "agent_thought_chunk", content: { type: "text", text } });
const toolCall = (id, title, rawInput) => ({ sessionUpdate: "tool_call", toolCallId: id, title, kind: "other", status: "pending", content: [], rawInput });
const toolUpdate = (id, status, text) => ({ sessionUpdate: "tool_call_update", toolCallId: id, status,
  content: text === undefined ? [] : [{ type: "content", content: { type: "text", text } }] });

test("streaming chunks join one assistant message; a tool call closes it and the next text opens another", () => {
  const c = m.createConversation();
  m.pushUser(c, "Découpe le plateau");
  m.beginTurn(c);
  m.apply(c, chunk("Je lance "));
  m.apply(c, chunk("la découpe."));
  m.apply(c, toolCall("t1", "plate_slice {plates: current}", { plates: "current" }));
  m.apply(c, toolUpdate("t1", "in_progress"));
  m.apply(c, toolUpdate("t1", "completed", "{\"plates\":[{\"outcome\":\"ok\"}]}"));
  m.apply(c, chunk("C'est fait : 300 couches."));
  m.apply(c, { sessionUpdate: "turn_ended", stopReason: "end_turn" });
  assert.deepEqual(c.items.map((i) => i.kind), ["user", "assistant", "tool", "assistant"]);
  assert.equal(c.items[1].text, "Je lance la découpe.");
  assert.equal(c.items[3].text, "C'est fait : 300 couches.");
  assert.equal(c.items[2].status, "completed");
  assert.equal(c.items[2].output, "{\"plates\":[{\"outcome\":\"ok\"}]}");
  assert.deepEqual(c.items[2].input, { plates: "current" });
  assert.equal(c.turn.stopReason, "end_turn");
  assert.equal(m.toolState(c.items[2]), "done");
  assert.equal(m.inTurn(c), false);
});

test("a thought folds into the assistant item; a failed tool is marked", () => {
  const c = m.createConversation();
  m.apply(c, thought("Je cherche l'outil…"));
  m.apply(c, chunk("Voilà."));
  m.apply(c, toolCall("t2", "printer_send {plates: 0}"));
  m.apply(c, toolUpdate("t2", "failed", "refused_by_person"));
  assert.equal(c.items[0].thought, "Je cherche l'outil…");
  assert.equal(c.items[0].text, "Voilà.");
  assert.equal(c.items[1].status, "failed");
  assert.equal(m.toolState(c.items[1]), "failed");
  assert.equal(c.items[1].input, null);
});

test("a replayed history (session/load) renders as the live one: user chunks, tools without rawInput, results", () => {
  const c = m.createConversation();
  m.apply(c, { sessionUpdate: "user_message_chunk", content: { type: "text", text: "Fais app_state" } });
  m.apply(c, toolCall("c1", "mcp__orcaslicer__app_state {}"));
  m.apply(c, toolUpdate("c1", "in_progress"));
  m.apply(c, chunk("L'app est prête, 135 outils."));
  m.apply(c, toolUpdate("c1", "completed", "{\"ready\":true}"));
  assert.deepEqual(c.items.map((i) => i.kind), ["user", "tool", "assistant"]);
  assert.equal(c.items[0].text, "Fais app_state");
  assert.equal(c.items[1].output, "{\"ready\":true}");
  assert.equal(c.items[2].text, "L'app est prête, 135 outils.");
});

test("a peer message lands as an item from its sender, and the turn it started ends", () => {
  const c = m.createConversation();
  m.apply(c, chunk("Je vais découper."));
  m.apply(c, { sessionUpdate: "peer_message", peer: { id: "solidcraft", name: "@solidcraft" }, content: { type: "text", text: "{\"type\":\"print_job\"}" } });
  m.apply(c, { sessionUpdate: "turn_ended", stopReason: "end_turn" });
  assert.equal(c.items[1].kind, "peer");
  assert.equal(c.items[1].name, "@solidcraft");
  assert.equal(c.items[1].text, "{\"type\":\"print_job\"}");
  assert.equal(c.turn.stopReason, "end_turn");
});

test("messages typed while the agent works queue up, oldest first", () => {
  const c = m.createConversation();
  m.beginTurn(c);
  assert.equal(m.enqueue(c, "  "), 0);
  assert.equal(m.enqueue(c, "puis exporte"), 1);
  assert.equal(m.enqueue(c, "et une capture"), 2);
  assert.equal(m.dequeue(c), "puis exporte");
  assert.equal(m.dequeue(c), "et une capture");
  assert.equal(m.dequeue(c), null);
});

test("an approval waits for the person's decision and keeps it", () => {
  const c = m.createConversation();
  const a = m.addApproval(c, { id: "ap1", tool: "printer_send", summary: "{plates: 0}", what: "Envoie à l'imprimante Elegoo Centauri Carbon 2" });
  assert.equal(a.decision, null);
  m.decideApproval(c, "ap1", "approve");
  assert.equal(c.items[0].decision, "approve");
  assert.equal(m.decideApproval(c, "ap9", "refuse"), null);
  assert.equal(m.toolCount(c), 0);
});

test("agent info, status and notices are kept apart from the conversation", () => {
  const c = m.createConversation();
  m.setAgent(c, { meshAlias: "slicer", model: "zai/glm-5.4", thinking: "low" });
  m.setStatus(c, "streaming", "");
  m.addNotice(c, "error", "Pi s'est arrêté");
  assert.equal(c.agent.model, "zai/glm-5.4");
  assert.equal(c.status.state, "streaming");
  assert.equal(c.items[0].kind, "notice");
  assert.equal(c.items[0].level, "error");
});

test("consecutive tool calls share an activity group; a tool still running when the turn ends is cancelled", () => {
  const c = m.createConversation();
  m.pushUser(c, "go");
  m.beginTurn(c);
  m.apply(c, chunk("Je regarde."));
  m.apply(c, toolCall("a", "mcp__orcaslicer__object_list {detail: true}", { detail: true }));
  m.apply(c, toolUpdate("a", "completed", "{\"plates\":[]}"));
  m.apply(c, toolCall("b", "mcp__orcaslicer__plate_slice {plates: current}", { plates: "current" }));
  m.apply(c, chunk("C'est découpé."));
  m.apply(c, toolCall("c2", "mcp__orcaslicer__window_screenshot {}"));
  const gs = m.groups(c);
  assert.deepEqual(gs.map((g) => g.kind === "group" ? "group:" + g.tools.length : g.kind), ["user", "assistant", "group:2", "assistant", "group:1"]);
  assert.equal(gs[2].running, true);   // b never completed
  m.endTurn(c, "cancelled");
  assert.equal(c.items[2].status, "completed");
  assert.equal(c.items[3].status, "cancelled");   // b, still running, is over
  assert.equal(c.items[5].status, "cancelled");   // c2
});

test("a tool call reads like an action: name without the app's prefix, arguments on a line, output pretty and cut", () => {
  assert.equal(m.humanize("mcp__orcaslicer__plate_slice {\"plates\": \"current\"}"), "plate slice");
  assert.equal(m.argsLine({ plates: "current", preview: true, extra: 1, more: 2 }), "plates: current · preview: true · extra: 1 · +1");
  assert.equal(m.argsLine(null), "");
  const long = m.argsLine("not json at all, " + "and rather long indeed, ".repeat(10));
  assert.equal(long.length, 80); assert.ok(long.endsWith("…"));
  const tool = { output: '{"plates\":[{"index":0,"outcome":"ok"}]}' };
  assert.equal(m.outputText(tool), '{\n "plates": [\n  {\n   "index": 0,\n   "outcome": "ok"\n  }\n ]\n}');
  assert.equal(m.outputText({ output: "x".repeat(100) }, 10), "xxxxxxxxxx\n…");
});

test("the next message's attachments: a view capture as an image block, the selection as text, both removable", () => {
  const d = m.createDraft();
  m.attachView(d, { data: "AAAA", mimeType: "image/png", width: 10, height: 10 });
  m.attachSelection(d, { count: 2, text: "object 0 'cube' (instance 0)\nobject 1 'lid' (instance 0)" });
  const blocks = m.promptBlocks("Mets des supports ici", d);
  assert.equal(blocks.length, 2);
  assert.equal(blocks[0].type, "text");
  assert.ok(blocks[0].text.endsWith("[Selected in OrcaSlicer right now]\nobject 0 'cube' (instance 0)\nobject 1 'lid' (instance 0)"));
  assert.deepEqual(blocks[1], { type: "image", data: "AAAA", mimeType: "image/png" });
  m.attachSelection(d, { count: 0, text: "" });
  assert.equal(d.selection, null);
  m.clearDraft(d);
  assert.deepEqual(m.promptBlocks("seul", d), [{ type: "text", text: "seul" }]);
});

test("the agent's Markdown: code blocks, lists, headings, inline code and bold; links as text; HTML escaped", () => {
  const html = m.markdown("Voici **le plan** :\n\n1. Régler `layer_height` à 0.2\n2. Découper\n\n- supports : peints\n- brim : auto\n\n### Résultat\n```\n300 couches\n```\n<script>alert(1)</script> [doc](https://example.be/x)");
  assert.ok(html.includes("<strong>le plan</strong>"));
  assert.ok(html.includes("<ol><li>Régler <code>layer_height</code> à 0.2</li><li>Découper</li></ol>"));
  assert.ok(html.includes("<ul><li>supports : peints</li><li>brim : auto</li></ul>"));
  assert.ok(html.includes("<h5>Résultat</h5>"));
  assert.ok(html.includes('<pre class="code">300 couches</pre>'));
  assert.ok(html.includes("&lt;script&gt;"));
  assert.ok(html.includes('<span class="link">doc</span>'));
  assert.equal(m.markdown(""), "");
});

test("a tool call has an icon by what it does", () => {
  assert.equal(m.toolIcon("mcp__orcaslicer__window_screenshot {}"), "📷");
  assert.equal(m.toolIcon("mcp__orcaslicer__settings_set {…}"), "⚙️");
  assert.equal(m.toolIcon("mcp__orcaslicer__plate_slice {…}"), "🔪");
  assert.equal(m.toolIcon("mcp__orcaslicer__printer_send {…}"), "🖨");
  assert.equal(m.toolIcon("mcp__orcaslicer__object_transform {…}"), "✥");
  assert.equal(m.toolIcon("mcp__orcaslicer__app_state {}"), "👁");
});

test("while the model thinks (turn running, no call in progress, nothing for a while), the page says so", () => {
  const c = m.createConversation();
  m.pushUser(c, "go"); m.beginTurn(c);
  assert.equal(m.thinking(c, 0), true);
  m.apply(c, toolCall("a", "mcp__orcaslicer__app_state {}"));
  assert.equal(m.thinking(c, 0), false);          // a call is in progress
  m.apply(c, toolUpdate("a", "completed", "{}"));
  assert.equal(m.thinking(c, 60000), false);      // just finished: not yet quiet for a minute
  assert.equal(m.thinking(c, 0), true);
  m.endTurn(c, "end_turn");
  assert.equal(m.thinking(c, 0), false);
});
