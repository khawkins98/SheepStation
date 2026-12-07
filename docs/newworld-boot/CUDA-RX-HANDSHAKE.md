# CUDA active receive latch contract

The bound, nonpassive CUDA transport captures transmitted bytes on SR writes and
commits on ACR output-to-input turnaround. That existing TX shortcut remains:
this change does not establish whole-device timing parity. Active receive bytes
advance on a changed TIP/TACK image while TIP is asserted low. SR reads acknowledge
the stored latch and clear latched IFR.SR; they never consume another queued byte.
Unbound legacy ORB transport and passive Classic/HLE read-driven delivery retain
their separate contracts.

The source oracle is QEMU commit
[`b574eaf640f02c4edf28cbee6417378f0d79cda0`](https://github.com/qemu/qemu/blob/b574eaf640f02c4edf28cbee6417378f0d79cda0/hw/misc/macio/cuda.c),
`cuda_update`: a qualifying ORB edge loads SR, the final byte negates TREQ and
schedules its completion, and the TIP-negate end handshake schedules a separate
completion. After bytes have been latched, a TIP rise with TACK high abandons
any unread remainder, following the existing local Dingus-derived policy. The
initial TX-turn rise with no RX byte latched preserves the queued response;
TIP-high/TACK-low sync does not retire it. Command framing,
PRAM ownership and system-control notification contracts are unchanged.

The retained v02.28 ROM receive sequence explains the four counted header slots
for a three-byte empty ADB reset frame. After ACR turnaround, `91fc` reads and
discards the old SR latch. With TIP still high, the first receive ISR at `920a`
counts that old latch as header slot zero. The first TIP fall at `92a8` then loads
wire type, followed by TACK edges loading status and command into header slots
one through three. The decoder reads type at header+1, status at+2 and subtracts
four counted slots before payload copying. No padding byte is added to the reply.
These addresses are retained-image labels, not runtime translation claims.

Previously active RX popped a byte on each SR read and ignored ORB receive edges.
A production VIA/CUDA test scripting the ROM receive/end/tail order counted two
slots from the three-byte reset frame. The corrected model counts the stale
prefix plus all three real frame bytes. The final latch survives repeated reads
and the end handshake; RX remains busy until that handshake completes. An old
tail read cannot pop byte zero of a newly queued active autopoll packet.

`test_dev_via6522.cpp` exercises the actual VIA/CUDA seams with ROM TX preparation,
receive/count/TIP/TACK ordering, a separate four-slot-header then caller-bounded
PRAM payload/early-end/next-send control, deterministic callbacks, VIA IER/IFR
summary, repeated SR reads, unchanged ORB writes, nonuniform GET_TIME and PRAM
replies, host control notifications and malformed refusal, and active autopoll.
`test_dev_cuda.cpp` retains passive/unbound controls and covers partial receive,
final completion, consecutive packets and an active autopoll post inside the old
tail. These are offline model controls: they do not establish scheduler race or
wall-time parity, actual guest callback execution, healthy boot, settings
persistence, or product qualification. Root-owned guest confirmation remains
separate.

The active tail-overlap control establishes byte custody, not notification
liveness. If an autopoll post directly raises IFR after the preceding end
completion has fired, the old tail SR read can clear that raise without another
completion timer. The current tests do not establish recovery of that attention
window, and this receive-latch change does not repair it. General autopoll/input
health remains unqualified; the normal active-autopoll test only covers a post
whose initial attention reaches its first service read.

PRAM/MCU read termination uses the primary Dingus ViaCuda contract at
[`92bb6d10549529f9f4031a85c2bc136149535bdc`](https://github.com/dingusdev/dingusppc/blob/92bb6d10549529f9f4031a85c2bc136149535bdc/devices/common/viacuda.cpp):
READ_PRAM/READ_MCU_MEM are open-ended, and TIP/TACK-high host end releases TREQ.
QEMU's unread-queue behavior does not supply this contract because its pinned
command table lacks these PRAM commands. The local response builder remains
unchanged; host abandonment does not truncate or pad the constructed frame.
The earlier frame-order test counted every byte as header and did not cover
ROM924c's separate caller payload count/destination/flag. The dedicated control
now ends after one requested payload byte of the real 98-byte PRAMa1 response,
checks guarded destination and bus release, then sends the next command. This
caller count is a declared offline input, not a measurement of a live request.

The HLE completion adapter has a separate buffer ABI: passive delivery retains
command offset 2; active counted receive selects command offset 3, writes the
HLE length there, and advances A0 by 3 only on accepted commands. The sealed ROM
profile includes the resolved active/passive policy, and planned and legacy
publication share the same 46-byte body inside the 48-byte reservation. No wire
byte is added. Device/code-data tests cover Power down/up bytes and operand
selection; their captured-buffer canaries do not establish callback-write safety
or execute the 68k callback. A root-owned universal 9.2.2/v02.28 optical lifecycle
passed with this adapter after matched pre-change failure and pre-2730 success.
That functional comparison does not authenticate the exact unsolicited count,
retirement-veneer or callback A0 path, or qualify native NVRAM and other media.
