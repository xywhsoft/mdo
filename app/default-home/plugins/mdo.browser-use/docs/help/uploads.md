# File and directory uploads

For an authorized file upload, observe an exact HTML file input (including a
hidden `fileinput`) and call `browser_upload(action="set",document=<fresh id>,
target=<exact input>,files=[{path:<task-host source>,space:"workspace"}])`.
Paths refer to the original task device, not the device displaying the browser.
An optional `name` overrides the safe basename; never paste file bytes/Base64
into tools. Limits are sixteen regular files, 32 MiB per file and 64 MiB in total.
For an observed directory input, use
`browser_upload(action="set",document=<fresh id>,target=<exact input>,
directory={path:"...",space:"workspace",name:"optional-root-name"})` instead of
files. Never mix `directory` and `files`. Relative paths, including `"."`,
resolve in the original task workspace; the default selected-root name comes
from that original directory. The optional safe name overrides only that root
name, preserving the complete relative hierarchy. Limits are 128 files, 128
subdirectories and 16 directory levels, with the same byte budgets. Empty
subdirectories remain staged, but HTML FileList cannot represent them; a root
with no files is rejected. Directory changes during transfer stop assignment.
The browser panel is revealed before selection. Unsupported clients fail before
source reads. Arbitrary OS pickers remain outside this interface.
Assignment verifies FileList, not website acceptance. Follow the website's
actual upload/submit result. Keep `transfer.ticket`; use `browser_upload_status`
to inspect it. Only call `browser_upload(action="release",ticket=<exact ticket>,
confirmed=true)` after the website has consumed the files. Cancellation and
navigation can leave assigned files retained for delayed submission. A dialog,
popup or uncertain reply is a checkpoint to inspect, never a reason to assign
the same files again. Ending the browser also reclaims its retained transfers.

Use `browser_upload(action="clear",document=<fresh id>,target=<exact input>)`
to clear a selection without source files. This performs one controlled DOM
change (`input_method:"dom_file_clear",events_trusted:false`) and verifies the
empty FileList; an already empty control emits no events. Clearing a control
does not release a prior upload's bytes: scripts may still hold its File objects.
Keep/release the prior transfer ticket according to actual website consumption.
Transfer status describes its saved assignment, not the current input value;
observe the input again to inspect its current `selected_count`.
