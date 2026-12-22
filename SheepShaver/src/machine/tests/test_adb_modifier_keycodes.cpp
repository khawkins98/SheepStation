/*
 *  test_adb_modifier_keycodes.cpp - Left/right modifier distinctness on the ADB bus.
 *
 *  Guards the contract in shared/include/adb_keycodes.h: SheepShaver advertises an
 *  Apple Extended Keyboard II (ADB register 3 handler 0x05), so the right-hand
 *  Shift/Option/Control keys must reach the guest as their own raw codes instead of
 *  being folded onto the left-hand ones.
 *
 *  The collision assertions are the load-bearing part. ADB raw codes and Carbon
 *  virtual key codes disagree exactly here — the ADB arrows are 0x3b-0x3e while the
 *  Carbon arrows are 0x7b-0x7e, which is the range the ADB right-hand modifiers use.
 *  Import the wrong convention and right Shift becomes the Left arrow key.
 */
#include "adb_keycodes.h"
#include <assert.h>
#include <stdio.h>

static int n_pass = 0;
#define CHECK(cond) do { assert(cond); n_pass++; } while (0)

int main()
{
	// --- Exact Apple Extended Keyboard II raw codes ---
	CHECK(ADBModifierKeycode(ADB_MODIFIER_SHIFT_LEFT)    == 0x38);
	CHECK(ADBModifierKeycode(ADB_MODIFIER_SHIFT_RIGHT)   == 0x7b);
	CHECK(ADBModifierKeycode(ADB_MODIFIER_CONTROL_LEFT)  == 0x36);
	CHECK(ADBModifierKeycode(ADB_MODIFIER_CONTROL_RIGHT) == 0x7d);
	CHECK(ADBModifierKeycode(ADB_MODIFIER_OPTION_LEFT)   == 0x3a);
	CHECK(ADBModifierKeycode(ADB_MODIFIER_OPTION_RIGHT)  == 0x7c);
	CHECK(ADBModifierKeycode(ADB_MODIFIER_COMMAND)       == 0x37);
	CHECK(ADBModifierKeycode(ADB_MODIFIER_CAPS_LOCK)     == 0x39);

	// --- Unknown positions are refused, not silently mapped to a real key ---
	CHECK(ADBModifierKeycode(-1) == -1);
	CHECK(ADBModifierKeycode(ADB_MODIFIER_COUNT) == -1);

	// --- The regression this exists for: the two sides are distinct ---
	CHECK(ADBModifierKeycode(ADB_MODIFIER_SHIFT_LEFT) !=
	      ADBModifierKeycode(ADB_MODIFIER_SHIFT_RIGHT));
	CHECK(ADBModifierKeycode(ADB_MODIFIER_CONTROL_LEFT) !=
	      ADBModifierKeycode(ADB_MODIFIER_CONTROL_RIGHT));
	CHECK(ADBModifierKeycode(ADB_MODIFIER_OPTION_LEFT) !=
	      ADBModifierKeycode(ADB_MODIFIER_OPTION_RIGHT));

	// --- Every distinct position occupies a distinct code, except Command, which
	//     genuinely has only one code on the ADB bus for both physical keys ---
	for (int a = 0; a < ADB_MODIFIER_COUNT; a++) {
		for (int b = a + 1; b < ADB_MODIFIER_COUNT; b++)
			CHECK(ADBModifierKeycode(a) != ADBModifierKeycode(b));
	}

	// --- No modifier may alias an arrow key (the Carbon/ADB confusion) ---
	for (int m = 0; m < ADB_MODIFIER_COUNT; m++) {
		const int code = ADBModifierKeycode(m);
		CHECK(code != ADB_KEY_ARROW_LEFT);
		CHECK(code != ADB_KEY_ARROW_RIGHT);
		CHECK(code != ADB_KEY_ARROW_DOWN);
		CHECK(code != ADB_KEY_ARROW_UP);
	}

	// --- Every modifier code fits the guest's 128-bit KeyMap, which ADBKeyDown
	//     indexes as key_states[code >> 3] with bit (~code & 7) ---
	for (int m = 0; m < ADB_MODIFIER_COUNT; m++) {
		const int code = ADBModifierKeycode(m);
		CHECK(code >= 0 && code < 128);
		CHECK((code >> 3) < 16);
	}

	// --- "Is this modifier down" must accept either side ---
	CHECK(ADBModifierMatches(ADB_MODIFIER_SHIFT_LEFT, 0x38));
	CHECK(ADBModifierMatches(ADB_MODIFIER_SHIFT_LEFT, 0x7b));
	CHECK(ADBModifierMatches(ADB_MODIFIER_SHIFT_RIGHT, 0x38));
	CHECK(ADBModifierMatches(ADB_MODIFIER_CONTROL_RIGHT, 0x36));
	CHECK(ADBModifierMatches(ADB_MODIFIER_CONTROL_LEFT, 0x7d));
	CHECK(ADBModifierMatches(ADB_MODIFIER_OPTION_LEFT, 0x7c));
	CHECK(ADBModifierMatches(ADB_MODIFIER_OPTION_RIGHT, 0x3a));
	CHECK(ADBModifierMatches(ADB_MODIFIER_COMMAND, 0x37));
	CHECK(ADBModifierMatches(ADB_MODIFIER_CAPS_LOCK, 0x39));

	// --- ...but must not accept an unrelated key, including the arrows ---
	CHECK(!ADBModifierMatches(ADB_MODIFIER_SHIFT_LEFT, 0x36));
	CHECK(!ADBModifierMatches(ADB_MODIFIER_COMMAND, 0x3a));
	CHECK(!ADBModifierMatches(ADB_MODIFIER_SHIFT_RIGHT, ADB_KEY_ARROW_LEFT));
	CHECK(!ADBModifierMatches(ADB_MODIFIER_OPTION_RIGHT, ADB_KEY_ARROW_UP));
	CHECK(!ADBModifierMatches(ADB_MODIFIER_CONTROL_RIGHT, ADB_KEY_ARROW_DOWN));
	CHECK(!ADBModifierMatches(-1, 0x38));
	CHECK(!ADBModifierMatches(ADB_MODIFIER_COUNT, 0x38));

	printf("test_adb_modifier_keycodes: %d checks passed\n", n_pass);
	return 0;
}
