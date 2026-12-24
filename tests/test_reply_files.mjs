import test from "node:test";
import assert from "node:assert/strict";
import { createFileEvidence, replyHints, replySuffix, rankReferences } from "../app/web/js/features/chat/reply-files.js";
import { toolFileTarget } from "../app/web/js/features/chat/tool-content.js";
import { fileReference, resolveReference } from "../app/web/js/features/workbench/file-references.js";

const owner = { projectId: "project", sessionId: "session", turn: 20 };
const tool = (id, path, extra) => ({ kind: "tool", inputEventId: id, runEpoch: 20,
  role: "read", state: "done", inputText: JSON.stringify({ path }), ...extra });

test("only clean relative references can trigger a lookup", () => {
  assert.equal(replySuffix("./目录\\file name.md"), "目录/file name.md");
  for (const name of ["", "@uploads/p.txt", "@results/x.txt", "C:/folder/x.txt", "/x.txt",
    "../x.txt", "a/../x.txt", "//host/file.txt", "https://example.org", "x\0.md", "dir/"])
    assert.equal(replySuffix(name), null, name);
  assert.deepEqual(replyHints("c/f.md", ["abc/f.md", "b/abc/f.md", "a/c/f.md", "../c/f.md"]).paths, ["a/c/f.md"]);
});

test("evidence is session, member and turn scoped and ignores tool payloads and deleted entries", () => {
  const evidence = createFileEvidence(toolFileTarget);
  const rows = [tool(1, "old/file.md", { runEpoch: 2 }), tool(2, "edit/file.md", { role: "edit" }),
    tool(3, "fail/file.md", { state: "failed" }), tool(4, "future/file.md", { runEpoch: 24 }),
    tool(5, "truncated/file.md", { inputTruncated: true }), tool(6, "cmd/file.md", { role: "exec" }),
    tool(7, "other/file.md", { executionSource: { member: "other" } })];
  const changes = { repository: "C:\\root", files: [{ path: "deleted/file.md", status: "D" },
    { path: "added/file.md", status: "A" }, { path: "secret/file.md", external: true }] };
  const first = evidence(owner, rows, changes);
  assert.equal(evidence(owner, rows, changes), first);
  const hints = replyHints("file.md", ["reply/file.md"], first);
  assert.deepEqual(hints.paths, ["reply/file.md", "edit/file.md", "C:/root/added/file.md", "old/file.md"]);
  assert.deepEqual(hints.sources, ["reply", "current", "modified", "recent"]);
  const items = hints.paths.map((_, index) => ({ path: "dir" + index + "/file.md", index }));
  for (let i = 0; i < items.length; i++) {
    const result = rankReferences({ items: items.slice(i).reverse() }, hints);
    assert.equal(result.automatic, true);
    assert.equal(result.choices[0].source, hints.sources[i]);
  }
  changes.undo_state = "done";
  assert.equal(evidence(owner, rows, changes).modified.size, 0);
  assert.deepEqual([...evidence({ ...owner, member: "other" }, rows, changes).current], ["other/file.md"]);
  assert.deepEqual([...evidence({ ...owner, sessionId: "branch" }, [tool(2, "other.md")]).current], ["other.md"]);
});

test("ties, truncated evidence and backup-only hits always require selection", () => {
  const rank = (names, incomplete) => rankReferences({ items: names.map(path => ({ path })), incomplete }, { sources: [] });
  assert.equal(rank(["a/file.md", "b/file.md"]).automatic, false);
  assert.equal(rank(["a/file.md"], true).automatic, false);
  assert.equal(rank([".work/before/file.md"]).automatic, false);
  assert.equal(rank(["build/file.md", "xrt/file.md"]).choices[0].path, "xrt/file.md");
  const many = replyHints("p.md", Array.from({ length: 65 }, (_, n) => n + "/p.md"));
  assert.equal(many.paths.length, 64);
  assert.equal(rankReferences({ items: [{ path: "1/p.md", index: 1 }] }, many).automatic, false);
});

test("exact path wins and cached hints are invalidated after a move or a newly created direct match", async () => {
  const files = new Set(["xrt/p.md"]);
  let searches = 0;
  const ref = fileReference("p.md", { async call(method, params) {
    assert.equal(method, "files.action");
    if (params.action === "resolve") {
      searches++;
      if (files.has("xrt/p.md")) return { items: [{ path: "xrt/p.md", index: 0 }] };
      return { items: [...files].map(path => ({ path })) };
    }
    assert.equal(params.action, "inspect");
    if (params.space === "workspace" && !files.has(params.path))
      throw Object.assign(new Error("gone"), { code: "file_reference_unavailable" });
    return { exists: files.has(params.path), path: "D:/docs/" + params.path };
  } }, undefined, "conversation");
  ref.hints = suffix => replyHints(suffix, ["xrt/p.md"]);
  const path = async () => (await resolveReference(ref)).info.path;
  assert.equal(await path(), "D:/docs/xrt/p.md");
  assert.equal(await path(), "D:/docs/xrt/p.md");
  assert.equal(searches, 1);
  files.delete("xrt/p.md"); files.add("new/p.md");
  assert.equal(await path(), "D:/docs/new/p.md");
  files.add("second/p.md");
  assert.equal((await resolveReference(ref)).choices.length, 2);
  files.add("p.md");
  assert.equal(await path(), "D:/docs/p.md");
  assert.equal(searches, 3);
});
