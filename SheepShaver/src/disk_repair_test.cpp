// Offline unit test for the Disk First Aid identity predicate. No guest, no emulator.
// Build+run: make -C SheepShaver disk-repair-test
#include <cassert>
#include <cstdio>
#include <string>
#include "disk_repair_text.h"

int main()
{
	// Debug alone may observe, but only either explicit confirmation feature may
	// enter the state machine that can synthesize Return.
	assert(repair_service_policy(false, false, false) == REPAIR_SERVICE_DISABLED);
	assert(repair_service_policy(false, false, true) == REPAIR_SERVICE_DEBUG_ONLY);
	assert(repair_service_policy(true, false, false) == REPAIR_SERVICE_CONFIRM);
	assert(repair_service_policy(false, true, false) == REPAIR_SERVICE_CONFIRM);
	assert(repair_service_policy(true, true, true) == REPAIR_SERVICE_CONFIRM);

	assert(repair_alert_has_identity("disk first aid checking disk"));
	assert(repair_alert_has_identity("the disk was not shut down properly"));
	assert(!repair_alert_has_identity("some other modal dialog"));
	// Completed alert -> confirmable (inline text still carries "repairs completed
	// successfully" here, no button title needed).
	assert(repair_alert_is_confirmable(
		"disk first aid  verification and repairs completed successfully.  done", ""));
	assert(repair_alert_is_confirmable(
		"the disk \xe2\x80\x9cmacintosh hd\xe2\x80\x9d did not shut down properly.  "
		"repairs completed successfully.  done", ""));

	// In-progress repair -> MUST refuse. This is the load-bearing guard.
	assert(!repair_alert_is_confirmable(
		"disk first aid  checking extents overflow file  stop", "Stop"));
	assert(!repair_alert_is_confirmable(
		"the disk \xe2\x80\x9cmacintosh hd\xe2\x80\x9d did not shut down properly.  "
		"repairing volume\xe2\x80\xa6", "Stop"));

	// Wrong dialogs -> refuse.
	assert(!repair_alert_is_confirmable(
		"are you sure you want to shut down your computer?  shut down  cancel  restart", ""));
	assert(!repair_alert_is_confirmable("repairs completed successfully.", ""));  // no identity
	assert(!repair_alert_is_confirmable("", ""));

	// Completed variant using "was not" (not "did not") phrasing, with NO recurrence of the
	// words "disk first aid" -- the case the old "did not shut down properly" alternative
	// got wrong (it only ever matched "did not", so identity here depended entirely on the
	// "disk first aid" alternative, which this text deliberately omits).
	assert(repair_alert_is_confirmable(
		"your computer crashed or was not shut down properly the last time it was used.  "
		"verification and repairs completed successfully.  done", ""));

	// #848 REAL captured data (NS_REPAIR_DEBUG=1, dirty 8.6 volume, 2026-08-06). The static
	// text is BYTE-IDENTICAL between the in-progress and completed frames of the same dialog
	// (26s apart) -- the ^1 ParamText placeholder is never expanded and "repairs completed
	// successfully" never appears in it. That is the entire root cause: no text predicate over
	// this string alone can ever confirm this dialog. The button title is what changes.
	static const char *kRealStaticText =
		"stop  verifying \xe2\x80\x9c^1\xe2\x80\x9d  your computer crashed or was not shut "
		"down properly the last time it was used.  your startup disk is being checked by "
		"disk first aid, and any problems will be repaired.";

	// 1. In-progress, real data, button still "stop" -> REFUSE. The exact state we must
	// never dismiss.
	assert(!repair_alert_is_confirmable(kRealStaticText, "stop"));

	// 2. Completed via button title -> CONFIRM. Same static_text (it does not change -- that
	// is the entire point), button title now "done".
	assert(repair_alert_is_confirmable(kRealStaticText, "done"));

	// 3. Completed via inline text -> CONFIRM. Some Systems may genuinely put the completion
	// status inline; keep that path working with no button title at all.
	assert(repair_alert_is_confirmable(
		"your computer crashed or was not shut down properly the last time it was used.  "
		"verification and repairs completed successfully.  done", ""));

	// 4. Identity absent -> REFUSE, even with button title "done". An unrelated dialog whose
	// default button happens to say Done must never be touched.
	assert(!repair_alert_is_confirmable(
		"are you sure you want to shut down your computer?", "done"));

	// #1151 ext-disabled VM alert predicate (ext_disabled_alert_is_confirmable). Text mirrors
	// joined_ditl_text() output: lowercased, items joined with double-space.
	static const char *kExtVMText =
		"there is not enough virtual memory to continue booting with extensions enabled. "
		"extensions have been disabled for this boot.  use the memory control panel to make "
		"more virtual memory available.";
	// Default button is OK -> CONFIRM.
	assert(ext_disabled_alert_is_confirmable(kExtVMText, "OK"));
	// Torn/empty button title -> still CONFIRM (Return activates the default item, which is OK).
	assert(ext_disabled_alert_is_confirmable(kExtVMText, ""));
	// The VM-off fallback presents a second alert after the first Return. It is a distinct
	// authored warning, but belongs to the same extensions-memory modal chain.
	static const char *kExtLoadText =
		"there is not enough memory to load all of your extensions. this may result in the "
		"loss of network and other important functions.  to make more memory available, remove "
		"one or more extensions from the extensions folder or reduce the size of the ram disk "
		"and/or disk cache in the memory control panel then restart your macintosh.";
	assert(ext_disabled_alert_is_confirmable(kExtLoadText, "OK"));
	assert(ext_disabled_alert_is_confirmable(kExtLoadText, ""));
	// Identity requires BOTH "not enough virtual memory" AND "extensions": a low-VM dialog that
	// is not the extensions-disable alert must NOT match.
	assert(!ext_disabled_alert_is_confirmable(
		"there is not enough virtual memory to open \xe2\x80\x9csimpletext\xe2\x80\x9d.", "OK"));
	// "extensions" alone is insufficient: require the second alert's complete identity phrase
	// and its Memory-control-panel remediation so an unrelated low-memory alert is untouched.
	assert(!ext_disabled_alert_is_confirmable(
		"there is not enough memory to load an extension.", "OK"));
	// Unrelated dialog -> REFUSE.
	assert(!ext_disabled_alert_is_confirmable(
		"are you sure you want to shut down your computer?", "OK"));
	// A non-OK default button on the (specific) alert -> defensively REFUSE.
	assert(!ext_disabled_alert_is_confirmable(kExtVMText, "cancel"));
	// Cross-exclusivity: the disk-repair completion alert must NOT match the VM predicate, and the
	// VM alert must NOT match the disk-repair predicate.
	assert(!ext_disabled_alert_is_confirmable(
		"your computer crashed or was not shut down properly the last time it was used.  "
		"verification and repairs completed successfully.  done", "done"));
	assert(!repair_alert_is_confirmable(kExtVMText, "ok"));

	printf("disk_repair_test: all assertions passed\n");
	return 0;
}
