//! ADB virtual keycode + raw modifier translation to X11 KeySyms and RFC 6143 button masks.

use crate::protocol::{
    UC3_BTN_LEFT, UC3_BTN_MIDDLE, UC3_BTN_RIGHT, UC3_MOD_ALPHA_LOCK, UC3_MOD_CMD, UC3_MOD_CONTROL,
    UC3_MOD_OPTION, UC3_MOD_RIGHT_CONTROL, UC3_MOD_RIGHT_OPTION, UC3_MOD_RIGHT_SHIFT, UC3_MOD_SHIFT,
};

pub const XK_SHIFT_L: u32 = 0xFFE1;
pub const XK_CONTROL_L: u32 = 0xFFE3;
pub const XK_ALT_L: u32 = 0xFFE9;

fn adb_letter(vkey: u8) -> Option<char> {
    Some(match vkey {
        0x00 => 'a',
        0x01 => 's',
        0x02 => 'd',
        0x03 => 'f',
        0x04 => 'h',
        0x05 => 'g',
        0x06 => 'z',
        0x07 => 'x',
        0x08 => 'c',
        0x09 => 'v',
        0x0B => 'b',
        0x0C => 'q',
        0x0D => 'w',
        0x0E => 'e',
        0x0F => 'r',
        0x10 => 'y',
        0x11 => 't',
        0x1F => 'o',
        0x20 => 'u',
        0x22 => 'i',
        0x23 => 'p',
        0x25 => 'l',
        0x26 => 'j',
        0x28 => 'k',
        0x2D => 'n',
        0x2E => 'm',
        _ => return None,
    })
}

fn adb_shifted_pair(vkey: u8) -> Option<(char, char)> {
    Some(match vkey {
        0x0A | 0x32 => ('`', '~'),
        0x12 => ('1', '!'),
        0x13 => ('2', '@'),
        0x14 => ('3', '#'),
        0x15 => ('4', '$'),
        0x17 => ('5', '%'),
        0x16 => ('6', '^'),
        0x1A => ('7', '&'),
        0x1C => ('8', '*'),
        0x19 => ('9', '('),
        0x1D => ('0', ')'),
        0x1B => ('-', '_'),
        0x18 => ('=', '+'),
        0x21 => ('[', '{'),
        0x1E => (']', '}'),
        0x2A => ('\\', '|'),
        0x29 => (';', ':'),
        0x27 => ('\'', '"'),
        0x2B => (',', '<'),
        0x2F => ('.', '>'),
        0x2C => ('/', '?'),
        _ => return None,
    })
}

fn adb_special(vkey: u8) -> Option<u32> {
    Some(match vkey {
        0x24 => 0xFF0D, // Return
        0x30 => 0xFF09, // Tab
        0x31 => 0x0020, // Space
        0x33 => 0xFF08, // BackSpace
        0x35 => 0xFF1B, // Escape
        0x3B | 0x7B => 0xFF51, // Left
        0x3C | 0x7C => 0xFF53, // Right
        0x3D | 0x7D => 0xFF54, // Down
        0x3E | 0x7E => 0xFF52, // Up
        0x41 => 0xFFAE, // KP_Decimal
        0x43 => 0xFFAA, // KP_Multiply
        0x45 => 0xFFAB, // KP_Add
        0x47 => 0xFF7F, // Num_Lock
        0x4B => 0xFFAF, // KP_Divide
        0x4C => 0xFF8D, // KP_Enter
        0x4E => 0xFFAD, // KP_Subtract
        0x51 => 0xFFBD, // KP_Equal
        0x52 => 0xFFB0, // KP_0
        0x53 => 0xFFB1,
        0x54 => 0xFFB2,
        0x55 => 0xFFB3,
        0x56 => 0xFFB4,
        0x57 => 0xFFB5,
        0x58 => 0xFFB6,
        0x59 => 0xFFB7,
        0x5B => 0xFFB8,
        0x5C => 0xFFB9, // KP_9
        0x60 => 0xFFC2, // F5
        0x61 => 0xFFC3, // F6
        0x62 => 0xFFC4, // F7
        0x63 => 0xFFC0, // F3
        0x64 => 0xFFC5, // F8
        0x65 => 0xFFC6, // F9
        0x67 => 0xFFC8, // F11
        0x6D => 0xFFC7, // F10
        0x6F => 0xFFC9, // F12
        0x72 => 0xFF63, // Insert
        0x73 => 0xFF50, // Home
        0x74 => 0xFF55, // Page_Up
        0x75 => 0xFFFF, // Delete
        0x76 => 0xFFC1, // F4
        0x77 => 0xFF57, // End
        0x78 => 0xFFBF, // F2
        0x79 => 0xFF56, // Page_Down
        0x7A => 0xFFBE, // F1
        _ => return None,
    })
}

