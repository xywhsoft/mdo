(async () => {
  const delay = ms => new Promise(resolve => setTimeout(resolve, ms));
  async function until(read, description) {
    for (let index = 0; index < 300; index++) {
      const value = await read();
      if (value) return value;
      await delay(40);
    }
    throw Error(description);
  }
  await until(() => document.body, "body ready");
  const report = document.createElement("pre");
  report.id = "result";
  report.hidden = true;
  document.body.append(report);
  try {
    const { t } = await import("/js/i18n.js");
    const { api, currentPageWriteToken } = await import("/js/api/client.js");
    await until(() => currentPageWriteToken(), "write token");
    const dialog = () => [...document.querySelectorAll("dialog[open]")].at(-1);
    const button = (root, key) => [...(root?.querySelectorAll("button") || [])].find(node => !node.disabled && node.textContent.trim() === t(key));
    (await until(() => button(document, "mcpQuick.add"), "Add MCP toolbar button")).click();
    await until(dialog, "quick add form opened");
    const bounds = dialog().getBoundingClientRect();
    if (bounds.left < -1 || bounds.right > innerWidth + 1) throw Error("MCP form exceeds viewport");
    const url = new URL(location.href).searchParams.get("mcp");
    dialog().querySelector('input[inputmode="url"]').value = url;
    dialog().querySelector("input[maxlength='128']").value = "Browser MCP fixture";
    button(dialog(), "mcpQuick.connect").click();
    const saved = await until(async () => {
      if (dialog()) return false;
      const { data } = await api.get("/mcp/connections");
      return data.find(row => row.name === "Browser MCP fixture" && row.activation?.state === "ready");
    }, "quick-added endpoint became ready");
    (await until(() => button(document, "mcpQuick.add"), "add another MCP")).click();
    await until(dialog, "import form opened");
    const mode = dialog().querySelector("select");
    mode.value = "json";
    mode.dispatchEvent(new Event("change", { bubbles: true }));
    dialog().querySelector("textarea").value = JSON.stringify({ mcpServers: {
      "Browser MCP fixture": { url },
      "Unknown": { type: "unsupported", url }
    } });
    button(dialog(), "mcpQuick.review").click();
    await until(() => dialog().textContent.includes(t("mcpQuick.conflict")) &&
      dialog().textContent.includes(t("mcpQuick.transportInvalid")), "batch review reported conflicts and unsupported transports");
    button(dialog(), "context.close").click();
    location.hash = "#/projects/default/new";
    const prompt = await until(() => {
      const input = document.querySelector("#prompt");
      return input?.getClientRects().length && input;
    }, "composer ready");
    prompt.focus();
    prompt.value = "/mcp";
    prompt.dispatchEvent(new Event("input", { bubbles: true }));
    const option = await until(() => [...document.querySelectorAll(".slash-menu .slash-option")]
      .find(row => row.getClientRects().length && row.querySelector("code")?.textContent === "/mcp"), "MCP slash option");
    option.click();
    await until(() => dialog()?.textContent.includes(t("mcpAvailability.title")) &&
      dialog().textContent.includes(saved.name), "bare /mcp displayed the current role service");
    report.textContent = JSON.stringify({ passed: true, width: innerWidth });
  } catch (error) {
    report.textContent = JSON.stringify({ passed: false, error: String(error), dialog: document.querySelector("dialog[open]")?.innerText });
  }
})();
