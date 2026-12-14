# Start and inspect a browser

Use the Browser Use tools actually available in the current tool catalog.
Start with `browser_tabs(action="clients")`, then use `browser_open` with the
chosen client. `browser_tabs` is read-only; mutations use `browser_open`,
`browser_navigate` or `browser_act`. `browser_observe` and `browser_wait` return
completed observations/conditions, not pending UI receipts.
Choose the explicit display client and tab; do not guess a browser by its URL.

Read a fresh page observation before acting. Prefer element references or precise
semantic locators. A stale document or ambiguous match requires a fresh observation.

For unusual input, frames, dialogs, file transfers or uncertain effects, read the matching browser_help topic before acting.
