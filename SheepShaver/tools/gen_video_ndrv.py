#!/usr/bin/env python3
"""
Generate SheepShaver's native display NDRV stub.

The PEF deliberately keeps policy and rendering in the established host
VideoDoDriverIO implementation.  Its guest-side responsibilities are:

  * export TheDriverDescription and DoDriverIO;
  * let CFM resolve the driver services used outside the native leaf call;
  * pass a versioned, relocated import table to the native-op bridge;
  * discover the display's DriverServices interrupt tuple and control BAR;
  * install a real PCI interrupt handler and own VideoServicesLib lifecycle;
  * mask, acknowledge, and restore the interrupt source transactionally.

This avoids a nested GetSharedLibrary/FindSymbol lookup during the NewWorld
driver's early kInitialize call.  The imported TVectors are produced by CFM's
normal closure preparation, not guessed or synthesized by the emulator.  The
native host leaf never re-enters guest code while the driver loader is on its
stack.

PEF physical format: Apple's PEFBinaryFormat.h / Mac OS Runtime Architectures.
"""

from __future__ import annotations

import argparse
import re
import struct
from dataclasses import dataclass, field
from pathlib import Path


ROOT = Path(__file__).resolve().parents[1]
DEFAULT_OUTPUT = ROOT / "src" / "VideoDriverNativeStub.i"
DEFAULT_ABI_OUTPUT = ROOT / "src" / "include" / "video_ndrv_abi.h"
BE = ">"


def u32(value: int) -> bytes:
    return struct.pack(BE + "I", value & 0xFFFFFFFF)


def s32(value: int) -> bytes:
    return struct.pack(BE + "i", value)


def u16(value: int) -> bytes:
    return struct.pack(BE + "H", value & 0xFFFF)


def u8(value: int) -> bytes:
    return struct.pack(BE + "B", value & 0xFF)


def fourcc(value: str) -> bytes:
    assert len(value) == 4
    return value.encode("mac-roman")


def pstr(value: str, size: int) -> bytes:
    encoded = value.encode("mac-roman")
    assert len(encoded) < size
    return bytes([len(encoded)]) + encoded + bytes(size - len(encoded) - 1)


def align(value: int, power: int = 4) -> int:
    boundary = 1 << power
    return (value + boundary - 1) & ~(boundary - 1)


def ppc_d(opcode: int, rt_rs: int, ra: int, immediate: int) -> int:
    """Encode the common PowerPC D form used by the tiny driver wrapper."""
    return (
        (opcode << 26)
        | (rt_rs << 21)
        | (ra << 16)
        | (immediate & 0xFFFF)
    )


def ppc_x(
    opcode: int, rt_rs: int, ra: int, rb: int, xo: int, rc: int = 0
) -> int:
    """Encode the X form used for register masks/comparisons."""
    return (
        (opcode << 26)
        | (rt_rs << 21)
        | (ra << 16)
        | (rb << 11)
        | (xo << 1)
        | rc
    )


def ppc_rlwinm(
    ra: int, rs: int, shift: int, mask_begin: int, mask_end: int
) -> int:
    return (
        (21 << 26)
        | (rs << 21)
        | (ra << 16)
        | (shift << 11)
        | (mask_begin << 6)
        | (mask_end << 1)
    )


def ppc_cmpw(ra: int, rb: int) -> int:
    """cmpw cr0,ra,rb."""
    return (31 << 26) | (ra << 16) | (rb << 11)


def ppc_bc(bo: int, bi: int, source: int, target: int) -> int:
    """Encode a relative conditional branch between instruction indices."""
    displacement = (target - source) * 4
    assert -(1 << 15) <= displacement < (1 << 15)
    return (
        (16 << 26)
        | (bo << 21)
        | (bi << 16)
        | (displacement & 0xFFFC)
    )


def ppc_b(source: int, target: int) -> int:
    """Encode a relative unconditional branch between instruction indices."""
    displacement = (target - source) * 4
    assert -(1 << 25) <= displacement < (1 << 25)
    return (18 << 26) | (displacement & 0x03FFFFFC)


@dataclass
class PPCCode:
    """Tiny label-aware builder for the PEF's two PowerPC entry points."""

    words: list[int] = field(default_factory=list)
    labels: dict[str, int] = field(default_factory=dict)
    fixups: list[tuple[int, str, int | None, int | None]] = field(
        default_factory=list
    )

    def emit(self, word: int) -> None:
        self.words.append(word)

    def label(self, name: str) -> None:
        assert name not in self.labels
        self.labels[name] = len(self.words)

    def branch(self, target: str) -> None:
        self.fixups.append((len(self.words), target, None, None))
        self.emit(0)

    def branch_conditional(self, bo: int, bi: int, target: str) -> None:
        self.fixups.append((len(self.words), target, bo, bi))
        self.emit(0)

    def finish(self) -> bytes:
        for source, target_name, bo, bi in self.fixups:
            target = self.labels[target_name]
            self.words[source] = (
                ppc_b(source, target)
                if bo is None
                else ppc_bc(bo, bi, source, target)
            )
        return b"".join(u32(word) for word in self.words)


def pef_hash(name: bytes) -> int:
    """PEFComputeHashWord from Apple's PEFBinaryFormat.h."""
    value = 0
    length = 0
    for byte in name:
        if byte == 0:
            break
        length += 1
        value = (((value << 1) - (value >> 16)) ^ byte) & 0xFFFFFFFF
    folded = (value ^ (value >> 16)) & 0xFFFF
    return (length << 16) | folded


def section_header(
    total_length: int,
    unpacked_length: int,
    container_length: int,
    container_offset: int,
    kind: int,
    share: int,
    alignment: int = 4,
) -> bytes:
    return (
        s32(-1)
        + u32(0)
        + u32(total_length)
        + u32(unpacked_length)
        + u32(container_length)
        + u32(container_offset)
        + u8(kind)
        + u8(share)
        + u8(alignment)
        + u8(0)
    )


def driver_description() -> bytes:
    # NewWorld's I/O expert owns discovery/open for an OF-published native
    # display driver.  The working QEMU,VGA oracle advertises this same pair:
    # kDriverIsOpenedUponLoad | kDriverIsUnderExpertControl.
    driver_runtime = 0x00000002 | 0x00000004
    data = fourcc("mtej")
    data += u32(0)
    data += pstr("video", 32)
    data += u32(0x01012180)
    data += u32(driver_runtime)
    data += pstr("Display_Video_Apple_Sheep", 32)
    data += bytes(32)
    data += u32(1)
    data += fourcc("ndrv")
    data += fourcc("vido")
    data += u32(0x01030000)
    assert len(data) == 128
    return data


IMPORT_LIBRARIES = (
    (
        "DriverServicesLib",
        (
            "IOCommandIsComplete",
            "GetInterruptFunctions",
            "InstallInterruptFunctions",
            "QueueSecondaryInterruptHandler",
            "CurrentExecutionLevel",
        ),
    ),
    (
        "NameRegistryLib",
        (
            "RegistryPropertyGetSize",
            "RegistryPropertyGet",
        ),
    ),
    (
        "VideoServicesLib",
        (
            "VSLNewInterruptService",
            "VSLDisposeInterruptService",
            "VSLDoInterruptService",
        ),
    ),
    (
        "InterfaceLib",
        ("NQDMisc",),
    ),
)

IMPORT_MAGIC = fourcc("NSDI")
# Version 4 adds CurrentExecutionLevel and relocated guest-PPC count-and-decline
# QuickDraw hook TVectors for post-startup kTaskLevel NQDMisc(6, &hook) probing.
IMPORT_VERSION = 4
IMPORT_COUNT = sum(len(symbols) for _, symbols in IMPORT_LIBRARIES)
NQD_DRAW_OP_COUNT = 8
DRIVER_IO_TVECTOR_OFFSET = 0
DRIVER_DESCRIPTION_OFFSET = 8
IMPORT_HEADER_OFFSET = 136
IMPORT_POINTERS_OFFSET = IMPORT_HEADER_OFFSET + 12

REG_ENTRY_OFFSET = IMPORT_POINTERS_OFFSET + IMPORT_COUNT * 4
REG_ENTRY_SIZE = 16
SERVICE_ID_OFFSET = REG_ENTRY_OFFSET + REG_ENTRY_SIZE
VBL_ENABLED_OFFSET = SERVICE_ID_OFFSET + 4
INTERRUPT_INSTALLED_OFFSET = VBL_ENABLED_OFFSET + 4
SOURCE_ENABLED_OFFSET = INTERRUPT_INSTALLED_OFFSET + 4
ISR_TVECTOR_OFFSET = align(SOURCE_ENABLED_OFFSET + 4, 3)
ISR_TVECTOR_SIZE = 8
SECONDARY_TVECTOR_OFFSET = ISR_TVECTOR_OFFSET + ISR_TVECTOR_SIZE
SECONDARY_TVECTOR_SIZE = 8
NQD_DRAW_TVECTORS_OFFSET = SECONDARY_TVECTOR_OFFSET + SECONDARY_TVECTOR_SIZE
NQD_DRAW_TVECTORS_SIZE = NQD_DRAW_OP_COUNT * 8
NQD_SYNC_TVECTOR_OFFSET = NQD_DRAW_TVECTORS_OFFSET + NQD_DRAW_TVECTORS_SIZE
NQD_SYNC_TVECTOR_SIZE = 8
DRIVER_IST_OFFSET = NQD_SYNC_TVECTOR_OFFSET + NQD_SYNC_TVECTOR_SIZE
DRIVER_IST_SIZE = 24
PROPERTY_SIZE_OFFSET = DRIVER_IST_OFFSET + DRIVER_IST_SIZE
AAPL_ADDRESS_OFFSET = PROPERTY_SIZE_OFFSET + 4
AAPL_ADDRESS_SIZE = 8
ASSIGNED_ADDRESSES_OFFSET = AAPL_ADDRESS_OFFSET + AAPL_ADDRESS_SIZE
ASSIGNED_ADDRESSES_SIZE = 40
BAR1_BASE_OFFSET = ASSIGNED_ADDRESSES_OFFSET + ASSIGNED_ADDRESSES_SIZE
OLD_REFCON_OFFSET = BAR1_BASE_OFFSET + 4
OLD_HANDLER_OFFSET = OLD_REFCON_OFFSET + 4
OLD_ENABLER_OFFSET = OLD_HANDLER_OFFSET + 4
OLD_DISABLER_OFFSET = OLD_ENABLER_OFFSET + 4
SAVED_FUNCTIONS_VALID_OFFSET = OLD_DISABLER_OFFSET + 4
OLD_SOURCE_WAS_ENABLED_OFFSET = SAVED_FUNCTIONS_VALID_OFFSET + 4
LIFECYCLE_LAST_STATUS_OFFSET = OLD_SOURCE_WAS_ENABLED_OFFSET + 4
LIFECYCLE_ERRORS_OFFSET = LIFECYCLE_LAST_STATUS_OFFSET + 4
INTERRUPT_INSTALLS_OFFSET = LIFECYCLE_ERRORS_OFFSET + 4
INTERRUPT_RESTORES_OFFSET = INTERRUPT_INSTALLS_OFFSET + 4
ISR_CALLS_OFFSET = INTERRUPT_RESTORES_OFFSET + 4
ISR_HANDLED_OFFSET = ISR_CALLS_OFFSET + 4
ISR_NOT_HANDLED_OFFSET = ISR_HANDLED_OFFSET + 4
ISR_RETURNS_OFFSET = ISR_NOT_HANDLED_OFFSET + 4
VSL_DO_CALLS_OFFSET = ISR_RETURNS_OFFSET + 4
VSL_DO_LAST_STATUS_OFFSET = VSL_DO_CALLS_OFFSET + 4
VSL_DO_ERRORS_OFFSET = VSL_DO_LAST_STATUS_OFFSET + 4
SECONDARY_PENDING_OFFSET = VSL_DO_ERRORS_OFFSET + 4
SECONDARY_DEFERRED_OFFSET = SECONDARY_PENDING_OFFSET + 4
SECONDARY_QUEUE_CALLS_OFFSET = SECONDARY_DEFERRED_OFFSET + 4
SECONDARY_QUEUE_COALESCED_OFFSET = SECONDARY_QUEUE_CALLS_OFFSET + 4
SECONDARY_DEFERRED_COUNT_OFFSET = SECONDARY_QUEUE_COALESCED_OFFSET + 4
SECONDARY_QUEUE_LAST_STATUS_OFFSET = SECONDARY_DEFERRED_COUNT_OFFSET + 4
SECONDARY_QUEUE_ERRORS_OFFSET = SECONDARY_QUEUE_LAST_STATUS_OFFSET + 4
SECONDARY_CALLS_OFFSET = SECONDARY_QUEUE_ERRORS_OFFSET + 4
SECONDARY_RUNNING_OFFSET = SECONDARY_CALLS_OFFSET + 4
SECONDARY_SKIPS_OFFSET = SECONDARY_RUNNING_OFFSET + 4
OPEN_ARM_PENDING_OFFSET = SECONDARY_SKIPS_OFFSET + 4
DRIVER_IO_DEPTH_OFFSET = OPEN_ARM_PENDING_OFFSET + 4
CURRENT_COMMAND_OFFSET = DRIVER_IO_DEPTH_OFFSET + 4
ISR_DURING_DRIVER_IO_OFFSET = CURRENT_COMMAND_OFFSET + 4
FIRST_ISR_SEEN_OFFSET = ISR_DURING_DRIVER_IO_OFFSET + 4
FIRST_ISR_DEPTH_OFFSET = FIRST_ISR_SEEN_OFFSET + 4
FIRST_ISR_COMMAND_OFFSET = FIRST_ISR_DEPTH_OFFSET + 4
OPEN_STAGE_OFFSET = FIRST_ISR_COMMAND_OFFSET + 4
OPEN_FAILURE_STATUS_OFFSET = OPEN_STAGE_OFFSET + 4

