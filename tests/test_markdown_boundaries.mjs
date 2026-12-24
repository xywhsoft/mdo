import test from "node:test";
import assert from "node:assert/strict";

// Parsing belongs to the displaying host even with a read-only remote target.
globalThis.sessionStorage = { getItem: key => key === "mdo.target.v1" ? JSON.stringify({
  id: "d".repeat(32), owner: "2", name: "Remote", mode: "view",
}) : null };
const { markdownAddress, markdownResourceUrl } = await import("../app/web/js/features/chat/markdown-assets.js");
const { isTargetImagePath } = await import("../app/web/js/api/target-image.js");
const { parseMarkdown } = await import("../app/web/js/features/chat/markdown-transport.js");
const { filePaths } = await import("../app/web/js/features/chat/file-paths.js");
const { fileAction, fileReference, fileMenuItems, changeReference } = await import("../app/web/js/features/workbench/file-references.js");

test("Markdown native file addresses preserve Unicode, spaces and line navigation", () => {
  assert.deepEqual(markdownAddress("./中文%20file.txt#L3-L6"), { kind: "file", path: "./中文 file.txt", line: 3 });
  assert.deepEqual(markdownAddress("D:\\工作区\\file.c:12:4"), { kind: "file", path: "D:/工作区/file.c", line: 12 });
  assert.deepEqual(markdownAddress("file:///D:/work/a%20b.c:7"), { kind: "file", path: "D:/work/a b.c", line: 7 });
  assert.deepEqual(markdownAddress("/tmp/a.txt:2"), { kind: "file", path: "/tmp/a.txt", line: 2 });
  assert.deepEqual(markdownAddress("index.js:9:2"), { kind: "file", path: "index.js", line: 9 });
  assert.equal(markdownAddress("#中文标题").kind, "anchor");
  assert.equal(markdownAddress("//example.com/a").url, "https://example.com/a");
});

test("implicit paths keep original labels, remove locations and skip commands, URLs and invalid paths", () => {
  const text = '请看 src/main.c:23:2、"D:\\有 空格\\文件.md#L2-L4"，再看 /home/user/100%ok.ts。';
  const hits = [...filePaths(text)];
  assert.deepEqual(hits.map(h => [h.address.path, h.address.line]), [
    ["src/main.c", 23], ["D:/有 空格/文件.md", 2], ["/home/user/100%ok.ts", 1],
  ]);
  assert.equal(text.slice(hits[1].start, hits[1].end), "D:\\有 空格\\文件.md#L2-L4");
  assert.equal([...filePaths("../my dir/name.h:3", true)][0].address.path, "../my dir/name.h");
  for (const value of ["https://example.com/file.txt", "example.com/a.txt", "//server/share/code.c",
    "javascript:alert(1)", "foo.bar", "v1.2.3", "a/b", "src/x.c:0", "C:\\foo\\*.txt", "a".repeat(8000)+".c"])
    assert.deepEqual([...filePaths(value)], [], value);
  for (const value of ["git status", "git diff foo.md", "cat src/foo.c", "node app.js"])
    assert.deepEqual([...filePaths(value, true)], []);
});

test("remote view mode never invokes a file action, including after a device change", async () => {
  const sdk = { call() { assert.fail("read-only or stale operation sent"); } };
  const ref = fileReference("C:/docs/report.md", sdk);
  assert.equal(ref.target.mode, "view");
  assert.deepEqual(fileMenuItems(ref).map(i => Boolean(i.disabled)), [true, true, true, false]);
  for (const action of ["open", "reveal", "edit"]) await assert.rejects(fileAction(ref, action), /fileMenu.readOnly/);
  await assert.rejects(fileAction({ ...ref, target: null }), { name: "AbortError" });
  const state = { repository: "C:/repo/" };
  assert.equal(changeReference(state, { path: "b.txt", old_path: "a.txt", status: "R" }, sdk).path, "C:/repo/b.txt");
  assert.equal(changeReference(state, { path: "b.txt", status: "D", worktree_recreated: true }, sdk).deleted, false);
  assert.equal(changeReference(state, { path: "@external/hash/f", external: true }, sdk).space, "external");
});

test("executable, encoded, network-file and invalid image addresses are rejected", () => {
  for (const address of ["javascript:alert(1)", "java%73cript:alert(1)", "vbscript:x", "data:text/html,hello",
    "file://server/share/a.png", "\\\\server\\share\\a.png", "a%00.png", "a\nb", "a%zz.png", "x:0", "x:9007199254740992"])
    assert.equal(markdownAddress(address), null, address);
  for (const address of ["data:image/svg+xml;base64,PHN2Zz4=", "mailto:a@example.com", "#heading"])
    assert.equal(markdownAddress(address, true), null, address);
  assert.equal(markdownAddress("data:image/png;base64,aGVsbG8=", true).kind, "web");
});

test("target image transport admits only bounded, scoped image resources", () => {
  const owner = { projectId: "default", sessionId: "s123" };
  const url = markdownResourceUrl(owner, "中文 图片.png");
  assert(isTargetImagePath(url));
  assert(isTargetImagePath("/api/v1/projects/default/sessions/s123/attachments/" + "a".repeat(32)));
  assert.equal(markdownResourceUrl({}, "a.png"), null);
  for (const path of ["https://example.com" + url, url + "&mode=image", url + "&extra=x",
    url.replace("mode=image", "mode=file"), markdownResourceUrl(owner, "a".repeat(1025)), "/api/v1/settings"])
    assert.equal(isTargetImagePath(path), false, path);
});

test("display parser refreshes its own write token without issuing a remote mutation", async () => {
  const calls = []; let bootstraps = 0;
  globalThis.fetch = async (path, options = {}) => {
    calls.push({ path, options });
    if (path === "/api/v1/bootstrap") return Response.json({ ok: true }, { headers: { "X-Mdo-Write-Token": `local-${++bootstraps}` } });
    const token = options.headers["X-Mdo-Write-Token"];
    if (token === "local-1") return Response.json({ ok: false, error: { code: "write_token_conflict" } }, { status: 409 });
    assert.equal(token, "local-2");
    assert.deepEqual(JSON.parse(options.body), { method: "markdown.parse", params: { source: "# hello" }, context: {} });
    return Response.json({ ok: true, data: { engine: "md4c", schema_version: 1, nodes: [] } });
  };
  assert.equal((await parseMarkdown("# hello")).engine, "md4c");
  assert.deepEqual(calls.map(call => call.path), ["/api/v1/bootstrap", "/api/v1/application/call", "/api/v1/bootstrap", "/api/v1/application/call"]);
});
