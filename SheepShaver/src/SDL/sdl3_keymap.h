/*
 *  sdl3_keymap.h - Pure SDL3 scancode/keysym -> Apple Extended Keyboard II raw ADB keycode map.
 *
 *  Header-only and free of emulator globals or runtime SDL_*() calls so unit tests
 *  can include it directly with SDL3 headers only.
 *  Hotkey policy (Ctrl/Opt/Cmd + Tab/Return/Escape/F1) remains in video_sdl3.cpp's
 *  event2keycode() wrapper.
 */

#ifndef MACEMU_SDL3_KEYMAP_H
#define MACEMU_SDL3_KEYMAP_H

#ifndef SDL_MAJOR_VERSION
#include <SDL3/SDL.h>
#endif

#if SDL_VERSION_ATLEAST(3, 0, 0)

#include "adb_keycodes.h"

#define SDL3_KEYCODE_INVALID (-1)

static inline int sdl3_key_to_mac_keycode(SDL_Scancode scancode, SDL_Keycode keycode)
{
	// Physical JIS and ISO keys: match USB HID scancodes before SDLK_* keysyms
	// so host layouts (and SDL3 Cocoa/IME reporting SDLK_UNKNOWN or colliding
	// keysyms such as SDLK_GRAVE / SDLK_BACKSLASH / SDLK_LESS / SDLK_UNDERSCORE /
	// SDLK_COMMA) land on the exact Apple Extended Keyboard II / JIS / ISO raw
	// ADB keycodes instead of returning SDL3_KEYCODE_INVALID or colliding with ANSI keys.
	// Original fix verified against SDL3 SDL_scancode.h / SDL_keycode.h and
	// kanjitalk755/macemu 78c5a920df (absent upstream too).
	switch (scancode) {
	case SDL_SCANCODE_NONUSBACKSLASH: return 0x0a; // ISO section/tilde/backslash key between Left Shift and Z
	case SDL_SCANCODE_KP_COMMA:       return 0x5f; // JIS keypad comma
	case SDL_SCANCODE_INTERNATIONAL1: return 0x5e; // JIS underscore / ro
	case SDL_SCANCODE_INTERNATIONAL3: return 0x5d; // JIS yen / pipe
	case SDL_SCANCODE_LANG1:          return 0x68; // JIS kana
	case SDL_SCANCODE_LANG2:          return 0x66; // JIS eisu
	default: break;
	}

	switch (keycode) {
	case SDLK_A: return 0x00;
	case SDLK_B: return 0x0b;
	case SDLK_C: return 0x08;
	case SDLK_D: return 0x02;
	case SDLK_E: return 0x0e;
	case SDLK_F: return 0x03;
	case SDLK_G: return 0x05;
	case SDLK_H: return 0x04;
	case SDLK_I: return 0x22;
	case SDLK_J: return 0x26;
	case SDLK_K: return 0x28;
	case SDLK_L: return 0x25;
	case SDLK_M: return 0x2e;
	case SDLK_N: return 0x2d;
	case SDLK_O: return 0x1f;
	case SDLK_P: return 0x23;
	case SDLK_Q: return 0x0c;
	case SDLK_R: return 0x0f;
	case SDLK_S: return 0x01;
	case SDLK_T: return 0x11;
	case SDLK_U: return 0x20;
	case SDLK_V: return 0x09;
	case SDLK_W: return 0x0d;
	case SDLK_X: return 0x07;
	case SDLK_Y: return 0x10;
	case SDLK_Z: return 0x06;

	case SDLK_1: case SDLK_EXCLAIM: return 0x12;
	case SDLK_2: case SDLK_AT: return 0x13;
	case SDLK_3: case SDLK_HASH: return 0x14;
	case SDLK_4: case SDLK_DOLLAR: return 0x15;
	case SDLK_5: return 0x17;
	case SDLK_6: return 0x16;
	case SDLK_7: return 0x1a;
	case SDLK_8: return 0x1c;
	case SDLK_9: return 0x19;
	case SDLK_0: return 0x1d;

	case SDLK_GRAVE: case 167: return 0x32;
	case SDLK_MINUS: case SDLK_UNDERSCORE: return 0x1b;
	case SDLK_EQUALS: case SDLK_PLUS: return 0x18;
	case SDLK_LEFTBRACKET: return 0x21;
	case SDLK_RIGHTBRACKET: return 0x1e;
	case SDLK_BACKSLASH: return 0x2a;
	case SDLK_SEMICOLON: case SDLK_COLON: return 0x29;
	case SDLK_APOSTROPHE: case SDLK_DBLAPOSTROPHE: return 0x27;
	case SDLK_COMMA: case SDLK_LESS: return 0x2b;
	case SDLK_PERIOD: case SDLK_GREATER: return 0x2f;
	case SDLK_SLASH: case SDLK_QUESTION: return 0x2c;

	case SDLK_TAB: return 0x30;
	case SDLK_RETURN: return 0x24;
	case SDLK_SPACE: return 0x31;
	case SDLK_BACKSPACE: return 0x33;

	case SDLK_DELETE: return 0x75;
	case SDLK_INSERT: return 0x72;
	case SDLK_HOME: case SDLK_HELP: return 0x73;
	case SDLK_END: return 0x77;
	case SDLK_PAGEUP: return 0x74;
	case SDLK_PAGEDOWN: return 0x79;

	// Right-hand modifiers carry their own Apple Extended Keyboard II codes;
	// Command shares a single code on the ADB bus. See include/adb_keycodes.h.
	case SDLK_LCTRL: return ADBModifierKeycode(ADB_MODIFIER_CONTROL_LEFT);
	case SDLK_RCTRL: return ADBModifierKeycode(ADB_MODIFIER_CONTROL_RIGHT);
	case SDLK_LSHIFT: return ADBModifierKeycode(ADB_MODIFIER_SHIFT_LEFT);
	case SDLK_RSHIFT: return ADBModifierKeycode(ADB_MODIFIER_SHIFT_RIGHT);
	case SDLK_LALT: return ADBModifierKeycode(ADB_MODIFIER_OPTION_LEFT);
	case SDLK_RALT: return ADBModifierKeycode(ADB_MODIFIER_OPTION_RIGHT);
	case SDLK_LGUI: case SDLK_RGUI: return ADBModifierKeycode(ADB_MODIFIER_COMMAND);
	case SDLK_MENU: return 0x32;
	case SDLK_CAPSLOCK: return ADBModifierKeycode(ADB_MODIFIER_CAPS_LOCK);
	case SDLK_NUMLOCKCLEAR: return 0x47;

	case SDLK_UP: return 0x3e;
	case SDLK_DOWN: return 0x3d;
	case SDLK_LEFT: return 0x3b;
	case SDLK_RIGHT: return 0x3c;

	case SDLK_ESCAPE: return 0x35;

	case SDLK_F1: return 0x7a;
	case SDLK_F2: return 0x78;
	case SDLK_F3: return 0x63;
	case SDLK_F4: return 0x76;
	case SDLK_F5: return 0x60;
	case SDLK_F6: return 0x61;
	case SDLK_F7: return 0x62;
	case SDLK_F8: return 0x64;
	case SDLK_F9: return 0x65;
	case SDLK_F10: return 0x6d;
	case SDLK_F11: return 0x67;
	case SDLK_F12: return 0x6f;

	case SDLK_PRINTSCREEN: return 0x69;
	case SDLK_SCROLLLOCK: return 0x6b;
	case SDLK_PAUSE: return 0x71;

	case SDLK_KP_0: return 0x52;
	case SDLK_KP_1: return 0x53;
	case SDLK_KP_2: return 0x54;
	case SDLK_KP_3: return 0x55;
	case SDLK_KP_4: return 0x56;
	case SDLK_KP_5: return 0x57;
	case SDLK_KP_6: return 0x58;
	case SDLK_KP_7: return 0x59;
	case SDLK_KP_8: return 0x5b;
	case SDLK_KP_9: return 0x5c;
	case SDLK_KP_PERIOD: return 0x41;
	case SDLK_KP_PLUS: return 0x45;
	case SDLK_KP_MINUS: return 0x4e;
	case SDLK_KP_MULTIPLY: return 0x43;
	case SDLK_KP_DIVIDE: return 0x4b;
	case SDLK_KP_ENTER: return 0x4c;
	case SDLK_KP_EQUALS: return 0x51;
	default: break;
	}
	return SDL3_KEYCODE_INVALID;
}

#endif /* SDL_VERSION_ATLEAST(3, 0, 0) */
#endif /* MACEMU_SDL3_KEYMAP_H */