NQD_HOOK_INFO_OFFSET = OPEN_FAILURE_STATUS_OFFSET + 4
NQD_HOOK_INFO_SIZE = 12
NQD_PROBE_ARMED_OFFSET = NQD_HOOK_INFO_OFFSET + NQD_HOOK_INFO_SIZE
NQD_PROBE_STATE_OFFSET = NQD_PROBE_ARMED_OFFSET + 4
NQD_PROBE_ACTIVE_OFFSET = NQD_PROBE_STATE_OFFSET + 4
NQD_PROBE_TASK_ATTEMPTS_OFFSET = NQD_PROBE_ACTIVE_OFFSET + 4
NQD_PROBE_NON_TASK_SKIPS_OFFSET = NQD_PROBE_TASK_ATTEMPTS_OFFSET + 4
NQD_PROBE_LAST_EXEC_LEVEL_OFFSET = NQD_PROBE_NON_TASK_SKIPS_OFFSET + 4
NQD_PROBE_REG_COMMAND_OFFSET = NQD_PROBE_LAST_EXEC_LEVEL_OFFSET + 4
NQD_PROBE_REG_KIND_OFFSET = NQD_PROBE_REG_COMMAND_OFFSET + 4
NQD_PROBE_HOOKS_INSTALLED_OFFSET = NQD_PROBE_REG_KIND_OFFSET + 4
NQD_PROBE_DRAW_CALLS_OFFSET = NQD_PROBE_HOOKS_INSTALLED_OFFSET + 4
NQD_PROBE_SYNC_CALLS_OFFSET = NQD_PROBE_DRAW_CALLS_OFFSET + 4
NQD_PROBE_INACTIVE_CALLS_OFFSET = NQD_PROBE_SYNC_CALLS_OFFSET + 4
NQD_PROBE_FIRST_PARAMS_OFFSET = NQD_PROBE_INACTIVE_CALLS_OFFSET + 4
NQD_PROBE_LAST_PARAMS_OFFSET = NQD_PROBE_FIRST_PARAMS_OFFSET + 4
NQD_PROBE_OP_CALLS_OFFSET = NQD_PROBE_LAST_PARAMS_OFFSET + 4
NQD_PROBE_OP_CALLS_SIZE = NQD_DRAW_OP_COUNT * 4

# NB2 resident trampoline & Phase 3 bounded 2D acceleration registration table.
# Populated by the host before NQD_PROBE_ARMED is asserted so NQDMisc(6, &hook)
# receives resident TVectors outside this unloadable PEF container and
# cleanup_lifecycle (kClose/kFinalize/kSuperseded) disarms bridge->active=0 and
# bridge->pef_data_ptr=0 at any execution level without touching unloaded PEF code.
NQD_RESIDENT_BRIDGE_PTR_OFFSET = (
    NQD_PROBE_OP_CALLS_OFFSET + NQD_PROBE_OP_CALLS_SIZE
)
NQD_REG_SYNC_TVECTOR_PTR_OFFSET = NQD_RESIDENT_BRIDGE_PTR_OFFSET + 4
NQD_REG_DRAW_TVECTOR_PTRS_OFFSET = NQD_REG_SYNC_TVECTOR_PTR_OFFSET + 4
NQD_REG_DRAW_TVECTOR_PTRS_SIZE = NQD_DRAW_OP_COUNT * 4
NQD_DISARM_COUNT_OFFSET = (
    NQD_REG_DRAW_TVECTOR_PTRS_OFFSET + NQD_REG_DRAW_TVECTOR_PTRS_SIZE
)

NQD_PROBE_STATE_IDLE = 0
NQD_PROBE_STATE_REGISTERING = 1
NQD_PROBE_STATE_REGISTERED = 2

DRIVER_IST_NAME = b"driver-ist\0"
AAPL_ADDRESS_NAME = b"AAPL,address\0"
ASSIGNED_ADDRESSES_NAME = b"assigned-addresses\0"
DRIVER_IST_NAME_OFFSET = NQD_DISARM_COUNT_OFFSET + 4
AAPL_ADDRESS_NAME_OFFSET = (
    DRIVER_IST_NAME_OFFSET + len(DRIVER_IST_NAME)
)
ASSIGNED_ADDRESSES_NAME_OFFSET = (
    AAPL_ADDRESS_NAME_OFFSET + len(AAPL_ADDRESS_NAME)
)
GAMMA_OFFSET = align(
    ASSIGNED_ADDRESSES_NAME_OFFSET + len(ASSIGNED_ADDRESSES_NAME), 3
)
# A fixed driver-owned buffer keeps gamma handling inside the leaf native
# callback without recursively calling NewPtrSys/DisposePtr.  It covers the
# standard 1- and 3-channel 8-bit tables (268/780 bytes) plus bounded formula
# data; larger custom tables fail with memFullErr instead of changing heaps
# from inside EXEC_NATIVE.
GAMMA_SCRATCH_SIZE = 4096

# BAR1 version-1 ABI.  The base is discovered from NameRegistry; these are
# offsets/capability values, not an interrupt identity or physical address.
DISPLAY_MAGIC = int.from_bytes(fourcc("NSDP"), "big")
DISPLAY_VERSION_MAJOR = 1
DISPLAY_CAP_VBL_IRQ = 1
DISPLAY_REG_MAGIC = 0x00
DISPLAY_REG_VERSION = 0x04
DISPLAY_REG_CAPS = 0x08
DISPLAY_REG_CONTROL = 0x0C
DISPLAY_REG_IRQ_STATUS = 0x10
DISPLAY_REG_IRQ_MASK = 0x14
DISPLAY_REG_IRQ_ACK = 0x18
DISPLAY_IRQ_VBL = 1

PCI_ASSIGNED_BAR1_HI_OFFSET = 20
PCI_ASSIGNED_BAR1_MID_OFFSET = 24
PCI_ASSIGNED_BAR1_LO_OFFSET = 28
PCI_ASSIGNED_BAR1_SIZE_HI_OFFSET = 32
PCI_ASSIGNED_BAR1_SIZE_LO_OFFSET = 36
PCI_BAR1_REGISTER = 0x14
PCI_MEMORY_SPACE_MASK = 0x03000000
PCI_MEMORY_SPACE_32 = 0x02000000
PCI_MIN_BAR1_SIZE = 0x1000

# Bounded Open telemetry.  These values describe the last guest-owned
# discovery/validation operation attempted; they do not change lifecycle
# policy or supply any missing registry value.
OPEN_STAGE_DRIVER_IST_SIZE = 1
OPEN_STAGE_DRIVER_IST_GET = 2
OPEN_STAGE_AAPL_ADDRESS_SIZE = 3
OPEN_STAGE_AAPL_ADDRESS_GET = 4
OPEN_STAGE_ASSIGNED_ADDRESSES_SIZE = 5
OPEN_STAGE_ASSIGNED_ADDRESSES_GET = 6
OPEN_STAGE_REGISTRY_CONTRACT = 7
OPEN_STAGE_BAR_CONTRACT = 8
OPEN_STAGE_DEVICE_CONTRACT = 9
OPEN_STAGE_GET_INTERRUPT_FUNCTIONS = 10
OPEN_STAGE_VSL_NEW = 11
OPEN_STAGE_INSTALL_INTERRUPT_FUNCTIONS = 12
OPEN_STAGE_COMPLETE = 13
OPEN_STAGE_COMPLETE_NO_INTERRUPTS = 14

IMPORT_OFFSETS = {
    "IOCommandIsComplete": IMPORT_POINTERS_OFFSET + 0 * 4,
    "GetInterruptFunctions": IMPORT_POINTERS_OFFSET + 1 * 4,
    "InstallInterruptFunctions": IMPORT_POINTERS_OFFSET + 2 * 4,
    "QueueSecondaryInterruptHandler": IMPORT_POINTERS_OFFSET + 3 * 4,
    "CurrentExecutionLevel": IMPORT_POINTERS_OFFSET + 4 * 4,
    "RegistryPropertyGetSize": IMPORT_POINTERS_OFFSET + 5 * 4,
    "RegistryPropertyGet": IMPORT_POINTERS_OFFSET + 6 * 4,
    "VSLNewInterruptService": IMPORT_POINTERS_OFFSET + 7 * 4,
    "VSLDisposeInterruptService": IMPORT_POINTERS_OFFSET + 8 * 4,
    "VSLDoInterruptService": IMPORT_POINTERS_OFFSET + 9 * 4,
    "NQDMisc": IMPORT_POINTERS_OFFSET + 10 * 4,
}


def build_loader(
    import_table_offset: int,
    isr_tvector_offset: int,
    secondary_tvector_offset: int,
) -> bytes:
    export_names = (b"TheDriverDescription", b"DoDriverIO")

    strings = bytearray()
    string_offsets: dict[str, int] = {}

    def add_string(value: str) -> int:
        if value in string_offsets:
            return string_offsets[value]
        offset = len(strings)
        strings.extend(value.encode("mac-roman") + b"\0")
        string_offsets[value] = offset
        return offset

    for library, symbols in IMPORT_LIBRARIES:
        add_string(library)
        for symbol in symbols:
            add_string(symbol)
    for name in export_names:
        add_string(name.decode("mac-roman"))

    libraries = bytearray()
    imported_symbols = bytearray()
    first_symbol = 0
    for library, symbols in IMPORT_LIBRARIES:
        libraries += u32(string_offsets[library])
        libraries += u32(0) + u32(0)
        libraries += u32(len(symbols)) + u32(first_symbol)
        libraries += u8(0) + u8(0) + u16(0)
        for symbol in symbols:
            # All imported APIs are CFM transition-vector imports.
            imported_symbols += u32(
                (0x02 << 24) | string_offsets[symbol]
            )
        first_symbol += len(symbols)

    # Relocate DoDriverIO's TVector, resolve the versioned import table, then
    # relocate the adjacent primary and secondary TVectors. Relocation position
    # only advances, so both callback vectors deliberately follow the import
    # pointer run.
    isr_delta = (
        isr_tvector_offset
        - (import_table_offset + IMPORT_COUNT * 4)
    )
    assert isr_delta > 0
    assert secondary_tvector_offset == isr_tvector_offset + 8
    assert NQD_DRAW_TVECTORS_OFFSET == secondary_tvector_offset + 8
    assert NQD_SYNC_TVECTOR_OFFSET == (
        NQD_DRAW_TVECTORS_OFFSET + NQD_DRAW_TVECTORS_SIZE
    )
    callback_tvector_relocs = (0x4600,) * (2 + NQD_DRAW_OP_COUNT + 1)
    reloc_chunks = (
        0x4600,  # RelocTVector8(1): {code section, data/TOC section}
        0x8000 | ((import_table_offset - 8) - 1),  # RelocIncrPosition
        0x4A00 | (IMPORT_COUNT - 1),  # RelocImportRun(IMPORT_COUNT)
        0x8000 | (isr_delta - 1),  # RelocIncrPosition
        *callback_tvector_relocs,
    )
    reloc_instructions = b"".join(u16(chunk) for chunk in reloc_chunks)

    header_size = 56
    library_offset = header_size
    symbol_offset = library_offset + len(libraries)
    reloc_header_offset = symbol_offset + len(imported_symbols)
    reloc_instruction_offset = reloc_header_offset + 12
    strings_offset = reloc_instruction_offset + len(reloc_instructions)
    hash_offset = align(strings_offset + len(strings), 2)

    relocation_header = (
        u16(1)  # data section
        + u16(0)
        + u32(len(reloc_chunks))
        + u32(0)
    )

    exports = []
    for name in export_names:
        hash_word = pef_hash(name)
        exports.append(
            {
                "name": name,
                "hash": hash_word,
                "slot": (hash_word ^ (hash_word >> 1)) & 1,
                "class": 0x01 if name == b"TheDriverDescription" else 0x02,
                "value": 8 if name == b"TheDriverDescription" else 0,
                "section": 1,
            }
        )
    exports.sort(key=lambda item: (item["slot"], item["hash"]))

    hash_slots = bytearray()
    first = 0
    for slot in range(2):
        count = sum(item["slot"] == slot for item in exports)
        hash_slots += u32((count << 18) | first)
        first += count

    export_keys = b"".join(u32(item["hash"]) for item in exports)
    export_symbols = bytearray()
    for item in exports:
        name_offset = string_offsets[item["name"].decode("mac-roman")]
        export_symbols += u32((item["class"] << 24) | name_offset)
        export_symbols += u32(item["value"])
        export_symbols += u16(item["section"])

    loader = bytearray()
    loader += s32(-1) + u32(0)
    loader += s32(-1) + u32(0)
    loader += s32(-1) + u32(0)
    loader += u32(len(IMPORT_LIBRARIES))
    loader += u32(IMPORT_COUNT)
    loader += u32(1)
    loader += u32(reloc_instruction_offset)
    loader += u32(strings_offset)
    loader += u32(hash_offset)
    loader += u32(1)
    loader += u32(len(exports))
    assert len(loader) == header_size

    loader += libraries
    assert len(loader) == symbol_offset
    loader += imported_symbols
    assert len(loader) == reloc_header_offset
    loader += relocation_header
    assert len(loader) == reloc_instruction_offset
    loader += reloc_instructions
    assert len(loader) == strings_offset
    loader += strings
    loader += bytes(hash_offset - len(loader))
    loader += hash_slots + export_keys + export_symbols
    return bytes(loader)


