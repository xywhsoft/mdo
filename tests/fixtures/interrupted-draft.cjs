const {chromium} = require(process.env.MDO_PLAYWRIGHT_PATH || 'playwright');
const assert = require('node:assert/strict');

(async () => {
  const browser = await chromium.launch({channel:'msedge', headless:true});
  const page = await browser.newPage({locale:'zh-CN'});
  page.setDefaultTimeout(15000);
  try {
    await page.route('**/*', route => new URL(route.request().url()).hostname === '127.0.0.1'
      ? route.continue() : route.abort());
    await page.goto(process.argv[2]);
    const attach = page.locator('[data-timeline-action$="/draft"]');
    await attach.waitFor();
    const composer = page.locator('#prompt'), contexts = page.locator('#composer-contexts');
    assert.equal(await contexts.isVisible(), false);
    await composer.fill('Use this plan');
    await attach.click();
    await contexts.waitFor();
    assert.equal(await composer.inputValue(), 'Use this plan');
    await attach.click();
    await page.locator('#send').click();
    await page.locator('#timeline').getByText('Reply complete', {exact:true}).first().waitFor();
  } catch (error) {
    console.error((await page.locator('body').innerText()).slice(-1400));
    throw error;
  } finally {
    await browser.close();
  }
})().catch(error => { console.error(error); process.exitCode = 1; });
