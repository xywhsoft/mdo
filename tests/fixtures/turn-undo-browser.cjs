const { chromium } = require(process.env.MDO_PLAYWRIGHT_PATH || "playwright");
const assert = require("node:assert/strict");

(async () => {
  const browser = await chromium.launch({ headless: true, channel: "msedge" });
  const page = await browser.newPage({ locale: "zh-CN", viewport: { width: 1280, height: 900 } });
  const errors = [], writes = [];
  page.on("pageerror", error => errors.push(String(error)));
  page.on("request", request => {
    if (request.url().endsWith("/application/call") && request.postDataJSON()?.method === "changes.undo")
      writes.push(request.postDataJSON().params);
  });
  try {
    await page.route("**/*", route => new URL(route.request().url()).hostname === "127.0.0.1" ? route.continue() : route.abort());
    await page.goto(process.argv[2]);
    const card = page.locator(".turn-changes:not([hidden])").first();
    const button = name => card.getByRole("button", { name, exact: true });
    await button("撤销本轮修改").click();
    const list = await card.locator(".turn-changes-undo li").allTextContents();
    assert.deepEqual(list, ["删除新文件 新.txt", "还原 notes.txt"]);
    await button("取消").click();
    assert.equal(writes.length, 0);
    await button("撤销本轮修改").click();
    await button("确认撤销").click();
    await card.getByText("已撤销 2 个文件的修改。上方仍显示原始记录。").waitFor();
    assert.equal(writes.length, 1);
    assert.equal(writes[0].revision, process.argv[3]);
    assert.equal(writes[0].confirm, true);
    await page.reload();
    await card.getByText("已撤销 2 个文件的修改。上方仍显示原始记录。").waitFor();
    assert.equal(await button("撤销本轮修改").count(), 0);
    assert.deepEqual(errors, []);
    console.log("PASS review targets, cancel, one confirmed undo and reload");
  } catch (error) {
    console.error((await page.locator("body").innerText()).slice(-1000), errors);
    throw error;
  } finally {
    await browser.close();
  }
})().catch(error => { console.error(error); process.exitCode = 1; });
