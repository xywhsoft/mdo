import assert from "node:assert/strict";
import test from "node:test";
import { emptySidebarLayout, validSidebarLayout, moveSidebarProject, organizedSidebar, timelineSidebar,
  createSidebarLayoutStore } from "../app/web/js/features/sessions/sidebar-layout.js";
import { sidebarGroups } from "../app/web/js/features/sessions/sidebar-tree.js";
const group = { id: "a".repeat(32), name: "Work" };
const place = key => ({ key, group: "" });

test("only project order and ordinary folds can be saved", () => {
  const value = emptySidebarLayout();
  assert.equal(validSidebarLayout(value), true);
  for (const invalid of [{ ...value, extra: true }, { ...value, groups: [group] },
    { ...value, placements: [place("s:alpha/one")] }, { ...value, placements: [place("p:../escape")] },
    { ...value, placements: [place("p:alpha"), place("p:alpha")] },
    { ...value, placements: [{ key: "p:alpha", group: group.id }] },
    { ...value, collapsed: [`section:custom-${group.id}`] }]) assert.equal(validSidebarLayout(invalid), false);
  assert.throws(() => moveSidebarProject(value, "s:alpha/one"), TypeError);
  assert.throws(() => moveSidebarProject(value, "p:alpha", "p:unknown"), TypeError);
});

test("legacy device layouts show every session under its owner, with pins and folds intact", async () => {
  const legacy = { ...emptySidebarLayout(), revision: 7, groups: [group],
    placements: ["p:beta", "s:alpha/two", "s:alpha/pin", "s:default/free"].map(key => ({ key, group: group.id })),
    collapsed: [`section:custom-${group.id}`, "project:beta"] };
  let writes = 0;
  const store = createSidebarLayoutStore({ read: async () => ({ data: legacy }),
    write: async (_path, next) => { ++writes; return { data: { ...next, revision: next.revision + 1 } }; } });
  await new Promise(resolve => setTimeout(resolve, 0));
  assert.deepEqual(store.get(), { ...emptySidebarLayout(), revision: 7, placements: [place("p:beta")], collapsed: ["project:beta"] });
  assert.equal(writes, 0);
  const sessions = ["one", "two", "pin", "free"].map((id, index) => ({
    id, project_id: id === "free" ? "default" : "alpha", pinned: id === "pin", status: "active", last_message_at: index + 1 }));
  const base = sidebarGroups({ sessions, projects: [{ id: "alpha" }, { id: "beta" }] });
  const tree = organizedSidebar(base, store.get());
  assert.deepEqual(tree.projects.map(p => p.id), ["beta", "alpha"]);
  assert.deepEqual(tree.projects[1].sessions.map(s => s.id), ["two", "one"]);
  assert.deepEqual(tree.tasks.map(s => s.id), ["free"]);
  assert.deepEqual(tree.pinned.map(s => s.id), ["pin"]);
  await assert.rejects(store.update(() => legacy), { code: "sidebar_layout_invalid" });
  assert.equal(writes, 0);
  await store.update(value => moveSidebarProject(value, "p:alpha", "p:beta", ["p:beta", "p:alpha"]));
  assert.equal(writes, 1);
  assert.deepEqual(store.get().placements, [place("p:alpha"), place("p:beta")]);
  assert.equal(store.get().revision, 8);
  assert.equal(legacy.groups.length, 1);
  store.destroy();
});

test("timeline buckets use calendar days, and orphaned placements do not hide new sessions", () => {
  const now = new Date(2026, 9, 23, 12).getTime();
  const source = [0, 1, 5, 20].map((days, i) => ({ id: String(i), updated_at: (now - days * 86400000) * 1000 }));
  assert.deepEqual(timelineSidebar(source, now).map(item => [item.id, item.sessions.length]), [["today",1],["yesterday",1],["week",1],["older",1]]);
  const layout = moveSidebarProject(emptySidebarLayout(), "p:removed");
  const tree = organizedSidebar(sidebarGroups({ sessions: [{ id: "new", project_id: "default", status: "active" }] }), layout);
  assert.equal(tree.tasks[0].id, "new");
});

test("lost layout acknowledgement confirms by read without replaying PUT; peer conflict is retained", async () => {
  let saved = emptySidebarLayout(), writes = 0, reads = 0, fail = false;
  const store = createSidebarLayoutStore({ read: async () => { ++reads; return { data: structuredClone(saved) }; },
    write: async (_path, next) => { ++writes;
      saved = fail ? { ...next, revision: next.revision + 1, view: "workspace" } : { ...next, revision: next.revision + 1 };
      throw new Error("ACK lost or peer conflict"); }, recovery: () => ({ request: fn => fn(), dispose() {} }) });
  await new Promise(resolve => setTimeout(resolve, 0));
  assert.equal(await store.update(value => ({ ...value, view: "timeline" })), true);
  assert.equal(writes, 1); assert.equal(reads, 2);
  fail = true;
  await assert.rejects(store.update(value => ({ ...value, project_sort: "recent", view: "timeline" })), /peer conflict/);
  assert.equal(store.get().view, "workspace"); assert.equal(writes, 2); store.destroy();
});

test("destroy cancels an unresponsive write and never applies its late reply", async () => {
  let release, reads = 0, writes = 0;
  const store = createSidebarLayoutStore({ read: async () => { ++reads; return { data: emptySidebarLayout() }; },
    write: async (_path, next) => { ++writes; await new Promise(resolve => { release = resolve; }); return { data: { ...next, revision: 1 } }; } });
  await new Promise(resolve => setTimeout(resolve, 0));
  const mutation = store.update(value => ({ ...value, view: "timeline" }));
  await Promise.resolve(); await Promise.resolve(); store.destroy();
  await assert.rejects(mutation, { name: "AbortError" }); release(); await Promise.resolve();
  assert.equal(store.get().view, "workspace"); assert.equal(writes, 1); assert.equal(reads, 1);
  let coldReads = 0;
  const cold = createSidebarLayoutStore({ read: async () => { ++coldReads; return { data: emptySidebarLayout() }; } });
  cold.destroy(); await Promise.resolve(); assert.equal(coldReads, 0);
});


test("saved placements never override message order in tasks or pins", () => {
  const sessions = [
    { id: "old", project_id: "default", status: "active", updated_at: 500, last_activated_at: 1000, last_message_at: 10 },
    { id: "recent", project_id: "default", status: "active", updated_at: 1, last_activated_at: 20, last_message_at: 20 },
  ];
  const layout = moveSidebarProject(emptySidebarLayout(), "p:alpha");
  assert.deepEqual(organizedSidebar(sidebarGroups({ sessions }), layout).tasks.map(s => s.id), ["recent", "old"]);
  assert.deepEqual(organizedSidebar(sidebarGroups({ sessions: sessions.map(s => ({ ...s, pinned: true })) }), layout).pinned.map(s => s.id), ["recent", "old"]);
});
