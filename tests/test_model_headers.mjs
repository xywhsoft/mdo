import assert from "node:assert/strict";
import { test } from "node:test";
import { headerIssue, parseHeaderPaste, previewHeaders } from "../app/web/js/features/settings/model-headers.js";

test("HTTP and JSON paste preserve values and recognize secret references",()=>{
  assert.deepEqual(parseHeaderPaste("X-Example: a:b\r\nX-Key: env:EXAMPLE"),
    [{name:"X-Example",value:"a:b"},{name:"X-Key",secret_ref:"env:EXAMPLE"}]);
  assert.deepEqual(parseHeaderPaste('{"X-Model":"${model.id}"}'),[{name:"X-Model",value:"${model.id}",scope:"inference"}]);
  for(const text of ["X-No-Separator",'{"x":42}','{"x":{"secret":"bad"}}']) assert.throws(()=>parseHeaderPaste(text));
});

test("reject controls, unknown variables, duplicates and sensitive literals",()=>{
  for (const name of ["Host","Content-Length","transfer-encoding","X-Test\n","bad name","Connection"])
    assert.equal(headerIssue([{name,value:"test"}],0),"badName");
  for (const [value,issue] of [["\r\nbad","badValue"],["${env.PATH}","badVariable"],["${model.id}","modelOnly"]])
    assert.equal(headerIssue([{name:"X-A",value}],0),issue);
  assert.equal(headerIssue([{name:"x-API-key",value:"test"}],0),"useSecret");
  assert.equal(headerIssue([{name:"Authorization",value:"Token ${credential.api_key}"}],0),"");
  const rows=[{name:"X-Example",value:"a",scope:"discovery"},{name:"x-example",value:"b",scope:"inference"}];
  assert.equal(headerIssue(rows,1),"");
  delete rows[1].scope;
  assert.equal(headerIssue(rows,1),"duplicate");
});

test("preview merges case-insensitively, respects scope and never resolves secrets",()=>{
  const provider={auth_mode:"bearer",headers:[{name:"X-Test",secret_ref:"env:PRIVATE"},
    {name:"X-Scoped",scope:"discovery",value:"list"},{name:"X-Token",value:"do-not-show"}]};
  const model={headers:[{name:"x-test",value:"use-model"},{name:"X-Token",enabled:false}]};
  const preview=previewHeaders(provider,model,"inference","anthropic-messages");
  assert.match(preview,/x-test: use-model/);
  assert.match(preview,/Authorization: Bearer ••••/);
  assert.doesNotMatch(preview,/PRIVATE|do-not-show|X-Test|X-Token|X-Scoped|x-api-key/);
  const list=previewHeaders(provider,model,"discovery","openai-chat-completions");
  assert.match(list,/X-Scoped: list/);
  assert.doesNotMatch(list,/PRIVATE|do-not-show|use-model/);
});