def build_blob() -> bytes:
    """Build the CFM PEF containing DoDriverIO and the PCI interrupt ISR."""
    label_serial = 0

    def fresh(prefix: str) -> str:
        nonlocal label_serial
        label_serial += 1
        return f"{prefix}_{label_serial}"

    def emit_import_call(builder: PPCCode, import_name: str) -> None:
        builder.emit(ppc_d(32, 12, 2, IMPORT_OFFSETS[import_name]))
        builder.emit(ppc_d(32, 0, 12, 0))
        builder.emit(ppc_d(36, 2, 1, 20))
        builder.emit(ppc_d(32, 2, 12, 4))
        builder.emit(0x7C0903A6)  # mtctr r0
        builder.emit(0x4E800421)  # bctrl
        builder.emit(ppc_d(32, 2, 1, 20))

    def emit_dynamic_call(builder: PPCCode, vector_offset: int) -> None:
        """Call a saved CFM TVector while preserving this PEF's r2."""
        builder.emit(ppc_d(32, 12, 2, vector_offset))
        builder.emit(ppc_d(32, 0, 12, 0))
        builder.emit(ppc_d(36, 2, 1, 20))
        builder.emit(ppc_d(32, 2, 12, 4))
        builder.emit(0x7C0903A6)  # mtctr r0
        builder.emit(0x4E800421)  # bctrl
        builder.emit(ppc_d(32, 2, 1, 20))

    def emit_increment(builder: PPCCode, offset: int) -> None:
        builder.emit(ppc_d(32, 9, 2, offset))
        builder.emit(ppc_d(14, 9, 9, 1))
        builder.emit(ppc_d(36, 9, 2, offset))

    def emit_open_stage(builder: PPCCode, stage: int) -> None:
        builder.emit(ppc_d(14, 0, 0, stage))
        builder.emit(ppc_d(36, 0, 2, OPEN_STAGE_OFFSET))

    def emit_record_error(builder: PPCCode) -> None:
        """Record r3 as the first Driver Manager error and in telemetry."""
        done = fresh("record_done")
        builder.emit(ppc_d(11, 0, 3, 0))
        builder.branch_conditional(12, 2, done)
        builder.emit(ppc_d(36, 3, 2, LIFECYCLE_LAST_STATUS_OFFSET))
        builder.emit(ppc_d(36, 3, 2, OPEN_FAILURE_STATUS_OFFSET))
        emit_increment(builder, LIFECYCLE_ERRORS_OFFSET)
        builder.emit(ppc_d(32, 0, 1, 44))
        builder.emit(ppc_d(11, 0, 0, 0))
        builder.branch_conditional(4, 2, done)
        builder.emit(ppc_d(36, 3, 1, 44))
        builder.label(done)

    def emit_require_success(
        builder: PPCCode, failure_label: str
    ) -> None:
        emit_record_error(builder)
        builder.emit(ppc_d(11, 0, 3, 0))
        builder.branch_conditional(4, 2, failure_label)

    def emit_quiesce_bar(builder: PPCCode) -> None:
        """MASK=0, CONTROL=0, ACK=VBL, then order the MMIO writes."""
        done = fresh("quiesce_done")
        builder.emit(ppc_d(32, 9, 2, BAR1_BASE_OFFSET))
        builder.emit(ppc_d(11, 0, 9, 0))
        builder.branch_conditional(12, 2, done)
        builder.emit(ppc_d(14, 0, 0, 0))
        builder.emit(ppc_d(36, 0, 9, DISPLAY_REG_IRQ_MASK))
        builder.emit(ppc_d(36, 0, 9, DISPLAY_REG_CONTROL))
        builder.emit(ppc_d(14, 0, 0, DISPLAY_IRQ_VBL))
        builder.emit(ppc_d(36, 0, 9, DISPLAY_REG_IRQ_ACK))
        builder.emit(0x7C0006AC)  # eieio
        builder.label(done)

    def emit_saved_source_call(
        builder: PPCCode, vector_offset: int
    ) -> None:
        # InterruptEnabler/Disabler(InterruptSetMember by value, refCon):
        # r3=setID, r4=member, r5=refCon.
        builder.emit(ppc_d(32, 3, 2, DRIVER_IST_OFFSET))
        builder.emit(ppc_d(32, 4, 2, DRIVER_IST_OFFSET + 4))
        builder.emit(ppc_d(32, 5, 2, OLD_REFCON_OFFSET))
        emit_dynamic_call(builder, vector_offset)

    def emit_sync_vbl(builder: PPCCode, failure_label: str) -> None:
        """Make source/BAR state match the host-derived VBL_ENABLED word."""
        disable = fresh("sync_disable")
        enable_bar = fresh("sync_enable_bar")
        done = fresh("sync_done")
        del failure_label
        builder.emit(ppc_d(32, 0, 2, INTERRUPT_INSTALLED_OFFSET))
        builder.emit(ppc_d(11, 0, 0, 0))
        builder.branch_conditional(12, 2, done)
        builder.emit(ppc_d(32, 0, 2, VBL_ENABLED_OFFSET))
        builder.emit(ppc_d(11, 0, 0, 0))
        builder.branch_conditional(12, 2, disable)

        # Enable: acknowledge stale level state, enable the DriverServices
        # source once, then expose CONTROL before MASK (MASK is last).
        builder.emit(ppc_d(32, 9, 2, BAR1_BASE_OFFSET))
        builder.emit(ppc_d(14, 0, 0, DISPLAY_IRQ_VBL))
        builder.emit(ppc_d(36, 0, 9, DISPLAY_REG_IRQ_ACK))
        builder.emit(0x7C0006AC)  # eieio
        builder.emit(ppc_d(32, 0, 2, SOURCE_ENABLED_OFFSET))
        builder.emit(ppc_d(11, 0, 0, 0))
        builder.branch_conditional(4, 2, enable_bar)
        emit_saved_source_call(builder, OLD_ENABLER_OFFSET)
        # InterruptEnabler returns void. In particular, r3 is undefined and
        # must never be interpreted as an OSStatus.
        builder.emit(ppc_d(14, 0, 0, 1))
        builder.emit(ppc_d(36, 0, 2, SOURCE_ENABLED_OFFSET))
        builder.label(enable_bar)
        builder.emit(ppc_d(32, 9, 2, BAR1_BASE_OFFSET))
        builder.emit(ppc_d(14, 0, 0, 1))
        builder.emit(ppc_d(36, 0, 9, DISPLAY_REG_CONTROL))
        builder.emit(0x7C0006AC)  # eieio
        builder.emit(ppc_d(36, 0, 9, DISPLAY_REG_IRQ_MASK))
        builder.emit(0x7C0006AC)  # eieio
        builder.branch(done)

        # Disable: withdraw MASK first, stop production, ACK any stale level,
        # then disable the DriverServices member once.
        builder.label(disable)
        emit_quiesce_bar(builder)
        builder.emit(ppc_d(32, 0, 2, SOURCE_ENABLED_OFFSET))
        builder.emit(ppc_d(11, 0, 0, 0))
        builder.branch_conditional(12, 2, done)
        emit_saved_source_call(builder, OLD_DISABLER_OFFSET)
        # InterruptDisabler returns the previous Boolean source state, not an
        # error. The source is disabled after the call regardless of r3.
        builder.emit(ppc_d(14, 0, 0, 0))
        builder.emit(ppc_d(36, 0, 2, SOURCE_ENABLED_OFFSET))
        builder.label(done)

    def emit_get_property(
        builder: PPCCode,
        name_offset: int,
        value_offset: int,
        exact_size: int,
        size_stage: int,
        get_stage: int,
        failure_label: str,
        not_found_label: str | None = None,
    ) -> None:
        """Fetch one exact-size NameRegistry property from DriverInitInfo."""
        bad_size = fresh("bad_property_size")
        done = fresh("property_done")
        emit_open_stage(builder, size_stage)
        builder.emit(ppc_d(14, 3, 2, REG_ENTRY_OFFSET))
        builder.emit(ppc_d(14, 4, 2, name_offset))
        builder.emit(ppc_d(14, 5, 2, PROPERTY_SIZE_OFFSET))
        emit_import_call(builder, "RegistryPropertyGetSize")
        if not_found_label is not None:
            builder.emit(ppc_d(11, 0, 3, -2539))  # nrNotFoundErr
            builder.branch_conditional(12, 2, not_found_label)
        emit_require_success(builder, failure_label)
        builder.emit(ppc_d(32, 0, 2, PROPERTY_SIZE_OFFSET))
        builder.emit(ppc_d(11, 0, 0, exact_size))
        builder.branch_conditional(4, 2, bad_size)
        builder.emit(ppc_d(14, 0, 0, exact_size))
        builder.emit(ppc_d(36, 0, 2, PROPERTY_SIZE_OFFSET))
        emit_open_stage(builder, get_stage)
        builder.emit(ppc_d(14, 3, 2, REG_ENTRY_OFFSET))
        builder.emit(ppc_d(14, 4, 2, name_offset))
        builder.emit(ppc_d(14, 5, 2, value_offset))
        builder.emit(ppc_d(14, 6, 2, PROPERTY_SIZE_OFFSET))
        emit_import_call(builder, "RegistryPropertyGet")
        emit_require_success(builder, failure_label)
        builder.emit(ppc_d(32, 0, 2, PROPERTY_SIZE_OFFSET))
        builder.emit(ppc_d(11, 0, 0, exact_size))
        builder.branch_conditional(4, 2, bad_size)
        builder.branch(done)
        builder.label(bad_size)
        builder.emit(ppc_d(14, 3, 0, -50))  # paramErr
        emit_record_error(builder)
        builder.branch(failure_label)
        builder.label(done)

    main = PPCCode()
    # Preserve guest LR/TOC, spill the Driver Manager arguments, and enter the
    # existing native leaf with the relocated NSDI table in r8.
    main.emit(0x7C0802A6)                 # mflr r0
    main.emit(ppc_d(36, 2, 1, 12))       # stw r2,12(r1)
    main.emit(ppc_d(36, 0, 1, 8))        # stw r0,8(r1)
    main.emit(ppc_d(37, 1, 1, -64))      # stwu r1,-64(r1)
    for register, offset in ((3, 24), (4, 28), (5, 32), (6, 36), (7, 40)):
        main.emit(ppc_d(36, register, 1, offset))
    # Record the guest-native call boundary before entering the host leaf. The
    # ISR samples this depth so an interrupt inside kOpen cannot be mistaken
    # for one delivered after the Driver Manager call returned.
    main.emit(ppc_d(32, 9, 2, DRIVER_IO_DEPTH_OFFSET))
    main.emit(ppc_d(14, 9, 9, 1))
    main.emit(ppc_d(36, 9, 2, DRIVER_IO_DEPTH_OFFSET))
    main.emit(ppc_d(36, 6, 2, CURRENT_COMMAND_OFFSET))
    main.emit(ppc_d(14, 8, 2, IMPORT_HEADER_OFFSET))
    main.emit(ppc_d(32, 2, 0, 0x2808))   # SheepShaver native TOC
    main.emit(ppc_d(32, 0, 0, 0x28D8))   # VideoDoDriverIO thunk
    main.emit(0x7C0903A6)                 # mtctr r0
    main.emit(0x4E800421)                 # bctrl
    main.emit(ppc_d(36, 3, 1, 44))
    main.emit(ppc_d(32, 2, 1, 76))       # restore guest TOC

    main.emit(ppc_d(32, 6, 1, 36))
    main.emit(ppc_d(11, 0, 6, 0))        # kOpenCommand
    main.branch_conditional(4, 2, "check_close")
    main.emit(ppc_d(32, 3, 1, 44))
    main.emit(ppc_d(11, 0, 3, 0))
    main.branch_conditional(4, 2, "after_lifecycle")

    # Repeated Open is idempotent only for a complete lifecycle.
    main.emit(ppc_d(32, 0, 2, INTERRUPT_INSTALLED_OFFSET))
    main.emit(ppc_d(11, 0, 0, 0))
    main.branch_conditional(12, 2, "open_new")
    main.emit(ppc_d(32, 0, 2, SERVICE_ID_OFFSET))
    main.emit(ppc_d(11, 0, 0, 0))
    main.branch_conditional(12, 2, "open_cleanup_residue")
    main.emit(ppc_d(32, 0, 2, BAR1_BASE_OFFSET))
    main.emit(ppc_d(11, 0, 0, 0))
    main.branch_conditional(12, 2, "open_cleanup_residue")
    # A failed rollback retains the complete ownership tuple so cleanup can be
    # retried. Do not mistake that residue for an idempotently-open driver.
    main.emit(ppc_d(32, 0, 2, LIFECYCLE_LAST_STATUS_OFFSET))
    main.emit(ppc_d(11, 0, 0, 0))
    main.branch_conditional(4, 2, "open_cleanup_residue")
    main.branch("after_lifecycle")

    main.label("open_new")
    # Any old saved tuple/service means a previous rollback did not finish.
    main.emit(ppc_d(32, 0, 2, SAVED_FUNCTIONS_VALID_OFFSET))
    main.emit(ppc_d(11, 0, 0, 0))
    main.branch_conditional(4, 2, "open_cleanup_residue")
    main.emit(ppc_d(32, 0, 2, SERVICE_ID_OFFSET))
    main.emit(ppc_d(11, 0, 0, 0))
    main.branch_conditional(4, 2, "open_cleanup_residue")
    main.emit(ppc_d(14, 0, 0, 0))
    main.emit(ppc_d(36, 0, 2, LIFECYCLE_LAST_STATUS_OFFSET))

    emit_get_property(
        main, DRIVER_IST_NAME_OFFSET, DRIVER_IST_OFFSET, DRIVER_IST_SIZE,
        OPEN_STAGE_DRIVER_IST_SIZE, OPEN_STAGE_DRIVER_IST_GET,
        "open_failed", "open_without_interrupts",
    )
    emit_get_property(
        main, AAPL_ADDRESS_NAME_OFFSET, AAPL_ADDRESS_OFFSET,
        AAPL_ADDRESS_SIZE, OPEN_STAGE_AAPL_ADDRESS_SIZE,
        OPEN_STAGE_AAPL_ADDRESS_GET, "open_failed",
    )
    emit_get_property(
        main, ASSIGNED_ADDRESSES_NAME_OFFSET, ASSIGNED_ADDRESSES_OFFSET,
        ASSIGNED_ADDRESSES_SIZE, OPEN_STAGE_ASSIGNED_ADDRESSES_SIZE,
        OPEN_STAGE_ASSIGNED_ADDRESSES_GET, "open_failed",
    )

    # driver-ist is three InterruptSetMember values for this endpoint. The
    # runtime-produced primary member is the first tuple; never synthesize it.
    emit_open_stage(main, OPEN_STAGE_REGISTRY_CONTRACT)
    main.emit(ppc_d(32, 9, 2, DRIVER_IST_OFFSET))
    main.emit(ppc_d(11, 0, 9, 0))
    main.branch_conditional(12, 2, "open_bad_contract")
    main.emit(ppc_d(32, 9, 2, DRIVER_IST_OFFSET + 4))
    main.emit(ppc_d(10, 0, 9, 1))        # cmplwi r9,1
    main.branch_conditional(12, 0, "open_bad_contract")  # blt

    # Pair assigned-addresses[1] with AAPL,address[1], select PCI BAR register
    # 0x14, and require a 32-bit memory aperture of at least one page.
    emit_open_stage(main, OPEN_STAGE_BAR_CONTRACT)
    main.emit(ppc_d(32, 9, 2, ASSIGNED_ADDRESSES_OFFSET
                    + PCI_ASSIGNED_BAR1_HI_OFFSET))
    main.emit(ppc_d(28, 9, 0, 0xFF))
    main.emit(ppc_d(11, 0, 0, PCI_BAR1_REGISTER))
    main.branch_conditional(4, 2, "open_bad_contract")
    main.emit(ppc_d(15, 10, 0, 0x0300))
    main.emit(ppc_x(31, 9, 0, 10, 28))   # and r0,r9,r10
    main.emit(ppc_d(15, 10, 0, 0x0200))
    main.emit(ppc_cmpw(0, 10))
    main.branch_conditional(4, 2, "open_bad_contract")
    for offset in (
        PCI_ASSIGNED_BAR1_MID_OFFSET, PCI_ASSIGNED_BAR1_SIZE_HI_OFFSET,
    ):
        main.emit(ppc_d(32, 9, 2, ASSIGNED_ADDRESSES_OFFSET + offset))
        main.emit(ppc_d(11, 0, 9, 0))
        main.branch_conditional(4, 2, "open_bad_contract")
    main.emit(ppc_d(32, 9, 2, ASSIGNED_ADDRESSES_OFFSET
                    + PCI_ASSIGNED_BAR1_SIZE_LO_OFFSET))
    main.emit(ppc_d(10, 0, 9, PCI_MIN_BAR1_SIZE))
    main.branch_conditional(12, 0, "open_bad_contract")  # blt
    main.emit(ppc_d(32, 9, 2, AAPL_ADDRESS_OFFSET + 4))
    main.emit(ppc_d(32, 10, 2, ASSIGNED_ADDRESSES_OFFSET
                    + PCI_ASSIGNED_BAR1_LO_OFFSET))
    main.emit(ppc_cmpw(9, 10))
    main.branch_conditional(4, 2, "open_bad_contract")
    main.emit(ppc_d(11, 0, 9, 0))
    main.branch_conditional(12, 2, "open_bad_contract")
    main.emit(ppc_d(28, 9, 0, 0x0FFF))
    main.emit(ppc_d(11, 0, 0, 0))
    main.branch_conditional(4, 2, "open_bad_contract")

    # Validate the discovered BAR before any write: NSDP magic, v1 major, VBL.
    emit_open_stage(main, OPEN_STAGE_DEVICE_CONTRACT)
    main.emit(ppc_d(32, 0, 9, DISPLAY_REG_MAGIC))
    main.emit(ppc_d(15, 10, 0, (DISPLAY_MAGIC >> 16) & 0xFFFF))
    main.emit(ppc_d(24, 10, 10, DISPLAY_MAGIC & 0xFFFF))
    main.emit(ppc_cmpw(0, 10))
    main.branch_conditional(4, 2, "open_bad_contract")
    main.emit(ppc_d(32, 0, 9, DISPLAY_REG_VERSION))
    main.emit(ppc_rlwinm(0, 0, 16, 16, 31))  # srwi r0,r0,16
    main.emit(ppc_d(11, 0, 0, DISPLAY_VERSION_MAJOR))
    main.branch_conditional(4, 2, "open_bad_contract")
    main.emit(ppc_d(32, 0, 9, DISPLAY_REG_CAPS))
    main.emit(ppc_d(28, 0, 0, DISPLAY_CAP_VBL_IRQ))
    main.emit(ppc_d(11, 0, 0, 0))
    main.branch_conditional(12, 2, "open_bad_contract")
    main.emit(ppc_d(36, 9, 2, BAR1_BASE_OFFSET))
    emit_quiesce_bar(main)

    # Apple DriverServices ABI:
    # GetInterruptFunctions(setID,member,&ref,&handler,&enabler,&disabler).
    emit_open_stage(main, OPEN_STAGE_GET_INTERRUPT_FUNCTIONS)
    main.emit(ppc_d(32, 3, 2, DRIVER_IST_OFFSET))
    main.emit(ppc_d(32, 4, 2, DRIVER_IST_OFFSET + 4))
    main.emit(ppc_d(14, 5, 2, OLD_REFCON_OFFSET))
    main.emit(ppc_d(14, 6, 2, OLD_HANDLER_OFFSET))
    main.emit(ppc_d(14, 7, 2, OLD_ENABLER_OFFSET))
    main.emit(ppc_d(14, 8, 2, OLD_DISABLER_OFFSET))
    emit_import_call(main, "GetInterruptFunctions")
    emit_require_success(main, "open_failed")
    for offset in (OLD_ENABLER_OFFSET, OLD_DISABLER_OFFSET):
        main.emit(ppc_d(32, 0, 2, offset))
        main.emit(ppc_d(11, 0, 0, 0))
        main.branch_conditional(12, 2, "open_bad_contract")

    # Quiesce the old source before replacing the tuple. InterruptDisabler
    # returns its previous Boolean state, not an OSStatus; retain that state so
    # exact restoration can re-enable only a source that entered enabled.
    main.emit(ppc_d(14, 0, 0, 1))
    main.emit(ppc_d(36, 0, 2, SAVED_FUNCTIONS_VALID_OFFSET))
    emit_saved_source_call(main, OLD_DISABLER_OFFSET)
    main.emit(ppc_d(36, 3, 2, OLD_SOURCE_WAS_ENABLED_OFFSET))
    main.emit(ppc_d(14, 0, 0, 0))
    main.emit(ppc_d(36, 0, 2, SOURCE_ENABLED_OFFSET))

    main.emit(ppc_d(14, 3, 2, REG_ENTRY_OFFSET))
    main.emit(ppc_d(15, 4, 0, 0x7662))   # 'vbl '
    main.emit(ppc_d(24, 4, 4, 0x6C20))
    main.emit(ppc_d(14, 5, 2, SERVICE_ID_OFFSET))
    emit_open_stage(main, OPEN_STAGE_VSL_NEW)
    emit_import_call(main, "VSLNewInterruptService")
    emit_require_success(main, "open_failed")
    main.emit(ppc_d(32, 0, 2, SERVICE_ID_OFFSET))
    main.emit(ppc_d(11, 0, 0, 0))
    main.branch_conditional(12, 2, "open_bad_contract")

    # Install(setID,member,NULL,&isr,NULL,NULL). Enabler/disabler stay saved and
    # are restored exactly with the old handler during teardown.
    main.emit(ppc_d(32, 3, 2, DRIVER_IST_OFFSET))
    main.emit(ppc_d(32, 4, 2, DRIVER_IST_OFFSET + 4))
    main.emit(ppc_d(14, 5, 0, 0))
    main.emit(ppc_d(14, 6, 2, ISR_TVECTOR_OFFSET))
    main.emit(ppc_d(14, 7, 0, 0))
    main.emit(ppc_d(14, 8, 0, 0))
    emit_open_stage(main, OPEN_STAGE_INSTALL_INTERRUPT_FUNCTIONS)
    emit_import_call(main, "InstallInterruptFunctions")
    emit_require_success(main, "open_failed")
    main.emit(ppc_d(14, 0, 0, 1))
    main.emit(ppc_d(36, 0, 2, INTERRUPT_INSTALLED_OFFSET))
    emit_increment(main, INTERRUPT_INSTALLS_OFFSET)

    # A successfully-opened video driver owns enabled VBL, matching
    # SheepShaver's historical driver and the QEMU NDRV oracle. Do not unmask
    # from inside kOpen, however: the interrupt could recursively enter VSL
    # before the Driver Manager has returned from the Open transaction. The
    # first subsequent DoDriverIO consumes this guest-only ordering barrier.
    main.emit(ppc_d(14, 0, 0, 1))
    main.emit(ppc_d(36, 0, 2, VBL_ENABLED_OFFSET))
    main.emit(ppc_d(36, 0, 2, OPEN_ARM_PENDING_OFFSET))
    emit_open_stage(main, OPEN_STAGE_COMPLETE)
    main.branch("after_lifecycle")

    # Older NewWorld ROMs may not materialize a DriverServices `driver-ist`
    # for a PCI display endpoint.  The host leaf has already opened the video
    # device successfully, so retain scanout/control support but expose no VBL
    # ownership.  This is a truthful degraded capability: no set/member,
    # service, handler, interrupt result, or missing property is synthesized.
    main.label("open_without_interrupts")
    emit_open_stage(main, OPEN_STAGE_COMPLETE_NO_INTERRUPTS)
    main.branch("after_lifecycle")

    main.label("open_bad_contract")
    main.emit(ppc_d(14, 3, 0, -50))       # paramErr
    emit_record_error(main)
    main.label("open_failed")
    main.branch("cleanup_lifecycle")

    main.label("open_cleanup_residue")
    # Cleanup is deliberately a separate operation; a subsequent Open retries
    # discovery only after every retained handle is gone. Do not
    # report this cleanup-only pass as a successful Open.
    main.emit(ppc_d(14, 3, 0, -50))       # paramErr
    emit_record_error(main)
    main.branch("cleanup_lifecycle")

    main.label("check_close")
    main.emit(ppc_d(11, 0, 6, 1))         # kCloseCommand
    main.branch_conditional(12, 2, "cleanup_lifecycle")
    main.emit(ppc_d(11, 0, 6, 8))         # kFinalizeCommand
    main.branch_conditional(12, 2, "cleanup_lifecycle")
    main.emit(ppc_d(11, 0, 6, 10))        # kSupersededCommand
    main.branch_conditional(12, 2, "cleanup_lifecycle")
    # Every normal DriverIO return synchronizes BAR/source state after the host
    # leaf derives any later VBL_ENABLED transition from cscSetInterrupt.
    main.emit(ppc_d(14, 0, 0, 0))
    main.emit(ppc_d(36, 0, 2, OPEN_ARM_PENDING_OFFSET))
    emit_sync_vbl(main, "after_lifecycle")

    # Optional count-and-decline QuickDraw dispatch probe
    # (NS_SHEEPSTATION_DISPLAY_ACCEL=probe). The host arms NQD_PROBE_ARMED only
    # after EmulOpGuestDesktopReady() on a runtime Control/Status command, never
    # during kInitialize or kOpen. Registration executes strictly in guest PPC
    # when CurrentExecutionLevel() == kTaskLevel (0), inside an 80-byte outgoing
    # sub-frame so Mixed Mode's variadic parameter spills inside NQDMisc cannot
    # overwrite DoDriverIO's saved commandID/commandKind/err slots.
    main.emit(ppc_d(32, 0, 2, NQD_PROBE_ARMED_OFFSET))
    main.emit(ppc_d(11, 0, 0, 0))
    main.branch_conditional(12, 2, "after_lifecycle")
    main.emit(ppc_d(32, 0, 2, NQD_PROBE_STATE_OFFSET))
    main.emit(ppc_d(11, 0, 0, NQD_PROBE_STATE_IDLE))
    main.branch_conditional(4, 2, "after_lifecycle")
    main.emit(ppc_d(32, 0, 1, 44))        # saved err == noErr?
    main.emit(ppc_d(11, 0, 0, 0))
    main.branch_conditional(4, 2, "after_lifecycle")
    main.emit(ppc_d(32, 0, 2, DRIVER_IO_DEPTH_OFFSET))
    main.emit(ppc_d(11, 0, 0, 1))
    main.branch_conditional(4, 2, "after_lifecycle")
    main.emit(ppc_d(32, 0, 2, SECONDARY_RUNNING_OFFSET))
    main.emit(ppc_d(11, 0, 0, 0))
    main.branch_conditional(4, 2, "after_lifecycle")
    main.emit(ppc_d(11, 0, 6, 4))         # kControlCommand
    main.branch_conditional(12, 2, "nqd_probe_check_level")
    main.emit(ppc_d(11, 0, 6, 5))         # kStatusCommand
    main.branch_conditional(4, 2, "after_lifecycle")

    main.label("nqd_probe_check_level")
    main.emit(ppc_d(37, 1, 1, -80))       # stwu r1,-80(r1): protect parent frame
    emit_import_call(main, "CurrentExecutionLevel")
    main.emit(ppc_d(36, 3, 2, NQD_PROBE_LAST_EXEC_LEVEL_OFFSET))
    main.emit(ppc_d(11, 0, 3, 0))         # kTaskLevel == 0
    main.branch_conditional(12, 2, "nqd_probe_register")
    emit_increment(main, NQD_PROBE_NON_TASK_SKIPS_OFFSET)
    main.emit(ppc_d(14, 1, 1, 80))
    main.branch("after_lifecycle")

    main.label("nqd_probe_register")
    emit_increment(main, NQD_PROBE_TASK_ATTEMPTS_OFFSET)
    main.emit(ppc_d(32, 9, 1, 80 + 36))   # saved commandCode
    main.emit(ppc_d(36, 9, 2, NQD_PROBE_REG_COMMAND_OFFSET))
    main.emit(ppc_d(32, 9, 1, 80 + 40))   # saved commandKind
    main.emit(ppc_d(36, 9, 2, NQD_PROBE_REG_KIND_OFFSET))
    main.emit(ppc_d(14, 0, 0, NQD_PROBE_STATE_REGISTERING))
    main.emit(ppc_d(36, 0, 2, NQD_PROBE_STATE_OFFSET))
    main.emit(ppc_d(14, 0, 0, 1))
    main.emit(ppc_d(36, 0, 2, NQD_PROBE_ACTIVE_OFFSET))
    # Activate the resident trampoline bridge (if bound by host) with this
    # instance's live data/TOC pointer before registering any NQDMisc hooks.
    main.emit(ppc_d(32, 9, 2, NQD_RESIDENT_BRIDGE_PTR_OFFSET))
    main.emit(ppc_d(11, 0, 9, 0))
    main.branch_conditional(12, 2, "nqd_probe_bridge_ready")
    main.emit(ppc_d(36, 2, 9, 4))         # bridge->pef_data_ptr = r2
    main.emit(0x7C0004AC)                 # sync
    main.emit(ppc_d(14, 0, 0, 1))
    main.emit(ppc_d(36, 0, 9, 0))         # bridge->active = 1
    main.emit(0x7C0004AC)                 # sync
    main.label("nqd_probe_bridge_ready")
    main.emit(ppc_d(14, 9, 0, 0))
    main.emit(ppc_d(36, 9, 1, 64))        # op index above 24..55 parameter area

    main.label("nqd_probe_reg_loop")
    main.emit(ppc_d(32, 9, 1, 64))
    main.emit(ppc_d(32, 11, 2, NQD_RESIDENT_BRIDGE_PTR_OFFSET))
    main.emit(ppc_d(11, 0, 11, 0))
    main.branch_conditional(12, 2, "nqd_probe_use_pef_tvec")
    # Resident NB2 path: register only non-zero draw TVectors supplied in the
    # resident bridge table (all 8 for probe; opcodes 0 and 2 only for 2D accel).
    main.emit(ppc_rlwinm(10, 9, 2, 0, 29))  # slwi r10,r9,2 (op * 4)
    main.emit(ppc_d(14, 10, 10, NQD_REG_DRAW_TVECTOR_PTRS_OFFSET))
    main.emit(ppc_x(31, 10, 2, 10, 23))     # lwzx r10,r2,r10
    main.emit(ppc_d(11, 0, 10, 0))
    main.branch_conditional(12, 2, "nqd_probe_skip_op")
    main.emit(ppc_d(32, 11, 2, NQD_REG_SYNC_TVECTOR_PTR_OFFSET))
    main.emit(ppc_d(11, 0, 11, 0))
    main.branch_conditional(12, 2, "nqd_probe_skip_op")
    main.branch("nqd_probe_install_one")

    main.label("nqd_probe_use_pef_tvec")
    main.emit(ppc_rlwinm(10, 9, 3, 0, 28))  # slwi r10,r9,3 (op * 8)
    main.emit(ppc_d(14, 10, 10, NQD_DRAW_TVECTORS_OFFSET))
    main.emit(ppc_x(31, 10, 2, 10, 266))    # add r10,r2,r10
    main.emit(ppc_d(14, 11, 2, NQD_SYNC_TVECTOR_OFFSET))

    main.label("nqd_probe_install_one")
    main.emit(ppc_d(36, 10, 2, NQD_HOOK_INFO_OFFSET))
    main.emit(ppc_d(36, 11, 2, NQD_HOOK_INFO_OFFSET + 4))
    main.emit(ppc_d(36, 9, 2, NQD_HOOK_INFO_OFFSET + 8))
    main.emit(ppc_d(14, 3, 0, 6))           # NQDMisc(6, &hook_info)
    main.emit(ppc_d(14, 4, 2, NQD_HOOK_INFO_OFFSET))
    emit_import_call(main, "NQDMisc")
    emit_increment(main, NQD_PROBE_HOOKS_INSTALLED_OFFSET)

    main.label("nqd_probe_skip_op")
    main.emit(ppc_d(32, 9, 1, 64))
    main.emit(ppc_d(14, 9, 9, 1))
    main.emit(ppc_d(36, 9, 1, 64))
    main.emit(ppc_d(11, 0, 9, NQD_DRAW_OP_COUNT))
    main.branch_conditional(12, 0, "nqd_probe_reg_loop")  # blt

    main.emit(ppc_d(14, 0, 0, NQD_PROBE_STATE_REGISTERED))
    main.emit(ppc_d(36, 0, 2, NQD_PROBE_STATE_OFFSET))
    main.emit(ppc_d(14, 1, 1, 80))
    main.branch("after_lifecycle")

    main.label("cleanup_lifecycle")
    main.emit(ppc_d(14, 0, 0, 0))
    main.emit(ppc_d(36, 0, 2, NQD_PROBE_ACTIVE_OFFSET))
    main.emit(ppc_d(36, 0, 2, NQD_PROBE_ARMED_OFFSET))
    main.emit(ppc_d(36, 0, 2, NQD_PROBE_STATE_OFFSET))
    main.emit(ppc_d(36, 0, 2, VBL_ENABLED_OFFSET))
    # NB2 teardown: disarm the resident trampoline bridge and sever its pointer
    # back to this PEF's data section before kClose/kFinalize/kSuperseded can
    # allow CFM to unload the driver fragment.
    main.emit(ppc_d(32, 9, 2, NQD_RESIDENT_BRIDGE_PTR_OFFSET))
    main.emit(ppc_d(11, 0, 9, 0))
    main.branch_conditional(12, 2, "cleanup_after_nqd_bridge")
    main.emit(ppc_d(14, 0, 0, 0))
    main.emit(ppc_d(36, 0, 9, 0))         # bridge->active = 0
    main.emit(0x7C0004AC)                 # sync
    main.emit(ppc_d(36, 0, 9, 4))         # bridge->pef_data_ptr = 0
    main.emit(0x7C0004AC)                 # sync
    emit_increment(main, NQD_DISARM_COUNT_OFFSET)
    main.label("cleanup_after_nqd_bridge")
    emit_quiesce_bar(main)

    # Disable the currently-installed source only once.
    main.emit(ppc_d(32, 0, 2, SOURCE_ENABLED_OFFSET))
    main.emit(ppc_d(11, 0, 0, 0))
    main.branch_conditional(12, 2, "cleanup_dispose")
    emit_saved_source_call(main, OLD_DISABLER_OFFSET)
    main.emit(ppc_d(14, 0, 0, 0))
    main.emit(ppc_d(36, 0, 2, SOURCE_ENABLED_OFFSET))

    main.label("cleanup_dispose")
    # DriverServices drains hardware-queued secondaries before task-level
    # teardown can run on this uniprocessor target. Enforce that lifetime
    # contract instead of disposing a service while callback state is live.
    # Retain the closure/service on failure; a later Close or residue-cleanup
    # Open retries after the callback has drained.
    main.emit(ppc_d(32, 0, 2, SECONDARY_PENDING_OFFSET))
    main.emit(ppc_d(11, 0, 0, 0))
    main.branch_conditional(4, 2, "cleanup_secondary_busy")
    main.emit(ppc_d(32, 0, 2, SECONDARY_RUNNING_OFFSET))
    main.emit(ppc_d(11, 0, 0, 0))
    main.branch_conditional(4, 2, "cleanup_secondary_busy")
    main.emit(ppc_d(32, 3, 2, SERVICE_ID_OFFSET))
    main.emit(ppc_d(11, 0, 3, 0))
    main.branch_conditional(12, 2, "cleanup_restore")
    emit_import_call(main, "VSLDisposeInterruptService")
    emit_require_success(main, "after_lifecycle")
    main.emit(ppc_d(14, 0, 0, 0))
    main.emit(ppc_d(36, 0, 2, SERVICE_ID_OFFSET))
    main.branch("cleanup_restore")

    main.label("cleanup_secondary_busy")
    main.emit(ppc_d(14, 3, 0, -50))       # paramErr: invariant failure
    emit_record_error(main)
    main.branch("after_lifecycle")

    main.label("cleanup_restore")
    main.emit(ppc_d(32, 0, 2, INTERRUPT_INSTALLED_OFFSET))
    main.emit(ppc_d(11, 0, 0, 0))
    main.branch_conditional(12, 2, "cleanup_reenable_old")
    # Restore the exact saved tuple, including refCon/enabler/disabler.
    main.emit(ppc_d(32, 3, 2, DRIVER_IST_OFFSET))
    main.emit(ppc_d(32, 4, 2, DRIVER_IST_OFFSET + 4))
    main.emit(ppc_d(32, 5, 2, OLD_REFCON_OFFSET))
    main.emit(ppc_d(32, 6, 2, OLD_HANDLER_OFFSET))
    main.emit(ppc_d(32, 7, 2, OLD_ENABLER_OFFSET))
    main.emit(ppc_d(32, 8, 2, OLD_DISABLER_OFFSET))
    emit_import_call(main, "InstallInterruptFunctions")
    emit_require_success(main, "after_lifecycle")
    main.emit(ppc_d(14, 0, 0, 0))
    main.emit(ppc_d(36, 0, 2, INTERRUPT_INSTALLED_OFFSET))
    emit_increment(main, INTERRUPT_RESTORES_OFFSET)

    main.label("cleanup_reenable_old")
    # Restore the entry propagation state exactly. InterruptEnabler returns
    # void, so no value in r3 is inspected or recorded.
    main.emit(ppc_d(32, 0, 2, SAVED_FUNCTIONS_VALID_OFFSET))
    main.emit(ppc_d(11, 0, 0, 0))
    main.branch_conditional(12, 2, "cleanup_clear")
    main.emit(ppc_d(32, 0, 2, OLD_SOURCE_WAS_ENABLED_OFFSET))
    main.emit(ppc_d(11, 0, 0, 0))
    main.branch_conditional(12, 2, "cleanup_clear")
    emit_saved_source_call(main, OLD_ENABLER_OFFSET)

    main.label("cleanup_clear")
    # Clear retained ownership only after restoration, re-enable, and VSL
    # disposal all succeeded. Telemetry deliberately survives Close.
    main.emit(ppc_d(14, 0, 0, 0))
    for offset in (
        SOURCE_ENABLED_OFFSET, BAR1_BASE_OFFSET, OLD_REFCON_OFFSET,
        OLD_HANDLER_OFFSET, OLD_ENABLER_OFFSET, OLD_DISABLER_OFFSET,
        SAVED_FUNCTIONS_VALID_OFFSET, OLD_SOURCE_WAS_ENABLED_OFFSET,
        LIFECYCLE_LAST_STATUS_OFFSET, SECONDARY_DEFERRED_OFFSET,
        OPEN_ARM_PENDING_OFFSET,
    ):
        main.emit(ppc_d(36, 0, 2, offset))

    main.label("after_lifecycle")
    main.emit(ppc_d(32, 3, 1, 44))
    main.emit(ppc_d(32, 7, 1, 40))
    main.emit(ppc_d(28, 7, 0, 4))        # immediate command?
    main.branch_conditional(4, 2, "immediate_result")
    main.emit(ppc_d(11, 0, 3, 1))        # ioInProgress?
    main.branch_conditional(12, 2, "return_noerr")
    main.emit(ppc_d(32, 12, 2, IMPORT_OFFSETS["IOCommandIsComplete"]))
    main.emit(ppc_d(32, 0, 12, 0))
    main.emit(ppc_d(36, 2, 1, 20))
    main.emit(ppc_d(32, 2, 12, 4))
    main.emit(0x7C0903A6)
    main.emit(ppc_d(32, 3, 1, 28))
    main.emit(ppc_d(32, 4, 1, 44))
    main.emit(0x4E800421)
    main.emit(ppc_d(32, 2, 1, 20))
    main.branch("epilogue")
    main.label("return_noerr")
    main.emit(ppc_d(14, 3, 0, 0))
    main.branch("epilogue")
    main.label("immediate_result")
    main.emit(ppc_d(32, 3, 1, 44))
    main.label("epilogue")
    main.emit(ppc_d(36, 3, 1, 44))
    main.emit(ppc_d(32, 9, 2, DRIVER_IO_DEPTH_OFFSET))
    main.emit(ppc_d(14, 9, 9, -1))
    main.emit(ppc_d(36, 9, 2, DRIVER_IO_DEPTH_OFFSET))
    main.emit(ppc_d(11, 0, 9, 0))
    main.branch_conditional(4, 2, "epilogue_restore_result")
    main.emit(ppc_d(32, 0, 2, SECONDARY_DEFERRED_OFFSET))
    main.emit(ppc_d(11, 0, 0, 0))
    main.branch_conditional(12, 2, "epilogue_restore_result")
    # Consume the deferred marker before queueing. Queue failure clears
    # PENDING; the next 60 Hz hardware interrupt then retries normally.
    main.emit(ppc_d(14, 0, 0, 0))
    main.emit(ppc_d(36, 0, 2, SECONDARY_DEFERRED_OFFSET))
    main.emit(ppc_d(32, 0, 2, VBL_ENABLED_OFFSET))
    main.emit(ppc_d(11, 0, 0, 0))
    main.branch_conditional(12, 2, "epilogue_restore_result")
    main.emit(ppc_d(32, 0, 2, INTERRUPT_INSTALLED_OFFSET))
    main.emit(ppc_d(11, 0, 0, 0))
    main.branch_conditional(12, 2, "epilogue_restore_result")
    main.emit(ppc_d(32, 0, 2, SECONDARY_PENDING_OFFSET))
    main.emit(ppc_d(11, 0, 0, 0))
    main.branch_conditional(4, 2, "epilogue_restore_result")
    main.emit(ppc_d(32, 0, 2, SERVICE_ID_OFFSET))
    main.emit(ppc_d(11, 0, 0, 0))
    main.branch_conditional(12, 2, "epilogue_restore_result")
    main.emit(ppc_d(14, 0, 0, 1))
    main.emit(ppc_d(36, 0, 2, SECONDARY_PENDING_OFFSET))
    emit_increment(main, SECONDARY_QUEUE_CALLS_OFFSET)
    main.emit(ppc_d(14, 3, 2, SECONDARY_TVECTOR_OFFSET))
    main.emit(ppc_d(14, 4, 0, 0))
    main.emit(ppc_d(14, 5, 2, 0))
    main.emit(ppc_d(14, 6, 0, 0))
    emit_import_call(main, "QueueSecondaryInterruptHandler")
    main.emit(ppc_d(36, 3, 2, SECONDARY_QUEUE_LAST_STATUS_OFFSET))
    main.emit(ppc_d(11, 0, 3, 0))
    main.branch_conditional(12, 2, "epilogue_restore_result")
    emit_increment(main, SECONDARY_QUEUE_ERRORS_OFFSET)
    main.emit(ppc_d(14, 0, 0, 0))
    main.emit(ppc_d(36, 0, 2, SECONDARY_PENDING_OFFSET))
    main.label("epilogue_restore_result")
    main.emit(ppc_d(32, 3, 1, 44))
    main.emit(ppc_d(32, 0, 1, 72))
    main.emit(ppc_d(32, 2, 1, 76))
    main.emit(0x7C0803A6)
    main.emit(ppc_d(14, 1, 1, 64))
    main.emit(0x4E800020)
    main_code = main.finish()

    # InterruptHandler(InterruptSetMember {r3,r4}, refCon r5, count r6).
    # BAR status is the ownership discriminator. InstallInterruptFunctions
    # replaces the existing tuple rather than adding a peer, so an unrelated
    # shared-source interrupt must be delegated to the saved handler; merely
    # returning kIsrIsNotComplete would strand the previous owner's device.
    isr = PPCCode()
    isr.emit(0x7C0802A6)
    isr.emit(ppc_d(36, 2, 1, 12))
    isr.emit(ppc_d(36, 0, 1, 8))
    isr.emit(ppc_d(37, 1, 1, -64))
    # Preserve the incoming DriverServices ABI for the saved handler. The
    # display-owned path may freely reuse r3-r6 after this point.
    isr.emit(ppc_d(36, 3, 1, 24))
    isr.emit(ppc_d(36, 4, 1, 28))
    isr.emit(ppc_d(36, 5, 1, 32))
    isr.emit(ppc_d(36, 6, 1, 36))
    emit_increment(isr, ISR_CALLS_OFFSET)
    first_isr_recorded = "first_isr_recorded"
    no_driver_io_overlap = "no_driver_io_overlap"
    isr.emit(ppc_d(32, 9, 2, FIRST_ISR_SEEN_OFFSET))
    isr.emit(ppc_d(11, 0, 9, 0))
    isr.branch_conditional(4, 2, first_isr_recorded)
    isr.emit(ppc_d(14, 9, 0, 1))
    isr.emit(ppc_d(36, 9, 2, FIRST_ISR_SEEN_OFFSET))
    isr.emit(ppc_d(32, 9, 2, DRIVER_IO_DEPTH_OFFSET))
    isr.emit(ppc_d(36, 9, 2, FIRST_ISR_DEPTH_OFFSET))
    isr.emit(ppc_d(32, 9, 2, CURRENT_COMMAND_OFFSET))
    isr.emit(ppc_d(36, 9, 2, FIRST_ISR_COMMAND_OFFSET))
    isr.label(first_isr_recorded)
    isr.emit(ppc_d(32, 9, 2, DRIVER_IO_DEPTH_OFFSET))
    isr.emit(ppc_d(11, 0, 9, 0))
    isr.branch_conditional(12, 2, no_driver_io_overlap)
    emit_increment(isr, ISR_DURING_DRIVER_IO_OFFSET)
    isr.label(no_driver_io_overlap)
    isr.emit(ppc_d(32, 0, 2, INTERRUPT_INSTALLED_OFFSET))
    isr.emit(ppc_d(11, 0, 0, 0))
    isr.branch_conditional(12, 2, "isr_not_complete")
    isr.emit(ppc_d(32, 9, 2, BAR1_BASE_OFFSET))
    isr.emit(ppc_d(11, 0, 9, 0))
    isr.branch_conditional(12, 2, "isr_not_complete")
    isr.emit(ppc_d(32, 0, 9, DISPLAY_REG_IRQ_STATUS))
    isr.emit(ppc_d(28, 0, 0, DISPLAY_IRQ_VBL))
    isr.emit(ppc_d(11, 0, 0, 0))
    isr.branch_conditional(12, 2, "isr_not_complete")

    # W1C and eieio precede secondary scheduling so this level source is
    # withdrawn before DriverServices leaves primary interrupt context.
    isr.emit(ppc_d(14, 0, 0, DISPLAY_IRQ_VBL))
    isr.emit(ppc_d(36, 0, 9, DISPLAY_REG_IRQ_ACK))
    isr.emit(0x7C0006AC)
    emit_increment(isr, ISR_HANDLED_OFFSET)
    isr.emit(ppc_d(32, 3, 2, SERVICE_ID_OFFSET))
    isr.emit(ppc_d(11, 0, 3, 0))
    isr.branch_conditional(12, 2, "isr_complete")
    # DriverServices may run a queued secondary before returning to the
    # interrupted task. Never let our VSL callback recursively enter while the
    # NDRV's own DoDriverIO wrapper is active; its epilogue queues the deferred
    # delivery after publishing depth zero.
    isr.emit(ppc_d(32, 0, 2, SECONDARY_DEFERRED_OFFSET))
    isr.emit(ppc_d(11, 0, 0, 0))
    isr.branch_conditional(4, 2, "isr_coalesced")
    isr.emit(ppc_d(32, 0, 2, DRIVER_IO_DEPTH_OFFSET))
    isr.emit(ppc_d(11, 0, 0, 0))
    isr.branch_conditional(12, 2, "isr_queue_check")
    isr.emit(ppc_d(14, 0, 0, 1))
    isr.emit(ppc_d(36, 0, 2, SECONDARY_DEFERRED_OFFSET))
    emit_increment(isr, SECONDARY_DEFERRED_COUNT_OFFSET)
    isr.branch("isr_complete")

    isr.label("isr_queue_check")
    isr.emit(ppc_d(32, 0, 2, SECONDARY_PENDING_OFFSET))
    isr.emit(ppc_d(11, 0, 0, 0))
    isr.branch_conditional(4, 2, "isr_coalesced")
    isr.emit(ppc_d(14, 0, 0, 1))
    isr.emit(ppc_d(36, 0, 2, SECONDARY_PENDING_OFFSET))
    emit_increment(isr, SECONDARY_QUEUE_CALLS_OFFSET)
    # QueueSecondaryInterruptHandler(handler, exceptionHandler, p1, p2).
    # The relocated TVector supplies this PEF's TOC to the callback. Pass the
    # same stable data-section base as p1 as an explicit, redundant context;
    # the secondary entry restores r2 from it before touching driver state.
    isr.emit(ppc_d(14, 3, 2, SECONDARY_TVECTOR_OFFSET))
    isr.emit(ppc_d(14, 4, 0, 0))
    isr.emit(ppc_d(14, 5, 2, 0))
    isr.emit(ppc_d(14, 6, 0, 0))
    emit_import_call(isr, "QueueSecondaryInterruptHandler")
    isr.emit(ppc_d(36, 3, 2, SECONDARY_QUEUE_LAST_STATUS_OFFSET))
    isr.emit(ppc_d(11, 0, 3, 0))
    isr.branch_conditional(12, 2, "isr_complete")
    emit_increment(isr, SECONDARY_QUEUE_ERRORS_OFFSET)
    isr.emit(ppc_d(14, 0, 0, 0))
    isr.emit(ppc_d(36, 0, 2, SECONDARY_PENDING_OFFSET))
    isr.branch("isr_complete")

    isr.label("isr_coalesced")
    emit_increment(isr, SECONDARY_QUEUE_COALESCED_OFFSET)

    # Once this BAR claimed the source, return complete even if queueing failed.
    isr.label("isr_complete")
    isr.emit(ppc_d(14, 3, 0, 0))
    isr.branch("isr_epilogue")
    isr.label("isr_not_complete")
    emit_increment(isr, ISR_NOT_HANDLED_OFFSET)
    # We own the DriverServices tuple for this set/member, not the whole
    # physical wire. Forward non-display events to the handler displaced at
    # Open, with its original refCon and the current set/member/count.
    isr.emit(ppc_d(32, 0, 2, OLD_HANDLER_OFFSET))
    isr.emit(ppc_d(11, 0, 0, 0))
    isr.branch_conditional(12, 2, "isr_no_saved_handler")
    isr.emit(ppc_d(32, 3, 1, 24))
    isr.emit(ppc_d(32, 4, 1, 28))
    isr.emit(ppc_d(32, 5, 2, OLD_REFCON_OFFSET))
    isr.emit(ppc_d(32, 6, 1, 36))
    emit_dynamic_call(isr, OLD_HANDLER_OFFSET)
    isr.branch("isr_epilogue")
    isr.label("isr_no_saved_handler")
    isr.emit(ppc_d(14, 3, 0, -1))
    isr.label("isr_epilogue")
    # Distinguish a handler that claimed/queued its work from one that actually
    # returned to DriverServices; the surrounding NK EOI is outside this PEF.
    emit_increment(isr, ISR_RETURNS_OFFSET)
    isr.emit(ppc_d(32, 0, 1, 72))
    isr.emit(ppc_d(32, 2, 1, 76))
    isr.emit(0x7C0803A6)
    isr.emit(ppc_d(14, 1, 1, 64))
    isr.emit(0x4E800020)
    isr_code = isr.finish()

    # SecondaryInterruptHandler2(p1, p2) runs below primary hardware interrupt
    # level. DriverServices serializes secondary handlers. Clear PENDING at
    # entry so one hardware interrupt may queue a follow-up while this handler
    # runs; later ticks coalesce behind that one queued delivery.
    secondary = PPCCode()
    secondary.emit(0x7C0802A6)
    secondary.emit(ppc_d(36, 2, 1, 12))
    secondary.emit(ppc_d(36, 0, 1, 8))
    secondary.emit(ppc_d(37, 1, 1, -64))
    secondary.emit(ppc_x(31, 3, 2, 3, 444))  # mr r2,r3 (p1=data/TOC)
    emit_increment(secondary, SECONDARY_CALLS_OFFSET)
    secondary.emit(ppc_d(14, 0, 0, 0))
    secondary.emit(ppc_d(36, 0, 2, SECONDARY_PENDING_OFFSET))
    secondary.emit(ppc_d(14, 0, 0, 1))
    secondary.emit(ppc_d(36, 0, 2, SECONDARY_RUNNING_OFFSET))
    secondary.emit(ppc_d(14, 3, 0, 0))
    secondary.emit(ppc_d(32, 0, 2, DRIVER_IO_DEPTH_OFFSET))
    secondary.emit(ppc_d(11, 0, 0, 0))
    secondary.branch_conditional(4, 2, "secondary_defer")
    secondary.emit(ppc_d(32, 0, 2, VBL_ENABLED_OFFSET))
    secondary.emit(ppc_d(11, 0, 0, 0))
    secondary.branch_conditional(12, 2, "secondary_skip")
    secondary.emit(ppc_d(32, 0, 2, INTERRUPT_INSTALLED_OFFSET))
    secondary.emit(ppc_d(11, 0, 0, 0))
    secondary.branch_conditional(12, 2, "secondary_skip")
    secondary.emit(ppc_d(32, 3, 2, SERVICE_ID_OFFSET))
    secondary.emit(ppc_d(11, 0, 3, 0))
    secondary.branch_conditional(12, 2, "secondary_skip")
    emit_increment(secondary, VSL_DO_CALLS_OFFSET)
    emit_import_call(secondary, "VSLDoInterruptService")
    secondary.emit(ppc_d(36, 3, 2, VSL_DO_LAST_STATUS_OFFSET))
    secondary.emit(ppc_d(11, 0, 3, 0))
    secondary.branch_conditional(12, 2, "secondary_finish")
    emit_increment(secondary, VSL_DO_ERRORS_OFFSET)
    secondary.emit(ppc_d(14, 3, 0, -1))
    secondary.branch("secondary_finish")
    secondary.label("secondary_defer")
    secondary.emit(ppc_d(14, 0, 0, 1))
    secondary.emit(ppc_d(36, 0, 2, SECONDARY_DEFERRED_OFFSET))
    emit_increment(secondary, SECONDARY_DEFERRED_COUNT_OFFSET)
    secondary.emit(ppc_d(14, 3, 0, 0))
    secondary.branch("secondary_finish")
    secondary.label("secondary_skip")
    emit_increment(secondary, SECONDARY_SKIPS_OFFSET)
    secondary.emit(ppc_d(14, 3, 0, 0))
    secondary.label("secondary_finish")
    secondary.emit(ppc_d(14, 0, 0, 0))
    secondary.emit(ppc_d(36, 0, 2, SECONDARY_RUNNING_OFFSET))
    secondary.emit(ppc_d(32, 0, 1, 72))
    secondary.emit(ppc_d(32, 2, 1, 76))
    secondary.emit(0x7C0803A6)
    secondary.emit(ppc_d(14, 1, 1, 64))
    secondary.emit(0x4E800020)
    secondary_code = secondary.finish()

    # Pure-guest leaf count-and-decline QuickDraw callbacks. Each opcode entry
    # tags r0 with its accl_hook_info index (0..7), records invocation counts
    # and parameter pointers in this NDRV's data section, leaves acclDrawProc
    # untouched, and returns r3=0 so stock QuickDraw draws every pixel.
    nqd = PPCCode()
    for op in range(NQD_DRAW_OP_COUNT):
        nqd.label(f"nqd_draw_op_{op}")
        nqd.emit(ppc_d(14, 0, 0, op))
        nqd.branch("nqd_draw_common")
    nqd.label("nqd_draw_common")
    nqd.emit(ppc_d(32, 9, 2, NQD_PROBE_ACTIVE_OFFSET))
    nqd.emit(ppc_d(11, 0, 9, 0))
    nqd.branch_conditional(12, 2, "nqd_draw_inactive")
    emit_increment(nqd, NQD_PROBE_DRAW_CALLS_OFFSET)
    nqd.emit(ppc_rlwinm(10, 0, 2, 0, 29))
    nqd.emit(ppc_d(14, 10, 10, NQD_PROBE_OP_CALLS_OFFSET))
    nqd.emit(ppc_x(31, 9, 2, 10, 23))     # lwzx r9,r2,r10
    nqd.emit(ppc_d(14, 9, 9, 1))
    nqd.emit(ppc_x(31, 9, 2, 10, 151))    # stwx r9,r2,r10
    nqd.emit(ppc_d(32, 9, 2, NQD_PROBE_FIRST_PARAMS_OFFSET))
    nqd.emit(ppc_d(11, 0, 9, 0))
    nqd.branch_conditional(4, 2, "nqd_draw_have_first")
    nqd.emit(ppc_d(36, 3, 2, NQD_PROBE_FIRST_PARAMS_OFFSET))
    nqd.label("nqd_draw_have_first")
    nqd.emit(ppc_d(36, 3, 2, NQD_PROBE_LAST_PARAMS_OFFSET))
    nqd.emit(ppc_d(14, 3, 0, 0))
    nqd.emit(0x4E800020)
    nqd.label("nqd_draw_inactive")
    emit_increment(nqd, NQD_PROBE_INACTIVE_CALLS_OFFSET)
    nqd.emit(ppc_d(14, 3, 0, 0))
    nqd.emit(0x4E800020)
    nqd.label("nqd_sync")
    emit_increment(nqd, NQD_PROBE_SYNC_CALLS_OFFSET)
    nqd.emit(ppc_d(14, 3, 0, 1))
    nqd.emit(0x4E800020)
    nqd_code = nqd.finish()

    isr_code_offset = len(main_code)
    secondary_code_offset = isr_code_offset + len(isr_code)
    nqd_code_offset = secondary_code_offset + len(secondary_code)
    nqd_draw_op_offsets = tuple(
        nqd_code_offset + nqd.labels[f"nqd_draw_op_{op}"] * 4
        for op in range(NQD_DRAW_OP_COUNT)
    )
    nqd_sync_code_offset = nqd_code_offset + nqd.labels["nqd_sync"] * 4
    code = main_code + isr_code + secondary_code + nqd_code

    # data+0 is DoDriverIO's TVector and data+8 is DriverDescription.
    import_header = IMPORT_MAGIC + u32(IMPORT_VERSION) + u32(IMPORT_COUNT)
    assert 8 + len(driver_description()) == IMPORT_HEADER_OFFSET
    import_table_offset = IMPORT_POINTERS_OFFSET
    data = bytearray(
        bytes(8)
        + driver_description()
        + import_header
        + bytes(IMPORT_COUNT * 4)
    )
    data += bytes(ISR_TVECTOR_OFFSET - len(data))
    data += u32(isr_code_offset) + u32(0)
    assert len(data) == SECONDARY_TVECTOR_OFFSET
    data += u32(secondary_code_offset) + u32(0)
    assert len(data) == NQD_DRAW_TVECTORS_OFFSET
    for op_code_offset in nqd_draw_op_offsets:
        data += u32(op_code_offset) + u32(0)
    assert len(data) == NQD_SYNC_TVECTOR_OFFSET
    data += u32(nqd_sync_code_offset) + u32(0)
    data += bytes(DRIVER_IST_NAME_OFFSET - len(data))
    data += DRIVER_IST_NAME + AAPL_ADDRESS_NAME + ASSIGNED_ADDRESSES_NAME
    data += bytes(GAMMA_OFFSET + GAMMA_SCRATCH_SIZE - len(data))
    assert len(data) == GAMMA_OFFSET + GAMMA_SCRATCH_SIZE

    loader = build_loader(
        import_table_offset,
        ISR_TVECTOR_OFFSET,
        SECONDARY_TVECTOR_OFFSET,
    )

    header_size = 40
    section_headers_size = 3 * 28
    loader_offset = align(header_size + section_headers_size)
    code_offset = align(loader_offset + len(loader))
    data_offset = align(code_offset + len(code))
    total_size = data_offset + len(data)

    header = (
        fourcc("Joy!")
        + fourcc("peff")
        + fourcc("pwpc")
        + u32(1)
        + u32(0)
        + u32(0)
        + u32(0)
        + u32(0)
        + u16(3)
        + u16(2)
        + u32(0)
    )
    sections = (
        section_header(len(code), len(code), len(code), code_offset, 0, 4)
        + section_header(len(data), len(data), len(data), data_offset, 1, 1)
        + section_header(0, 0, len(loader), loader_offset, 4, 4)
    )

    blob = bytearray(total_size)
    blob[: len(header)] = header
    blob[header_size : header_size + len(sections)] = sections
    blob[loader_offset : loader_offset + len(loader)] = loader
    blob[code_offset : code_offset + len(code)] = code
    blob[data_offset : data_offset + len(data)] = data
    validate_blob(bytes(blob))
    return bytes(blob)


