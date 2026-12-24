const { chromium } = require(process.env.MDO_PLAYWRIGHT_PATH || "playwright");
const assert = require("node:assert/strict");

(async () => {
  const [origin, source, first] = process.argv.slice(2);
  const browser = await chromium.launch({ headless: true, channel: "msedge" });
  try {
    const page = await browser.newPage({ viewport: { width: 1440, height: 1000 }, locale: "zh-CN" });
    const errors = [];
    page.on("pageerror", error => errors.push(error.message));
    page.setDefaultTimeout(10000);
    await page.route("**/*", route => new URL(route.request().url()).origin === origin
      ? route.continue() : route.abort());
    const route = origin + "/#/projects/default/sessions/";
    await page.goto(route + source);
    await page.locator('#send[data-action="stop"]').waitFor();
    const dismiss = page.getByRole("button", { name: "不再提示", exact: true });
    if (await dismiss.isVisible()) await dismiss.click();
    const buttons = page.locator('#timeline [data-timeline-action$="/fork"]');
    await buttons.nth(1).waitFor();
    assert.equal(await buttons.count(), 2);
    const [response] = await Promise.all([
      page.waitForResponse(r => r.url().endsWith("/sessions/" + source + "/fork")),
      buttons.first().click(),
    ]);
    assert.equal(response.status(), 201);
    const { data } = await response.json();
    assert.equal(data.forked_through_sequence, Number(first));
    await page.waitForURL(route + data.id);
    await page.locator('#timeline [data-timeline-action$="/fork"]').waitFor();
    await page.locator('#send[data-action="stop"]').waitFor({ state: "hidden" });
    assert.doesNotMatch(await page.locator("#timeline").innerText(), /completed-second-turn|live-turn-must-not-leak/);
    assert.deepEqual(errors, []);
  } finally {
    await browser.close();
  }
})().catch(error => { console.error(error); process.exitCode = 1; });
