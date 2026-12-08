# OHCI HID report-buffer DMA state

`usb_hid_mouse_report()` consumes pending motion, button transitions and report
counters. The OHCI endpoint previously called it on live state before writing the
report buffer. A failed buffer DMA therefore consumed input without delivering its
bytes. `reports_sent` could also make the frontend retire an absolute correction.

Endpoint 1 now generates against a copy of `UsbHidMouse` and commits that copy only
after the report-buffer write succeeds. The existing OHCI region lock already
excludes concurrent host-input mutations. This bounds the transaction to report
buffer DMA; it does not add rollback for subsequent TD/ED completion writeback.
Quiet NAKs still commit queue maintenance, such as clearing an exhausted overflow
convergence flag, because they attempt no report-buffer DMA. Discarding that state
would make subsequent rapid clicks disappear under a stale overflow flag.

`test_dev_usb_ohci` covers first-page failure, partial write followed by second-page
failure, retry, rapid Down/Up preservation, clamped-motion carry, complete healthy
state/packet parity, and a final NAK without duplicate delivery. Partial guest-buffer
bytes may exist after failure, but the TD remains pending and HID state is unchanged.
The new test fails against the original production body at the unchanged-state
assertion and passes with the transactional body. The separate HID, ADB key-ring and
host-input tests also pass.

This source defect is **not established as the cause** of guest 16668's observed
absolute-pointer residual or premature click. No live DMA-failure witness links
them. Correction gain, deadband, frame retirement, button sequencing and keyboard
handling are unchanged. No live guest or GUI acceptance was performed for this fix.