def validate_blob(blob: bytes) -> None:
    assert blob[:12] == b"Joy!peffpwpc"
    section_count, instantiated = struct.unpack_from(">HH", blob, 32)
    assert (section_count, instantiated) == (3, 2)
    sections = [
        struct.unpack_from(">i5IBBBB", blob, 40 + index * 28)
        for index in range(section_count)
    ]
    assert [section[6] for section in sections] == [0, 1, 4]
    code_offset = sections[0][5]
    code = blob[code_offset : code_offset + sections[0][2]]
    main_prologue = (
        0x7C0802A6,
        ppc_d(36, 2, 1, 12),
        ppc_d(36, 0, 1, 8),
        ppc_d(37, 1, 1, -64),
        ppc_d(36, 3, 1, 24),
        ppc_d(36, 4, 1, 28),
        ppc_d(36, 5, 1, 32),
        ppc_d(36, 6, 1, 36),
        ppc_d(36, 7, 1, 40),
        ppc_d(32, 9, 2, DRIVER_IO_DEPTH_OFFSET),
        ppc_d(14, 9, 9, 1),
        ppc_d(36, 9, 2, DRIVER_IO_DEPTH_OFFSET),
        ppc_d(36, 6, 2, CURRENT_COMMAND_OFFSET),
        ppc_d(14, 8, 2, IMPORT_HEADER_OFFSET),
    )
    assert struct.unpack_from(
        f">{len(main_prologue)}I", blob, code_offset
    ) == main_prologue
    data = sections[1]
    data_offset = data[5]
    assert blob[
        data_offset + IMPORT_HEADER_OFFSET :
        data_offset + IMPORT_POINTERS_OFFSET
    ] == (
        IMPORT_MAGIC + u32(IMPORT_VERSION) + u32(IMPORT_COUNT)
    )
    isr_code_offset, isr_toc = struct.unpack_from(
        ">II", blob, data_offset + ISR_TVECTOR_OFFSET
    )
    assert isr_toc == 0
    assert isr_code_offset < sections[0][2]
    secondary_code_offset, secondary_toc = struct.unpack_from(
        ">II", blob, data_offset + SECONDARY_TVECTOR_OFFSET
    )
    assert secondary_toc == 0
    assert isr_code_offset < secondary_code_offset < sections[0][2]
    prev_nqd_offset = secondary_code_offset
    for op in range(NQD_DRAW_OP_COUNT):
        op_offset, op_toc = struct.unpack_from(
            ">II", blob, data_offset + NQD_DRAW_TVECTORS_OFFSET + op * 8
        )
        assert op_toc == 0
        assert prev_nqd_offset < op_offset < sections[0][2]
        prev_nqd_offset = op_offset
    nqd_sync_offset, nqd_sync_toc = struct.unpack_from(
        ">II", blob, data_offset + NQD_SYNC_TVECTOR_OFFSET
    )
    assert nqd_sync_toc == 0
    assert prev_nqd_offset < nqd_sync_offset < sections[0][2]
    nqd_code_offset = struct.unpack_from(
        ">I", blob, data_offset + NQD_DRAW_TVECTORS_OFFSET
    )[0]
    isr_prologue = (
        0x7C0802A6,
        ppc_d(36, 2, 1, 12),
        ppc_d(36, 0, 1, 8),
        ppc_d(37, 1, 1, -64),
        ppc_d(36, 3, 1, 24),
        ppc_d(36, 4, 1, 28),
        ppc_d(36, 5, 1, 32),
        ppc_d(36, 6, 1, 36),
        ppc_d(32, 9, 2, ISR_CALLS_OFFSET),
        ppc_d(14, 9, 9, 1),
        ppc_d(36, 9, 2, ISR_CALLS_OFFSET),
    )
    assert struct.unpack_from(
        f">{len(isr_prologue)}I",
        blob,
        code_offset + isr_code_offset,
    ) == isr_prologue
    secondary_prologue = (
        0x7C0802A6,
        ppc_d(36, 2, 1, 12),
        ppc_d(36, 0, 1, 8),
        ppc_d(37, 1, 1, -64),
        ppc_x(31, 3, 2, 3, 444),
        ppc_d(32, 9, 2, SECONDARY_CALLS_OFFSET),
        ppc_d(14, 9, 9, 1),
        ppc_d(36, 9, 2, SECONDARY_CALLS_OFFSET),
    )
    assert struct.unpack_from(
        f">{len(secondary_prologue)}I",
        blob,
        code_offset + secondary_code_offset,
    ) == secondary_prologue

    def import_call_words(import_name: str) -> tuple[int, ...]:
        return (
            ppc_d(32, 12, 2, IMPORT_OFFSETS[import_name]),
            ppc_d(32, 0, 12, 0),
            ppc_d(36, 2, 1, 20),
            ppc_d(32, 2, 12, 4),
            0x7C0903A6,
            0x4E800421,
            ppc_d(32, 2, 1, 20),
        )

    def words(*values: int) -> bytes:
        return b"".join(u32(value) for value in values)

    # The timer lane is gone from both the import namespace and the generated
    # data contract. NameRegistry discovery is exact-size and performed for all
    # three properties.
    for retired in (
        b"UpTime\0", b"AddDurationToAbsolute\0",
        b"SetInterruptTimer\0", b"CancelTimer\0",
    ):
        assert retired not in blob
    assert blob[
        data_offset + DRIVER_IST_NAME_OFFSET :
        data_offset + DRIVER_IST_NAME_OFFSET + len(DRIVER_IST_NAME)
    ] == DRIVER_IST_NAME
    assert blob[
        data_offset + AAPL_ADDRESS_NAME_OFFSET :
        data_offset + AAPL_ADDRESS_NAME_OFFSET + len(AAPL_ADDRESS_NAME)
    ] == AAPL_ADDRESS_NAME
    assert blob[
        data_offset + ASSIGNED_ADDRESSES_NAME_OFFSET :
        data_offset + ASSIGNED_ADDRESSES_NAME_OFFSET
        + len(ASSIGNED_ADDRESSES_NAME)
    ] == ASSIGNED_ADDRESSES_NAME
    for api, expected in (
        ("RegistryPropertyGetSize", 3),
        ("RegistryPropertyGet", 3),
        ("GetInterruptFunctions", 1),
        ("InstallInterruptFunctions", 2),
        ("QueueSecondaryInterruptHandler", 2),
        ("CurrentExecutionLevel", 1),
        ("NQDMisc", 1),
    ):
        assert code.count(words(*import_call_words(api))) == expected

    # Pin Apple's six-register DriverServices ABI at both replacement and
    # exact-tuple restoration sites. The interrupt identity comes from
    # driver-ist; no set/member literal or BAR base is embedded.
    install_new = words(
        ppc_d(32, 3, 2, DRIVER_IST_OFFSET),
        ppc_d(32, 4, 2, DRIVER_IST_OFFSET + 4),
        ppc_d(14, 5, 0, 0),
        ppc_d(14, 6, 2, ISR_TVECTOR_OFFSET),
        ppc_d(14, 7, 0, 0),
        ppc_d(14, 8, 0, 0),
        ppc_d(14, 0, 0, OPEN_STAGE_INSTALL_INTERRUPT_FUNCTIONS),
        ppc_d(36, 0, 2, OPEN_STAGE_OFFSET),
        *import_call_words("InstallInterruptFunctions"),
    )
    restore_old = words(
        ppc_d(32, 3, 2, DRIVER_IST_OFFSET),
        ppc_d(32, 4, 2, DRIVER_IST_OFFSET + 4),
        ppc_d(32, 5, 2, OLD_REFCON_OFFSET),
        ppc_d(32, 6, 2, OLD_HANDLER_OFFSET),
        ppc_d(32, 7, 2, OLD_ENABLER_OFFSET),
        ppc_d(32, 8, 2, OLD_DISABLER_OFFSET),
        *import_call_words("InstallInterruptFunctions"),
    )
    get_old = words(
        ppc_d(14, 0, 0, OPEN_STAGE_GET_INTERRUPT_FUNCTIONS),
        ppc_d(36, 0, 2, OPEN_STAGE_OFFSET),
        ppc_d(32, 3, 2, DRIVER_IST_OFFSET),
        ppc_d(32, 4, 2, DRIVER_IST_OFFSET + 4),
        ppc_d(14, 5, 2, OLD_REFCON_OFFSET),
        ppc_d(14, 6, 2, OLD_HANDLER_OFFSET),
        ppc_d(14, 7, 2, OLD_ENABLER_OFFSET),
        ppc_d(14, 8, 2, OLD_DISABLER_OFFSET),
        *import_call_words("GetInterruptFunctions"),
    )
    assert code.count(install_new) == 1
    assert code.count(restore_old) == 1
    assert code.count(get_old) == 1
    assert u32(0x82000000) not in blob
    bar_selector = words(
        ppc_d(32, 9, 2, ASSIGNED_ADDRESSES_OFFSET
              + PCI_ASSIGNED_BAR1_HI_OFFSET),
        ppc_d(28, 9, 0, 0xFF),
        ppc_d(11, 0, 0, PCI_BAR1_REGISTER),
    )
    bar_alignment = words(
        ppc_d(28, 9, 0, 0x0FFF),
        ppc_d(11, 0, 0, 0),
    )
    assert code.count(bar_selector) == 1
    assert code.count(bar_alignment) == 1

    # Every BAR shutdown has the required MASK/CONTROL/ACK/eieio order. Enable
    # exposes CONTROL before MASK, with an ordering barrier between them.
    quiesce = words(
        ppc_d(14, 0, 0, 0),
        ppc_d(36, 0, 9, DISPLAY_REG_IRQ_MASK),
        ppc_d(36, 0, 9, DISPLAY_REG_CONTROL),
        ppc_d(14, 0, 0, DISPLAY_IRQ_VBL),
        ppc_d(36, 0, 9, DISPLAY_REG_IRQ_ACK),
        0x7C0006AC,
    )
    enable_bar = words(
        ppc_d(32, 9, 2, BAR1_BASE_OFFSET),
        ppc_d(14, 0, 0, 1),
        ppc_d(36, 0, 9, DISPLAY_REG_CONTROL),
        0x7C0006AC,
        ppc_d(36, 0, 9, DISPLAY_REG_IRQ_MASK),
        0x7C0006AC,
    )
    assert code.count(quiesce) == 3
    assert code.count(enable_bar) == 1

    # ISR ownership is decided from IRQ_STATUS. It W1C-acknowledges and orders
    # the device before coalescing one native DriverServices secondary call.
    # Only the secondary callback may enter VideoServices. Neither ISR nor
    # secondary may call NQDMisc.
    isr_code = code[isr_code_offset:secondary_code_offset]
    secondary_code = code[secondary_code_offset:nqd_code_offset]
    assert isr_code.count(words(*import_call_words("NQDMisc"))) == 0
    assert secondary_code.count(words(*import_call_words("NQDMisc"))) == 0
    status_ack = words(
        ppc_d(32, 0, 9, DISPLAY_REG_IRQ_STATUS),
        ppc_d(28, 0, 0, DISPLAY_IRQ_VBL),
        ppc_d(11, 0, 0, 0),
    )
    ack_vsl = words(
        ppc_d(14, 0, 0, DISPLAY_IRQ_VBL),
        ppc_d(36, 0, 9, DISPLAY_REG_IRQ_ACK),
        0x7C0006AC,
        ppc_d(32, 9, 2, ISR_HANDLED_OFFSET),
        ppc_d(14, 9, 9, 1),
        ppc_d(36, 9, 2, ISR_HANDLED_OFFSET),
    )
    queue_secondary = words(
        ppc_d(14, 3, 2, SECONDARY_TVECTOR_OFFSET),
        ppc_d(14, 4, 0, 0),
        ppc_d(14, 5, 2, 0),
        ppc_d(14, 6, 0, 0),
        *import_call_words("QueueSecondaryInterruptHandler"),
        ppc_d(36, 3, 2, SECONDARY_QUEUE_LAST_STATUS_OFFSET),
        ppc_d(11, 0, 3, 0),
    )
    vsl_secondary_telemetry = b"".join(
        u32(word)
        for word in (
            ppc_d(32, 9, 2, VSL_DO_CALLS_OFFSET),
            ppc_d(14, 9, 9, 1),
            ppc_d(36, 9, 2, VSL_DO_CALLS_OFFSET),
            *import_call_words("VSLDoInterruptService"),
            ppc_d(36, 3, 2, VSL_DO_LAST_STATUS_OFFSET),
            ppc_d(11, 0, 3, 0),
        )
    )
    assert isr_code.count(status_ack) == 1
    assert isr_code.count(ack_vsl) == 1
    assert isr_code.count(queue_secondary) == 1
    assert isr_code.count(
        words(*import_call_words("VSLDoInterruptService"))
    ) == 0
    assert secondary_code.count(vsl_secondary_telemetry) == 1
    assert isr_code.count(u32(ppc_d(14, 3, 0, 0))) >= 1
    delegate_guard = words(
        ppc_d(32, 0, 2, OLD_HANDLER_OFFSET),
        ppc_d(11, 0, 0, 0),
    )
    delegate_args = words(
        ppc_d(32, 3, 1, 24),
        ppc_d(32, 4, 1, 28),
        ppc_d(32, 5, 2, OLD_REFCON_OFFSET),
        ppc_d(32, 6, 1, 36),
    )
    assert isr_code.count(delegate_guard) == 1
    assert isr_code.count(delegate_args) == 1
    assert isr_code.count(words(
        ppc_d(32, 12, 2, OLD_HANDLER_OFFSET),
        ppc_d(32, 0, 12, 0),
        ppc_d(36, 2, 1, 20),
        ppc_d(32, 2, 12, 4),
        0x7C0903A6,
        0x4E800421,
        ppc_d(32, 2, 1, 20),
    )) == 1
    assert isr_code.count(u32(ppc_d(14, 3, 0, -1))) == 1

    main_epilogue = b"".join(
        u32(word)
        for word in (
            ppc_d(32, 0, 1, 72),
            ppc_d(32, 2, 1, 76),
            0x7C0803A6,
            ppc_d(14, 1, 1, 64),
            0x4E800020,
        )
    )
    # Main entry, primary ISR, and secondary handler use the same 64-byte CFM
    # frame contract.
    assert code.count(main_epilogue) == 3

    loader_offset = sections[2][5]
    loader_header = struct.unpack_from(">6i8I", blob, loader_offset)
    assert loader_header[6:9] == (4, IMPORT_COUNT, 1)
    relocation_headers_offset = (
        loader_offset + 56 + 4 * 24 + IMPORT_COUNT * 4
    )
    section_index, reserved, chunks, first = struct.unpack_from(
        ">HHII", blob, relocation_headers_offset
    )
    expected_reloc_chunks = (
        0x4600,
        0x8000 | ((IMPORT_POINTERS_OFFSET - 8) - 1),
        0x4A00 | (IMPORT_COUNT - 1),
        0x8000
        | (
            ISR_TVECTOR_OFFSET
            - (IMPORT_POINTERS_OFFSET + IMPORT_COUNT * 4)
            - 1
        ),
        *(0x4600,) * (2 + NQD_DRAW_OP_COUNT + 1),
    )
    assert (section_index, reserved, chunks, first) == (
        1, 0, len(expected_reloc_chunks), 0,
    )
    relocation_offset = loader_offset + loader_header[9]
    assert struct.unpack_from(
        f">{len(expected_reloc_chunks)}H", blob, relocation_offset
    ) == expected_reloc_chunks


