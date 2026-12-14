# DOM input, selection and drag

DOM `fill`, `type` and `key` focus the exact original control without clicking
it. They require a host with native target-focus fencing. An Enter key on a
button therefore does not add an extra activation click. Focus itself can run
website handlers; if it moves elsewhere, replaces the control, opens a dialog or
starts a download, inspect the checkpoint instead of repeating focus or text.
Responding does not resume the original input. A successful fill reports
`verification:"field_state"`; append-only type and keys still require checking
the website result. Do not retry an unsupported old host unchanged.

For an HTML select, use `browser_observe(mode="options",document=<fresh id>,
target=<exact select>)` to read labels/indices/disabled states. Follow its
`next_offset`; a clipped label should be selected by observed index. Then use
`browser_act(op="select",choices=[{index:...}])`, or one exact label/value per
choice. Multi-select replaces the entire set; `choices=[]` clears it. Custom
dropdown widgets need their visible controls. Select emits one controlled DOM
input/change pair (`events_trusted:false`); verify the website's business result.
If the page overrides the result, inspect it instead of repeating the selection.

Use `browser_act(op="drag",document=<fresh id>,target=<precise source>,
destination=<precise drop target>)` for a native pointer/HTML5 drag. Both targets
must be visible together; this version cannot drag through offscreen regions.
Read the returned observation and verify the website's actual drop result.
`verification:"native_delivery"` does not mean the website saved the change.
Never repeat an uncertain drag without inspecting its effects. Native cleanup
failure requires ending the affected browser. Dragging does not upload files;
do not pass local paths, raw data or coordinates without a completed image as
target locators.
