import { uiMessage, setUiAttribute } from "../../i18n.js";

// An empty editor does not trigger Stop or Continue through form submission.
export function renderComposerAction(button, { running, hasDraft, sendDisabled,
  stopDisabled, stopBusy, queue, resume, resumeDisabled, resumeBusy,
  stopLabel = uiMessage("shell.stop") }) {
  const stopping = Boolean(running && !hasDraft);
  const continuing = Boolean(!running && resume && !hasDraft);
  button.dataset.action = stopping ? "stop" : continuing ? "resume" : "send";
  button.type = stopping || continuing ? "button" : "submit";
  button.classList.toggle("send-button", !stopping);
  button.classList.toggle("stop-button", stopping);
  button.disabled = Boolean(stopping ? stopDisabled : continuing ? resumeDisabled : sendDisabled);
  if (stopping || continuing) button.setAttribute("aria-disabled", String(Boolean(stopping ? stopBusy : resumeBusy)));
  else button.removeAttribute("aria-disabled");
  const label = stopping ? stopLabel : continuing ? uiMessage(resumeBusy ? "recovery.continuing" : "recovery.resume")
    : resume ? uiMessage("composer.sendAfterStop", {}, "放弃上一轮，发送新消息") : queue
    ? uiMessage("composer.queue", {}, "加入待发送队列")
    : uiMessage("shell.send", {}, "发送任务");
  setUiAttribute(button, "title", label);
  setUiAttribute(button, "aria-label", label);
}