def render_include(blob: bytes) -> str:
    lines = [
        "/* GENERATED by tools/gen_video_ndrv.py -- do not edit by hand. */",
    ]
    for offset in range(0, len(blob), 12):
        chunk = blob[offset : offset + 12]
        lines.append(", ".join(f"0x{byte:02x}" for byte in chunk) + ",")
    return "\n".join(lines) + "\n"


def render_abi_header() -> str:
    values = {
        "MAGIC": int.from_bytes(IMPORT_MAGIC, "big"),
        "VERSION": IMPORT_VERSION,
        "IMPORT_COUNT": IMPORT_COUNT,
        "IMPORT_HEADER_OFFSET": IMPORT_HEADER_OFFSET,
        "IO_COMPLETE_OFFSET": IMPORT_OFFSETS["IOCommandIsComplete"],
        "GET_INTERRUPT_FUNCTIONS_OFFSET":
            IMPORT_OFFSETS["GetInterruptFunctions"],
        "INSTALL_INTERRUPT_FUNCTIONS_OFFSET":
            IMPORT_OFFSETS["InstallInterruptFunctions"],
        "QUEUE_SECONDARY_INTERRUPT_HANDLER_OFFSET":
            IMPORT_OFFSETS["QueueSecondaryInterruptHandler"],
        "CURRENT_EXECUTION_LEVEL_OFFSET":
            IMPORT_OFFSETS["CurrentExecutionLevel"],
        "REGISTRY_PROPERTY_GET_SIZE_OFFSET":
            IMPORT_OFFSETS["RegistryPropertyGetSize"],
        "REGISTRY_PROPERTY_GET_OFFSET":
            IMPORT_OFFSETS["RegistryPropertyGet"],
        "VSL_NEW_OFFSET": IMPORT_OFFSETS["VSLNewInterruptService"],
        "VSL_DISPOSE_OFFSET": IMPORT_OFFSETS["VSLDisposeInterruptService"],
        "VSL_DO_OFFSET": IMPORT_OFFSETS["VSLDoInterruptService"],
        "NQD_MISC_OFFSET": IMPORT_OFFSETS["NQDMisc"],
        "REG_ENTRY_OFFSET": REG_ENTRY_OFFSET,
        "SERVICE_ID_OFFSET": SERVICE_ID_OFFSET,
        "VBL_ENABLED_OFFSET": VBL_ENABLED_OFFSET,
        "INTERRUPT_INSTALLED_OFFSET": INTERRUPT_INSTALLED_OFFSET,
        "SOURCE_ENABLED_OFFSET": SOURCE_ENABLED_OFFSET,
        "ISR_TVECTOR_OFFSET": ISR_TVECTOR_OFFSET,
        "SECONDARY_TVECTOR_OFFSET": SECONDARY_TVECTOR_OFFSET,
        "NQD_DRAW_OP_COUNT": NQD_DRAW_OP_COUNT,
        "NQD_DRAW_TVECTORS_OFFSET": NQD_DRAW_TVECTORS_OFFSET,
        "NQD_SYNC_TVECTOR_OFFSET": NQD_SYNC_TVECTOR_OFFSET,
        "DRIVER_IST_OFFSET": DRIVER_IST_OFFSET,
        "BAR1_BASE_OFFSET": BAR1_BASE_OFFSET,
        "OLD_REFCON_OFFSET": OLD_REFCON_OFFSET,
        "OLD_HANDLER_OFFSET": OLD_HANDLER_OFFSET,
        "OLD_ENABLER_OFFSET": OLD_ENABLER_OFFSET,
        "OLD_DISABLER_OFFSET": OLD_DISABLER_OFFSET,
        "SAVED_FUNCTIONS_VALID_OFFSET": SAVED_FUNCTIONS_VALID_OFFSET,
        "OLD_SOURCE_WAS_ENABLED_OFFSET": OLD_SOURCE_WAS_ENABLED_OFFSET,
        "LIFECYCLE_LAST_STATUS_OFFSET": LIFECYCLE_LAST_STATUS_OFFSET,
        "LIFECYCLE_ERRORS_OFFSET": LIFECYCLE_ERRORS_OFFSET,
        "INTERRUPT_INSTALLS_OFFSET": INTERRUPT_INSTALLS_OFFSET,
        "INTERRUPT_RESTORES_OFFSET": INTERRUPT_RESTORES_OFFSET,
        "ISR_CALLS_OFFSET": ISR_CALLS_OFFSET,
        "ISR_HANDLED_OFFSET": ISR_HANDLED_OFFSET,
        "ISR_NOT_HANDLED_OFFSET": ISR_NOT_HANDLED_OFFSET,
        "ISR_RETURNS_OFFSET": ISR_RETURNS_OFFSET,
        "VSL_DO_CALLS_OFFSET": VSL_DO_CALLS_OFFSET,
        "VSL_DO_LAST_STATUS_OFFSET": VSL_DO_LAST_STATUS_OFFSET,
        "VSL_DO_ERRORS_OFFSET": VSL_DO_ERRORS_OFFSET,
        "SECONDARY_PENDING_OFFSET": SECONDARY_PENDING_OFFSET,
        "SECONDARY_DEFERRED_OFFSET": SECONDARY_DEFERRED_OFFSET,
        "SECONDARY_QUEUE_CALLS_OFFSET": SECONDARY_QUEUE_CALLS_OFFSET,
        "SECONDARY_QUEUE_COALESCED_OFFSET":
            SECONDARY_QUEUE_COALESCED_OFFSET,
        "SECONDARY_DEFERRED_COUNT_OFFSET":
            SECONDARY_DEFERRED_COUNT_OFFSET,
        "SECONDARY_QUEUE_LAST_STATUS_OFFSET":
            SECONDARY_QUEUE_LAST_STATUS_OFFSET,
        "SECONDARY_QUEUE_ERRORS_OFFSET": SECONDARY_QUEUE_ERRORS_OFFSET,
        "SECONDARY_CALLS_OFFSET": SECONDARY_CALLS_OFFSET,
        "SECONDARY_RUNNING_OFFSET": SECONDARY_RUNNING_OFFSET,
        "SECONDARY_SKIPS_OFFSET": SECONDARY_SKIPS_OFFSET,
        "OPEN_ARM_PENDING_OFFSET": OPEN_ARM_PENDING_OFFSET,
        "DRIVER_IO_DEPTH_OFFSET": DRIVER_IO_DEPTH_OFFSET,
        "CURRENT_COMMAND_OFFSET": CURRENT_COMMAND_OFFSET,
        "ISR_DURING_DRIVER_IO_OFFSET": ISR_DURING_DRIVER_IO_OFFSET,
        "FIRST_ISR_SEEN_OFFSET": FIRST_ISR_SEEN_OFFSET,
        "FIRST_ISR_DEPTH_OFFSET": FIRST_ISR_DEPTH_OFFSET,
        "FIRST_ISR_COMMAND_OFFSET": FIRST_ISR_COMMAND_OFFSET,
        "PROPERTY_SIZE_OFFSET": PROPERTY_SIZE_OFFSET,
        "OPEN_STAGE_OFFSET": OPEN_STAGE_OFFSET,
        "OPEN_FAILURE_STATUS_OFFSET": OPEN_FAILURE_STATUS_OFFSET,
        "OPEN_STAGE_DRIVER_IST_SIZE": OPEN_STAGE_DRIVER_IST_SIZE,
        "OPEN_STAGE_DRIVER_IST_GET": OPEN_STAGE_DRIVER_IST_GET,
        "OPEN_STAGE_AAPL_ADDRESS_SIZE": OPEN_STAGE_AAPL_ADDRESS_SIZE,
        "OPEN_STAGE_AAPL_ADDRESS_GET": OPEN_STAGE_AAPL_ADDRESS_GET,
        "OPEN_STAGE_ASSIGNED_ADDRESSES_SIZE":
            OPEN_STAGE_ASSIGNED_ADDRESSES_SIZE,
        "OPEN_STAGE_ASSIGNED_ADDRESSES_GET":
            OPEN_STAGE_ASSIGNED_ADDRESSES_GET,
        "OPEN_STAGE_REGISTRY_CONTRACT": OPEN_STAGE_REGISTRY_CONTRACT,
        "OPEN_STAGE_BAR_CONTRACT": OPEN_STAGE_BAR_CONTRACT,
        "OPEN_STAGE_DEVICE_CONTRACT": OPEN_STAGE_DEVICE_CONTRACT,
        "OPEN_STAGE_GET_INTERRUPT_FUNCTIONS":
            OPEN_STAGE_GET_INTERRUPT_FUNCTIONS,
        "OPEN_STAGE_VSL_NEW": OPEN_STAGE_VSL_NEW,
        "OPEN_STAGE_INSTALL_INTERRUPT_FUNCTIONS":
            OPEN_STAGE_INSTALL_INTERRUPT_FUNCTIONS,
        "OPEN_STAGE_COMPLETE": OPEN_STAGE_COMPLETE,
        "OPEN_STAGE_COMPLETE_NO_INTERRUPTS":
            OPEN_STAGE_COMPLETE_NO_INTERRUPTS,
        "NQD_HOOK_INFO_OFFSET": NQD_HOOK_INFO_OFFSET,
        "NQD_PROBE_ARMED_OFFSET": NQD_PROBE_ARMED_OFFSET,
        "NQD_PROBE_STATE_OFFSET": NQD_PROBE_STATE_OFFSET,
        "NQD_PROBE_ACTIVE_OFFSET": NQD_PROBE_ACTIVE_OFFSET,
        "NQD_PROBE_TASK_ATTEMPTS_OFFSET": NQD_PROBE_TASK_ATTEMPTS_OFFSET,
        "NQD_PROBE_NON_TASK_SKIPS_OFFSET": NQD_PROBE_NON_TASK_SKIPS_OFFSET,
        "NQD_PROBE_LAST_EXEC_LEVEL_OFFSET": NQD_PROBE_LAST_EXEC_LEVEL_OFFSET,
        "NQD_PROBE_REG_COMMAND_OFFSET": NQD_PROBE_REG_COMMAND_OFFSET,
        "NQD_PROBE_REG_KIND_OFFSET": NQD_PROBE_REG_KIND_OFFSET,
        "NQD_PROBE_HOOKS_INSTALLED_OFFSET": NQD_PROBE_HOOKS_INSTALLED_OFFSET,
        "NQD_PROBE_DRAW_CALLS_OFFSET": NQD_PROBE_DRAW_CALLS_OFFSET,
        "NQD_PROBE_SYNC_CALLS_OFFSET": NQD_PROBE_SYNC_CALLS_OFFSET,
        "NQD_PROBE_INACTIVE_CALLS_OFFSET": NQD_PROBE_INACTIVE_CALLS_OFFSET,
        "NQD_PROBE_FIRST_PARAMS_OFFSET": NQD_PROBE_FIRST_PARAMS_OFFSET,
        "NQD_PROBE_LAST_PARAMS_OFFSET": NQD_PROBE_LAST_PARAMS_OFFSET,
        "NQD_PROBE_OP_CALLS_OFFSET": NQD_PROBE_OP_CALLS_OFFSET,
        "NQD_RESIDENT_BRIDGE_PTR_OFFSET": NQD_RESIDENT_BRIDGE_PTR_OFFSET,
        "NQD_REG_SYNC_TVECTOR_PTR_OFFSET": NQD_REG_SYNC_TVECTOR_PTR_OFFSET,
        "NQD_REG_DRAW_TVECTOR_PTRS_OFFSET": NQD_REG_DRAW_TVECTOR_PTRS_OFFSET,
        "NQD_DISARM_COUNT_OFFSET": NQD_DISARM_COUNT_OFFSET,
        "NQD_PROBE_STATE_IDLE": NQD_PROBE_STATE_IDLE,
        "NQD_PROBE_STATE_REGISTERING": NQD_PROBE_STATE_REGISTERING,
        "NQD_PROBE_STATE_REGISTERED": NQD_PROBE_STATE_REGISTERED,
        "GAMMA_OFFSET": GAMMA_OFFSET,
        "GAMMA_SIZE": GAMMA_SCRATCH_SIZE,
    }
    lines = [
        "/* GENERATED by tools/gen_video_ndrv.py -- do not edit by hand. */",
        "#ifndef VIDEO_NDRV_ABI_H",
        "#define VIDEO_NDRV_ABI_H",
        "",
    ]
    for name, value in values.items():
        suffix = "u" if name == "MAGIC" else ""
        rendered = f"0x{value:08x}{suffix}" if name == "MAGIC" else str(value)
        lines.append(f"#define NS_VIDEO_NDRV_{name} {rendered}")
    lines += ["", "#endif", ""]
    return "\n".join(lines)


