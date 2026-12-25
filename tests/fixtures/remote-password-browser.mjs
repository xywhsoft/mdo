// Real Chromium and a disposable local mdo instance. Credentials stay on stdin.
import { createRequire } from "node:module";
import assert from "node:assert/strict";
let text = "";
for await (const chunk of process.stdin) text += chunk;
const config = JSON.parse(text);
const { chromium } = createRequire(import.meta.url)(config.playwright);
assert.equal(new URL(config.url).hostname, "127.0.0.1");
const browser = await chromium.launch({ executablePath: config.browser, headless: true,
  args: ["--disable-gpu", "--disable-background-networking", "--no-first-run"] });
try {
  const page = await browser.newPage({ viewport: { width: 375, height: 760 } });
  const errors = [];
  page.setDefaultTimeout(8000);
  page.on("pageerror", e => errors.push(e.name));
  await page.goto(config.url);
  await page.evaluate(async () => {
    await (await import("/js/i18n.js")).loadLocale("zh-CN");
    (await import("/js/features/settings/remote-panel.js")).createRemotePanel();
  });
  const modal = page.locator(".device-password-dialog");
  await page.locator('[data-password-action="change"]').click();
  await modal.locator('[type=checkbox]').check();
  assert.equal(await modal.locator("input[type=text]").count(), 3);
  assert(await modal.evaluate(node => node.scrollWidth <= node.clientWidth + 1));
  await modal.locator(".secondary-button").click();
  await page.evaluate(async ({ deviceId, owner }) => {
    sessionStorage.setItem("mdo.target.v1", JSON.stringify({ id: deviceId, mode: "view", owner, name: "QA 手机" }));
  }, { deviceId: config.deviceId, owner: config.owner });
  await page.reload();
  await page.evaluate(async () => {
    await (await import("/js/i18n.js")).loadLocale("zh-CN");
    const target = await import("/js/api/target.js");
    globalThis.__target = target;
    void target.initializeTarget();
  });
  await modal.locator("input[type=password]").fill("deliberately wrong");
  await modal.locator("button[type=submit]").click();
  await page.waitForFunction(() => document.querySelector(".device-password-status")?.textContent.includes("不正确"));
  await modal.locator("input[type=password]").fill(config.password);
  await modal.locator("button[type=submit]").click();
  await page.waitForFunction(() => globalThis.__target.targetState().connected);
  assert(await page.evaluate(async password => {
    const t = globalThis.__target;
    const state = await (await t.targetFetch("/api/v1/remote")).json();
    return state.data.password_required && t.targetState().hello.mode === "view" &&
      ![localStorage,sessionStorage,t.targetState()].some(x => JSON.stringify(x).includes(password));
  }, config.password));
  await page.reload();
  await page.evaluate(async () => {
    globalThis.__target = await import("/js/api/target.js");
    void globalThis.__target.initializeTarget();
  });
  await modal.locator(".secondary-button").click();
  await page.waitForFunction(() => globalThis.__target.targetState().error?.code === "remote_password_cancelled");
  await page.waitForTimeout(1800);
  assert.equal(await modal.count(),0);
  assert.equal(await page.evaluate(() => globalThis.__target.targetState().connected),false);
  assert.deepEqual(errors, []);
  console.log("PASS Chromium narrow password settings, incorrect retry, protected view, reload, no persisted password, cancel without reconnect");
} finally { await browser.close(); }
