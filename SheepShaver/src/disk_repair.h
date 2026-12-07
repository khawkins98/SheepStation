// Auto-confirm the completed Disk First Aid alert (see
// docs/superpowers/specs/2026-08-06-auto-confirm-disk-repair-design.md).
#ifndef DISK_REPAIR_H
#define DISK_REPAIR_H

#include "sysdeps.h"

// Returns the front WindowPtr when it is an actionable, VISIBLE modal dialog whose DITL text
// identifies a COMPLETED Disk First Aid repair; 0 otherwise. All guest reads are bounds-guarded,
// and any unsafe read yields 0 (fail closed). Safe to call from the tick thread.
extern uint32 disk_repair_find_confirmable_dialog(void);

// Is the feature enabled? env NS_AUTO_CONFIRM_REPAIR overrides the `autorepair` pref; default on.
extern bool disk_repair_enabled(void);

// #1151 diagnostic: auto-confirm the "not enough Virtual Memory -> extensions disabled" startup
// alert with Return so a headless boot proceeds past the modal. env NS_M18_AUTO_OK_EXT_DIALOG,
// DEFAULT-OFF (never dismiss a real user's VM warning silently).
extern bool disk_repair_ext_ok_enabled(void);

// One poll of the detect/settle/confirm machine. Call at ~4 Hz from the tick thread.
extern void disk_repair_service(void);

// Re-arm for a new boot generation (restart). Mirrors e2e_reset_shutdown_state().
extern void disk_repair_reset(void);

// Close the default-off repair attribution interval at the already-qualified
// settled-Finder event. No-op unless a positive repair identity started it.
extern void disk_repair_phase_finish_at_finder(uint32 ticks);

#endif // DISK_REPAIR_H