def read_include(path: Path) -> bytes:
    return bytes(
        int(match, 16)
        for match in re.findall(r"0x([0-9a-fA-F]{2})", path.read_text())
    )


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("output", nargs="?", type=Path, default=DEFAULT_OUTPUT)
    parser.add_argument(
        "--abi-output", type=Path, default=DEFAULT_ABI_OUTPUT,
        help="generated C/C++ ABI constants header",
    )
    parser.add_argument(
        "--check",
        action="store_true",
        help="validate the checked-in include and fail if regeneration differs",
    )
    args = parser.parse_args()

    blob = build_blob()
    if args.check:
        checked_in = read_include(args.output)
        validate_blob(checked_in)
        if checked_in != blob:
            print(f"{args.output}: stale; regenerate with {Path(__file__).name}")
            return 1
        expected_abi = render_abi_header()
        if not args.abi_output.exists() or args.abi_output.read_text() != expected_abi:
            print(
                f"{args.abi_output}: stale; regenerate with "
                f"{Path(__file__).name}"
            )
            return 1
        print(
            f"{args.output} + {args.abi_output}: PASS "
            f"({len(blob)} bytes, {IMPORT_COUNT} CFM imports)"
        )
        return 0

    args.output.write_text(render_include(blob))
    args.abi_output.write_text(render_abi_header())
    print(
        f"wrote {args.output} + {args.abi_output} "
        f"({len(blob)} bytes, {IMPORT_COUNT} CFM imports)"
    )
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
