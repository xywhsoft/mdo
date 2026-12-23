addEventListener("DOMContentLoaded", async () => {
  const result = document.createElement("pre");
  result.id = "result";
  result.hidden = true;
  const frame = () => new Promise(resolve => requestAnimationFrame(resolve));
  try {
    const log = document.querySelector("#timeline");
    const pane = log.parentElement;
    const deadline = performance.now() + 12000;
    while (log.children.length < 4 || pane.scrollHeight < pane.clientHeight * 2) {
      if (performance.now() > deadline) throw Error("No scrollable history");
      await frame();
    }
    const times = [];
    let previous = await frame();
    const initial = log.firstElementChild.textContent;
    let peakNodes = 0;
    for (let i = 0; i < 240; i++) {
      pane.scrollTop = i % 60 < 32 ? Math.max(0, pane.scrollTop - 600) :
        Math.min(pane.scrollHeight, pane.scrollTop + 600);
      const stamp = await frame();
      times.push(stamp - previous);
      previous = stamp;
      peakNodes = Math.max(peakNodes, log.children.length);
    }
    times.sort((a, b) => a - b);
    result.textContent = JSON.stringify({ passed: true, frames: times.length,
      scroll_p95_ms: +times[227].toFixed(2), scroll_max_ms: +times.at(-1).toFixed(2),
      frames_over_50_ms: times.filter(n => n > 50).length,
      peak_nodes: peakNodes, loaded_more: log.firstElementChild.textContent !== initial });
  } catch (error) {
    result.textContent = JSON.stringify({ passed: false, error: error.message });
  }
  document.body.append(result);
});
