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

Two round trips on the complete 74703e6c bundled application passed on the
installed Standard / v02.28 / guest-controlled-VM-started / 256 MiB arm.
Guest 54073, lease `20261208-035350.53907`, retained guest dimensions and restored
the original content/window frame. Both viewed post-exit captures retained every
button glyph/title, CPU text updated, and Power/Devices menus opened normally.
No fullscreen screenshots were taken. During the observed fullscreen state AX
exposed the toolbar; permanent absence or hover behavior is not established.
Exact snapshots, captures and final normal POWERDOWN/exit-0 log are in the private
overnight packet `747-live/standard-1/`. See the
[overnight report](APP-OVERNIGHT-STRESS-2026-12-07.md).

For later regressions:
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
