# Cryptomatte viewer preview

Open the Cryptomatte node's properties, select its input's layer, and enable
**viewer preview**. View the node or its direct input in the active viewer,
with A/B comparison off. Use RGB/RGBA display. ID colors distinguish objects;
selected IDs are highlighted. Hovering shows a manifest name or raw ID.
**pick mattes** adds objects, **remove** removes them, and Undo restores an edit.
Q hides or restores the preview with the other viewer overlays.

This preview changes only the displayed texture. It does not edit the node's
parameters or rendered pixels and is not saved with the comp. The older
**preview colours** parameter changes output RGB; leave that parameter off
when using the viewer-only preview. Closing or folding the node's panel hides
the overlay.

The layer menu discovers standard Cryptomatte layers, Unreal ActorHitProxyMask,
and custom names declared in Cryptomatte EXR metadata. Unrelated numbered
beauty/AOV layers keep normal image filtering.

At reduced resolution, coverage is combined by ID and the strongest ranks that
fit in the available channels are retained. IDs are never averaged as numbers.
Playback keeps full floats for frames with ranked channel pairs, including custom names whose header may be unavailable after a merge. These frames bypass the half-float viewer disk cache. Standard RGBA beauty frames use the normal half-float caches.

## Validation and limits

The regression test covers custom layer discovery, exclusion of numbered beauty
layers, selected-ID colors, unchanged source pixels, missing layers, and proxy
ID/coverage values. Local artist EXRs were also checked for selection by name
and raw ID, including fractional coverage. The editor was checked for preview,
hover names, picking, removal, Undo, Q and manual save.

This first implementation supports the active viewer on the Cryptomatte node
or its direct input. Broader viewer contexts, more renderer fixtures and actual
multi-frame production playback remain review work. Artist EXRs, local paths,
build tools and binaries are not part of the source change.
