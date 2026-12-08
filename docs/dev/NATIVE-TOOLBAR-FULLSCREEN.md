# Native toolbar fullscreen presentation

On macOS 27, entering and exiting native fullscreen left the SheepStation
toolbar's button images and titles blank while its CPU text kept updating.
An ordinary AppKit window using the actual production controller reproduced
the same failure without SDL, Metal or a guest. Reapplying custom-view layout
and display invalidation did not restore the content.

A serial differential used the same bounded view/layer observer in both arms:

| Controller behavior | Windowed before | Windowed after fullscreen |
| --- | --- | --- |
| Explicit runtime toolbar hide/show | Normal | Button content blank |
| Leave runtime visibility to AppKit | Normal | Button content normal |

The second arm omitted only `NSToolbar.setVisible:` in
`SSManagedChromeController.setFullscreenHidden:`. Initial toolbar setup,
fullscreen state/menu updates and content-size restoration stayed unchanged.
Layer identities, attachment, geometry, opacity and hidden state did not expose
the internal rendering cause. This supports removing that visibility toggle;
it does not establish a general AppKit compositor diagnosis.

## Visual regression

Replay on the patched bundled application is **UNRUN** at this note's creation.
An actual-controller standalone probe may be compiled without launching it;
compilation and state getters cannot establish that toolbar pixels are correct.
Only the operator owning the GUI should enter fullscreen, with no overlapping
guest or probe input controller.

1. Capture the windowed toolbar and record the guest content size/window frame.
2. Enter and exit fullscreen twice. Observe fullscreen toolbar/hover policy
   without taking fullscreen screenshots.
3. After each exit, verify button images and text, Power/Devices menus and the
   CPU label; compare the restored content size and window frame.
4. Repeat on the real bundled SDL application even if the standalone probe passes.

The change delegates fullscreen presentation to AppKit. Permanent toolbar
absence in fullscreen is not promised, and older supported macOS versions are
visually **UNMEASURED**. No toolbar reconstruction, new presentation options or
guest display transaction behavior is part of this fix.
