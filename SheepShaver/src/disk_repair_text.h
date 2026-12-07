// Pure identity predicate for the completed Disk First Aid alert. Header-only and
// guest-free so it unit-tests offline (see disk_repair_test.cpp).
//
// #848: the completion signal moved from the static DITL text (which never changes at
// runtime -- SetDialogItemText/ParamText write live text into the item's Handle, not the
// inline DITL bytes) to the DEFAULT BUTTON's live title (Stop -> Done), which the caller
// reads out of the live ControlRecord. The identity check stays on the static text: the
// identity paragraph IS authored in the resource and does not change, so reading it inline
// is correct and already worked.
#ifndef DISK_REPAIR_TEXT_H
#define DISK_REPAIR_TEXT_H

#include <string>

enum RepairServicePolicy {
	REPAIR_SERVICE_DISABLED,
	REPAIR_SERVICE_DEBUG_ONLY,
	REPAIR_SERVICE_CONFIRM
};

// Keep debug-only observation structurally distinct from either input-authoring
// feature. This pure policy is tested offline so turning both confirmation gates
// off can never accidentally silence the tick-thread WindowList heartbeat again.
static inline RepairServicePolicy repair_service_policy(bool repair_confirm,
	                                                     bool extension_confirm,
	                                                     bool debug)
{
	if (repair_confirm || extension_confirm) return REPAIR_SERVICE_CONFIRM;
	return debug ? REPAIR_SERVICE_DEBUG_ONLY : REPAIR_SERVICE_DISABLED;
}

// Lowercase + trim leading/trailing whitespace, for an exact (not substring) button-title
// compare. A substring test against a short common word like "done" could false-positive on
// unrelated body copy, which is exactly why the button title is compared separately from
// static_text rather than folded into one joined string.
static inline std::string repair_text_normalize(const std::string &in)
{
	std::string out(in);
	for (char &c : out)
		if (c >= 'A' && c <= 'Z') c += 32;
	size_t start = out.find_first_not_of(" \t\r\n");
	if (start == std::string::npos) return std::string();
	size_t end = out.find_last_not_of(" \t\r\n");
	return out.substr(start, end - start + 1);
}

static inline bool repair_alert_is_confirmable(const std::string &static_text,
                                                const std::string &default_button_title)
{
	const bool identity =
		static_text.find("disk first aid") != std::string::npos ||
		static_text.find("not shut down properly") != std::string::npos;
	if (!identity) return false;

	const bool completed_by_button =
		repair_text_normalize(default_button_title) == "done";
	const bool completed_by_text =
		static_text.find("repairs completed successfully") != std::string::npos;
	return completed_by_button || completed_by_text;
}

static inline bool repair_alert_has_identity(const std::string &static_text)
{
	return static_text.find("disk first aid") != std::string::npos ||
	       static_text.find("not shut down properly") != std::string::npos;
}

// #1151: the Mac OS startup alerts that report either insufficient Virtual Memory with
// extensions enabled or insufficient memory to load all extensions. Their default button
// is OK. The VM-off fallback can show both alerts in sequence, so recognizing only the first
// leaves the diagnostic parked on the second and falsely labels that state a bare desktop.
// Confirming them (Return) lets a HEADLESS diagnostic boot proceed PAST the modal chain --
// otherwise ModalDialog polls forever with no click available, which looks like a hang but
// is the guest waiting for input (thread-2 characterization, VM-off crossing). Diagnostic
// reuse of the disk-repair auto-confirm machine, gated SEPARATELY (NS_M18_AUTO_OK_EXT_DIALOG)
// so the default-on disk-repair path never silently dismisses this warning for a real user.
// Identity on the authored body text (specific enough to stand alone); the button title read
// can be torn, so an empty/OK title is accepted -- Return activates whichever item is the
// default, which for this alert is OK by construction.
static inline bool ext_disabled_alert_is_confirmable(const std::string &static_text,
                                                     const std::string &default_button_title)
{
	const bool vm_disabled_identity =
		static_text.find("not enough virtual memory") != std::string::npos &&
		static_text.find("extensions") != std::string::npos;
	const bool extensions_load_identity =
		static_text.find("not enough memory to load all of your extensions") != std::string::npos &&
		static_text.find("memory control panel") != std::string::npos;
	const bool identity = vm_disabled_identity || extensions_load_identity;
	if (!identity) return false;
	const std::string btn = repair_text_normalize(default_button_title);
	return btn == "ok" || btn.empty();
}

#endif // DISK_REPAIR_TEXT_H
