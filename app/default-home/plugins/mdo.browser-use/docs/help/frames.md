# Frames and document identity

Read browser_observe on the exact selected tab. Use only frame identities and document identities returned by that fresh observation. Do not infer a frame from its URL, numeric protocol ID, array index or window.frames.

Element targets may carry their observed frame identity; keep element references tied to the same observed document. For browser_evaluate, select the observed frame.id and its frame.document as frame and frame_document, together with the tab document. Navigation in either the tab or frame invalidates its old identities. Observe again after a stale or ambiguous target.

Cross-origin frames require native routing, not a page-script fallback. Unsupported or opaque content may need authorized visual interaction or manual control. browser_help(topic="javascript") and browser_help(topic="visual") describe those separate paths.
