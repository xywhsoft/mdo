import test from "node:test";
import assert from "node:assert/strict";
import { indexDelegations, insertAgentNodes } from "../app/web/js/features/chat/delegations.js";
import { conversationGroups } from "../app/web/js/features/chat/conversation-history.js";
import { eventsToTimeline } from "../app/web/js/features/chat/timeline.js";

const event = (event_id, kind, agent_id, fields = {}) => ({
  event_id, kind, agent_id, time: event_id * 1000, agent_turn: 2, run_id: 7,
  agent_depth: agent_id === 1 ? 0 : 1, parent_run_id: agent_id === 1 ? 0 : 7,
  ...fields,
});
const root = event(1, "agent_start", 1, { text: "root", user_message_sequence: 1 });
function call(id, kind, callId, value, fields) {
  return event(id, kind, 1, { tool_name: "agent", tool_call_id: callId,
    text: kind === "tool_start" ? JSON.stringify({ prompt: value, name: "subagent.general", background: true }) :
      "task_id: " + value + String.fromCharCode(10) + "state: running", ...fields });
}

test("simultaneous background agents with the same prompt attach by receipt even if starts and finishes interleave", () => {
  const tree = indexDelegations([root, call(2,"tool_start","A","same"), call(3,"tool_done","A",10),
    call(4,"tool_start","B","same"), event(5,"agent_start",3,{ task_id:11, text:"same" }),
    call(6,"tool_done","B",11), event(7,"agent_start",2,{ task_id:10, text:"same" }),
    event(8,"model_reasoning_delta",2,{ text:"private" }), event(9,"model_text_delta",3,{ text:"working" }),
    event(10,"model_done",3,{ input_tokens:11, output_tokens:4 }),
    event(11,"agent_done",2,{ success:true, text:"first" }),
    event(12,"error",3,{ text:"second" }), event(13,"agent_done",3,{ success:false }),
    event(14,"agent_done",1,{ success:true, text:"finished" })]);
  assert.deepEqual(tree.events.map(e=>e.event_id),[1,14]);
  assert.deepEqual(tree.children.map(a=>[a.key,a.anchor,a.summary,a.state]),
    [["delegation-7",2,"first","succeeded"],["delegation-5",4,"second","failed"]]);
  assert.equal(tree.children[1].input,11);
  assert.equal(tree.children[1].output,4);
  const items=insertAgentNodes(eventsToTimeline(tree.events),tree.children);
  const [group]=conversationGroups(items);
  assert.equal(group.state,"done");
  assert.deepEqual(group.entries.map(e=>e.kind),["agent-group","assistant"]);
  assert.equal(group.entries[0].agents.length,2);
  assert.ok(!JSON.stringify(items).includes("private"));
});

test("a nested synchronous agent inherits its parent's task ID without taking over that task",()=>{
  const tree=indexDelegations([root,event(2,"agent_start",2,{text:"outer",task_id:12,delegation_id:1}),
    event(3,"tool_start",2,{tool_name:"agent",task_id:12,delegation_id:1,tool_call_id:"C",
      text:JSON.stringify({name:"review",prompt:"inner"})}),
    event(4,"agent_start",4,{text:"inner",agent_depth:2,task_id:12,delegation_id:2,parent_agent_turn:2}),
    event(5,"agent_done",4,{agent_depth:2,task_id:12,delegation_id:2,success:true}),
    event(6,"tool_done",2,{tool_name:"agent",tool_call_id:"C",delegation_id:1,task_id:12})]);
  assert.equal(tree.children.length,1);
  const [outer]=tree.children;
  assert.equal(outer.taskId,12);
  assert.equal(outer.children[0].parent,outer.key);
  assert.equal(outer.children[0].taskId,0);
  assert.deepEqual(outer.events.map(e=>e.event_id),[2]);
});

test("legacy agents, a partial history window and reused IDs never merge with a later execution",()=>{
  const tree=indexDelegations([event(1,"model_text_delta",2,{text:"earlier"}),
    event(2,"agent_done",2,{success:true}),event(3,"agent_start",1,{text:"new"}),
    event(4,"agent_start",2,{text:"now"}),event(5,"model_reasoning_delta",2,{text:"internal"}),
    event(6,"agent_done",2,{success:false})]);
  assert.equal(tree.children.length,2);
  assert.ok(tree.children[0].partial);
  assert.deepEqual(tree.children[1].events.map(e=>e.event_id),[4,5,6]);
  assert.equal(tree.children[1].state,"cancelled");
  assert.equal(tree.children[1].summary,"");
});

test("a failed delegation without any child remains visible as an ordinary tool error",()=>{
  const events=[root,call(2,"tool_start","deny","x"),event(3,"tool_done",1,{
    tool_name:"agent",tool_call_id:"deny",success:false,text:"denied"})];
  const tree=indexDelegations(events);
  assert.equal(tree.events,events);
  assert.equal(tree.children.length,0);
});