/// Translate an ADB virtual keycode and raw modifiers (ignoring Option-mutated MacRoman chars).
pub fn adb_to_keysym(mac_vkey: u8, modifiers: u16) -> Option<u32> {
    let shift = (modifiers & (UC3_MOD_SHIFT | UC3_MOD_RIGHT_SHIFT)) != 0;
    let alpha_lock = (modifiers & UC3_MOD_ALPHA_LOCK) != 0;
    if let Some(ch) = adb_letter(mac_vkey) {
        let out = if shift ^ alpha_lock {
            ch.to_ascii_uppercase()
        } else {
            ch
        };
        return Some(out as u32);
    }
    if let Some((unshifted, shifted)) = adb_shifted_pair(mac_vkey) {
        return Some(if shift { shifted } else { unshifted } as u32);
    }
    adb_special(mac_vkey)
}

/// Map Classic button bitmask (L=1, R=2, M=4) to RFC 6143 button mask (L=1, M=2, R=4).
pub fn mac_buttons_to_rfb(buttons: u8) -> u8 {
    let mut rfb = 0u8;
    if (buttons & UC3_BTN_LEFT) != 0 {
        rfb |= 1 << 0;
    }
    if (buttons & UC3_BTN_MIDDLE) != 0 {
        rfb |= 1 << 1;
    }
    if (buttons & UC3_BTN_RIGHT) != 0 {
        rfb |= 1 << 2;
    }
    rfb
}

/// Modifier transition state matching Classic Cmd/Ctrl -> Linux Ctrl and Option -> Alt.
#[derive(Default)]
pub struct InputState {
    pub mod_mask: u16,
    pub pointer_x: u16,
    pub pointer_y: u16,
    pub buttons: u8,
}

impl InputState {
    pub fn modifier_events(&mut self, new_mods: u16) -> Vec<(bool, u32)> {
        let mut out = Vec::new();
        let pairs = [
            (UC3_MOD_SHIFT | UC3_MOD_RIGHT_SHIFT, XK_SHIFT_L),
            (
                UC3_MOD_CMD | UC3_MOD_CONTROL | UC3_MOD_RIGHT_CONTROL,
                XK_CONTROL_L,
            ),
            (UC3_MOD_OPTION | UC3_MOD_RIGHT_OPTION, XK_ALT_L),
        ];
        for (bits, sym) in pairs {
            let was = (self.mod_mask & bits) != 0;
            let now = (new_mods & bits) != 0;
            if was != now {
                out.push((now, sym));
            }
        }
        self.mod_mask = new_mods;
        out
    }

    pub fn release_all_modifiers(&mut self) -> Vec<(bool, u32)> {
        self.modifier_events(0)
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn translates_adb_letters_pairs_and_specials() {
        assert_eq!(adb_to_keysym(0x00, 0), Some('a' as u32));
        assert_eq!(adb_to_keysym(0x00, UC3_MOD_SHIFT), Some('A' as u32));
        assert_eq!(
            adb_to_keysym(0x00, UC3_MOD_SHIFT | UC3_MOD_ALPHA_LOCK),
            Some('a' as u32)
        );
        // Option must not mutate letter/number keysym.
        assert_eq!(adb_to_keysym(0x12, UC3_MOD_OPTION), Some('1' as u32));
        assert_eq!(adb_to_keysym(0x12, UC3_MOD_SHIFT), Some('!' as u32));
        assert_eq!(adb_to_keysym(0x24, 0), Some(0xFF0D));
        assert_eq!(adb_to_keysym(0x7B, 0), Some(0xFF51));
    }

    #[test]
    fn modifier_release_sweep_clears_held_modifiers() {
        let mut st = InputState::default();
        let down = st.modifier_events(UC3_MOD_CMD | UC3_MOD_SHIFT);
        assert_eq!(down, vec![(true, XK_SHIFT_L), (true, XK_CONTROL_L)]);
        let up = st.release_all_modifiers();
        assert_eq!(up, vec![(false, XK_SHIFT_L), (false, XK_CONTROL_L)]);
        assert!(st.release_all_modifiers().is_empty());
    }
}
