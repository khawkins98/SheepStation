// Exact published pure-68k HLE adapter bytes, shared by planned and legacy ROM
// publication. This is code data, not an interpreter or a success substitute.
#ifndef NEWSHEEP_ADB_HLE_CALLBACK_BYTES_HPP
#define NEWSHEEP_ADB_HLE_CALLBACK_BYTES_HPP
#include <cstdint>
#include <vector>
inline std::vector<uint8_t> AdbHleCallbackBytes(bool active_receive) {
    static const uint8_t body[] = {
        0x70,0x00,0x10,0x28,0x00,0x02,0x72,0x04,
        0x0c,0x00,0x00,0x2c,0x67,0x08,0x0c,0x00,
        0x00,0x3c,0x66,0x18,0x72,0x10,0x26,0x78,
        0x0c,0xf8,0x22,0x73,0x10,0x00,0x24,0x73,
        0x10,0x04,0x11,0x7c,0x00,0x02,0x00,0x02,
        0x54,0x88,0x4e,0xd1,0x4e,0x75
    };
    static_assert(sizeof body==46 && sizeof body<=48,"HLE stub reservation");
    std::vector<uint8_t> code(body,body+sizeof body);
    if(active_receive) {
        // Active edge RX retains the counted pre-wire latch before the wire
        // frame. Select command/data one byte later; preserve rejected-command
        // A0 and every branch displacement instead of moving A0 at entry.
        // This is a buffer ABI candidate; live callback execution is separate.
        code[5]=3;   // move.b 3(a0),d0: command after prefix/type/status
        code[39]=3;  // move.b #2,3(a0): replace command with HLE length
        code[40]=0x56; // addq.l #3,a0: pass [length,data0,data1]
    }
    return code;
}
#endif
