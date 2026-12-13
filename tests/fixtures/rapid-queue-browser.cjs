// Run with test_stopped_message_edit.py --browser-script tests/fixtures/rapid-queue-browser.cjs
// --no-model-hold --expected-calls 4. All responses are from the offline fixture.
const { chromium } = require(process.env.MDO_PLAYWRIGHT_PATH || "playwright");
const assert = require("node:assert/strict");
const fs = require("node:fs");
(async () => {
  const [origin, dir] = process.argv.slice(2);
  const browser = await chromium.launch({ headless: true, channel: "msedge" });
  const page = await browser.newPage({ viewport: { width: 1440, height: 1000 }, locale: "zh-CN" });
  const errors = [], writes = [], prompts = ["first", "next", "next", "last"];
  page.setDefaultTimeout(15000);
  page.on("pageerror", error => errors.push(String(error)));
  let release, entered;
  const gate = new Promise(resolve => { release = resolve; });
  const ready = new Promise(resolve => { entered = resolve; });
  try {
    await page.route("**/*", async route => {
      const request = route.request(), url = new URL(request.url());
      if (url.hostname !== "127.0.0.1") return route.abort();
      if (url.pathname.endsWith("/queue") && request.method() === "POST") {
        writes.push(request.postDataJSON());
        if (writes.length === 1) { entered(); await gate; }
      }
      return route.continue();
    });
    await page.goto(origin + "/#/projects/edit-qa/sessions/stopped-edit");
    await page.waitForFunction(() => Boolean(window.mdo));
    const dismiss = page.getByRole("button", { name: "不再提示", exact: true });
    if (await dismiss.isVisible()) await dismiss.click();
    const input = page.locator("#prompt");
    for (const text of prompts) {
      await input.fill(text);
      await page.locator('#send[data-action="send"]:enabled').waitFor();
      await input.press("Enter");
      assert.equal(await input.inputValue(), "", "holding the first POST must not lock the editor");
    }
    await Promise.race([ready, page.waitForTimeout(1000)]);
    assert.equal(writes.length, 1);
    assert.equal(await page.locator("#prompt-queue-list li").count(), 3);
    await input.fill("last");
    release();
    await page.waitForFunction(() => {
      const messages = [...document.querySelectorAll('#timeline .timeline-item[data-kind="user"]')];
      return messages.length === 4 && messages.every(node => !node.classList.contains("submission-user")) &&
        document.querySelectorAll("#prompt-queue-list li").length === 0;
    });
    assert.deepEqual(writes.map(item => item.text), prompts);
    assert.equal(new Set(writes.map(item => item.id)).size, prompts.length);
    assert.equal(await input.inputValue(), "last", "a late receipt cleared a newer identical draft");
    assert.deepEqual(errors, []);
    fs.writeFileSync(dir + "/browser.json", JSON.stringify({ ordered: true, rapid: true, preservedDraft: true }));
    console.log("PASS rapid send, duplicate text, stable ids, queue handoff, identical unsent draft");
  } catch (error) {
    await page.screenshot({ path: dir + "/failure.png" });
    console.error({ errors, writes: writes.length });
    throw error;
  } finally { release(); await browser.close(); }
})().catch(error => { console.error(error); process.exitCode = 1; });
