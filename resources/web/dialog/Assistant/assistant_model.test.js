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
  assert.equal(m.hasBody(c.items[0]), true);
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
