# File chooser interception

Agent input automatically enables native file-picker interception. For
`outcome:"file_chooser_open",completed:false`, do not repeat the opening click.
Use `browser_choosers(action="list")` and observe the current document. Provide
the exact pending `chooser` ID instead of `target` to
`browser_upload(action="set",document=<fresh id>,chooser=<picker id>,files=[...])`.
For a directory input, provide `directory={path:...,space:...,name:...}` instead
of files, preserving the same opaque chooser identity and fresh document.
The source paths still belong to the original task host. Native delivery pins
the actual input and consumes the picker only when assigning its files.
Alternatively use `browser_chooser_cancel(action="cancel",chooser=<exact id>)`.
Cancellation preserves previous selected files and dispatches an untrusted
cancel event; inspect any dialog/popup checkpoint rather than repeating it.
Expired/stale/unsupported pickers require a fresh observation or manual control,
never a guessed node, raw protocol ID or browser-device path. Only the user can
return control after takeover; using the OS picker requires another user click.
