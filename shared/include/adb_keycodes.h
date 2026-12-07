/*
 *  adb_keycodes.h - Apple Extended Keyboard II raw ADB key codes for the
 *                   modifier positions, and the left/right distinctness contract.
 *
 *  Header-only and free of SDL, guest, and host dependencies so the machine-layer
 *  unit suite can exercise it (see SheepShaver/src/machine/test_adb_modifier_keycodes.cpp).
 *
 *  WHY THIS EXISTS
 *  ---------------
 *  The SDL key translation in shared/SDL/video_sdl3.cpp used to fold every
 *  right-hand modifier onto its left-hand code (RSHIFT->0x38, RCTRL->0x36,
 *  RALT->0x3a). SheepShaver reports keyboard type 0x05 in ADB register 3
 *  (SheepShaver/src/adb.cpp, "keyboardtype" pref) — that is an Apple Extended
 *  Keyboard II, which has physically distinct right-hand Shift, Option and
 *  Control keys with their own raw codes. Folding them made the guest's KeyMap
 *  indistinguishable from a left-hand press, so guest software that reads the
 *  raw KeyMap could not tell the two sides apart.
 *
 *  ADB RAW CODES ARE NOT CARBON VIRTUAL KEY CODES
 *  ----------------------------------------------
 *  These are the codes the keyboard puts on the ADB bus, which is what
 *  ADBKeyDown()/ADBKeyUp() take and what the guest's KeyMap is indexed by.
 *  They are NOT the later Carbon kVK_* virtual key codes; the two sets disagree
 *  precisely in this region (ADB 0x3b-0x3e are the arrow keys, whereas the
 *  Carbon arrows are 0x7b-0x7e — exactly the range the right-hand modifiers
 *  occupy in ADB). Mixing the two conventions is the classic way to make arrows
 *  and right-hand modifiers alias each other, so the enum below is deliberately
 *  explicit about which convention it speaks.
 *
 *  There is no separate right-hand Command code: both Command keys report 0x37
 *  on the ADB bus. That is the hardware's behaviour, not an omission here, and
 *  ADB_MODIFIER_COMMAND is intentionally side-less to keep callers from
 *  inventing a distinction the bus cannot carry.
 *
 *  Source: Apple Extended Keyboard II raw ADB key codes (Inside Macintosh:
 *  Devices, ADB chapter; the same table SheepShaver's existing event2keycode
 *  entries for 0x3b-0x3e arrows and 0x72-0x79 navigation already follow).
 *  Hardware constants only — no donor code.
 */

#ifndef ADB_KEYCODES_H
#define ADB_KEYCODES_H

// Logical modifier positions an input transport can distinguish.
enum ADBModifier {
	ADB_MODIFIER_SHIFT_LEFT = 0,
	ADB_MODIFIER_SHIFT_RIGHT,
	ADB_MODIFIER_CONTROL_LEFT,
	ADB_MODIFIER_CONTROL_RIGHT,
	ADB_MODIFIER_OPTION_LEFT,
	ADB_MODIFIER_OPTION_RIGHT,
	ADB_MODIFIER_COMMAND,		// no side: both Command keys share one ADB code
	ADB_MODIFIER_CAPS_LOCK,
	ADB_MODIFIER_COUNT
};

// Raw ADB key code for a modifier position, or -1 if the position is unknown.
static inline int ADBModifierKeycode(int modifier)
{
	switch (modifier) {
		case ADB_MODIFIER_SHIFT_LEFT:    return 0x38;
		case ADB_MODIFIER_SHIFT_RIGHT:   return 0x7b;
		case ADB_MODIFIER_CONTROL_LEFT:  return 0x36;
		case ADB_MODIFIER_CONTROL_RIGHT: return 0x7d;
		case ADB_MODIFIER_OPTION_LEFT:   return 0x3a;
		case ADB_MODIFIER_OPTION_RIGHT:  return 0x7c;
		case ADB_MODIFIER_COMMAND:       return 0x37;
		case ADB_MODIFIER_CAPS_LOCK:     return 0x39;
		default:                         return -1;
	}
}

// True when the code names the same guest modifier as `modifier`, whichever side
// it came from. Callers that only care "is Shift down" should ask this rather
// than comparing against the left-hand code and silently missing the right key.
static inline bool ADBModifierMatches(int modifier, int keycode)
{
	switch (modifier) {
		case ADB_MODIFIER_SHIFT_LEFT:
		case ADB_MODIFIER_SHIFT_RIGHT:
			return keycode == 0x38 || keycode == 0x7b;
		case ADB_MODIFIER_CONTROL_LEFT:
		case ADB_MODIFIER_CONTROL_RIGHT:
			return keycode == 0x36 || keycode == 0x7d;
		case ADB_MODIFIER_OPTION_LEFT:
		case ADB_MODIFIER_OPTION_RIGHT:
			return keycode == 0x3a || keycode == 0x7c;
		case ADB_MODIFIER_COMMAND:
			return keycode == 0x37;
		case ADB_MODIFIER_CAPS_LOCK:
			return keycode == 0x39;
		default:
			return false;
	}
}

// The ADB arrow codes, named here only so the distinctness test can assert that
// no modifier ever collides with one. Getting this wrong is the exact failure
// the Carbon/ADB confusion above produces.
#define ADB_KEY_ARROW_LEFT  0x3b
#define ADB_KEY_ARROW_RIGHT 0x3c
#define ADB_KEY_ARROW_DOWN  0x3d
#define ADB_KEY_ARROW_UP    0x3e

#endif	// ADB_KEYCODES_H
