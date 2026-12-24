#!/usr/bin/env python3
"""Validate the exact-v02.27 conservative DR r1-writer inventory.

This tool answers a syntactic question only: which aligned PPC words in the
hashed DR arena can replace GPR r1 without using the old r1 as an input?  A hit
does not identify USP/ISP/MSP, a stack owner, an address realm, or even prove
that the word is reachable code.  Those are deliberately later, live semantic
joins.  Keeping this scan conservative prevents a hand-picked list of familiar
bank-switch sites from masquerading as a complete transition stream (#1092).

With no arguments, validate the checked-in evidence fixture.  With paired
``--raw-artifact`` and ``--post-plan-artifact`` arguments, hash both retained
images, rescan the post-PatchROM arena, and prove each row's source phase
against the raw bytes instead of conflating the two images.
"""

import argparse
import hashlib
import json
from pathlib import Path
import sys


HERE = Path(__file__).resolve().parents[1]
DEFAULT_FIXTURE = HERE / "nk-dr-seams" / "v1" / "v02.27-r1-writers.json"
DEFAULT_SEAM_MANIFEST = HERE / "nk-dr-seams" / "v1" / "v02.27.json"

ARTIFACT_SIZE = 4 * 1024 * 1024
RAW_ARTIFACT_MD5 = "7b1378be15d99ac1a15ab2fc22bcc56f"
RAW_ARTIFACT_SHA256 = "0bc7a4a443a4780c4e9f13561301d881770e036684a8bb55dfdc1cd7546d59d8"
POST_PLAN_ARTIFACT_MD5 = "d1a267a91993bf2c27fac1ca91ad5974"
POST_PLAN_ARTIFACT_SHA256 = "d0093cd46c0bc5ec8cee62fb84fbfd4ef15e649d3b62fe03ea2be74cd58fcf13"
DECODED_START = 0x00360000
DECODED_END = 0x00370000
RELOCATED_START = 0x68060000
RAW_SLICE_SHA256 = "700c51c229965276858b307e5d9528907a0e4f497a608d79641e5ba958987b56"
POST_PLAN_SLICE_SHA256 = "3fa18a2846b0fd6fe0fd2188ee5966ed3dc0624751a20bc0baa6f14de308db8f"
RAW_CANDIDATE_COUNT = 43
RAW_CANDIDATE_TUPLES_SHA256 = "5c6e4b4c5f237d5380ce30d2215de76b7e49bf579028ed5109d3938abb74a368"
RAW_COMPANION_COUNT = 19
RAW_COMPANION_TUPLES_SHA256 = "1524294c231e11e4119119a0d5698e081a854321b9761315e26a0874ef31016a"
CANDIDATE_COUNT = 53
CANDIDATE_TUPLES_SHA256 = "b1fd6fd33eb4849d3980d9857e3b1fe9d1a38bf4d25384f2d5061d21a176e462"
COMPANION_COUNT = 24
COMPANION_TUPLES_SHA256 = "879edb13707fb971073204c3660ad75de96bbd7971cac79950e132c00e6c1384"
RAW_DEPENDENT_COUNT = 88
RAW_DEPENDENT_TUPLES_SHA256 = "413ee5297a6f73729e6aa281295a753cb083e9dc6336af918010fd57f9da8edb"
DEPENDENT_COUNT = 93
DEPENDENT_TUPLES_SHA256 = "f5d36b3ee7bd05c7b966c49ac96c0ef32edf47745c0dce54edefe7863d0fc409"
EVIDENCE_RECORDS_SHA256 = "a3f30b7dd55062ff64193f5abafe1804b230a3c16b3983887eda0629135b8e4e"

DISPOSITION_SEMANTIC = "semantic-event"
DISPOSITION_REJECT = "explicit-reject"
DISPOSITION_CONDITIONAL = "conditional-event"
ALLOWED_DISPOSITIONS = {
    DISPOSITION_SEMANTIC, DISPOSITION_REJECT, DISPOSITION_CONDITIONAL,
}

SOURCE_RAW = "raw-decoded-rom"
SOURCE_POST_PLAN = "post-plan-only"
ALLOWED_SOURCE_PHASES = {SOURCE_RAW, SOURCE_POST_PLAN}

SEMANTIC_R1_EVENTS = {
    0x680688c0: (
        "activation-stack-replacement",
        "The exact activation sequence replaces r1 between its versioned saved-target read and first-fetch seams.",
    ),
    0x6806c4c0: (
        "generic-bank-load",
        "The exact generic selector sequence loads r1 from the r31 bank cell indexed by r7.",
    ),
    0x6806d2a4: (
        "fixed-bank-load-isp",
        "The exact fixed fast path loads r1 from the decoded ISP slot at r31+0x4c.",
    ),
    0x6806d7b4: (
        "exception-bank-load-isp",
        "The existing versioned exception event loads r1 from the decoded ISP slot at r31+0x4c.",
    ),
    0x6806d7c4: (
        "exception-bank-load-msp",
        "The conditional exception path loads r1 from the decoded MSP slot at r31+0x50.",
    ),
}

SEMANTIC_COMPANION_EVENTS = {
    0x6806c4b8: (
        "generic-bank-save",
        "The exact generic selector sequence stores r1 to the r31 bank cell indexed by r6.",
    ),
    0x6806d29c: (
        "fixed-bank-save-msp",
        "The exact fixed fast path stores r1 to the decoded MSP slot at r31+0x50.",
    ),
    0x6806d7b0: (
        "exception-bank-save-usp",
        "The existing versioned exception event stores r1 to the decoded USP slot at r31+0x48.",
    ),
    0x6806c6f4: (
        "move-usp-bank-write",
        "Writes the opcode-named r4 value to the exact USP cell at r31+0x48.",
    ),
}

SEMANTIC_CLAIM_LIMIT = (
    "Authenticates only this exact evidence event and its named operands; it "
    "proves no completion, current bank owner, address realm, epoch, or typed stack authority."
)
REJECT_CLAIM_LIMIT = (
    "No semantic transition or ownership claim is admitted; an observer may "
    "only count this exact conservative candidate and must fail closed."
)
SUPPLEMENTARY_SEMANTIC_CLAIM_LIMIT = (
    "Authenticates only this exact adapter's static operand role. It does not "
    "prove reachability, sequential completion, selector value, bank owner, realm, or epoch."
)
SUPPLEMENTARY_REJECT_CLAIM_LIMIT = (
    "Static bytes are retained for completeness, but no live stack/context "
    "transition is admitted; execution must remain explicit-reject evidence."
)
SUPPLEMENTARY_CONDITIONAL_CLAIM_LIMIT = (
    "Only live r6=0x54 plus the exact sequential pair proves a VBR "
    "non-transition; all other selectors reject, and no written-value "
    "correctness, context, owner, realm, epoch, or typed stack authority is admitted."
)
RESET_CONDITIONAL_CLAIM_LIMIT = (
    "Only the exact cold-reset sequence through first handler dispatch admits "
    "the SSP/PC loads; no numeric value, realm, owner, returnability, epoch, or "
    "typed stack authority is established by an individual row."
)


def _supplementary(adapter_id, pc, opcode, operands, successor_opcode,
                   disposition, semantic_role, reason,
                   source_phase=SOURCE_RAW):
    return {
        "id": adapter_id,
        "pc": pc,
        "opcode": opcode,
        "operands": operands,
        "successor_opcode": successor_opcode,
        "disposition": disposition,
        "semantic_role": semantic_role,
        "source_phase": source_phase,
        "reason": reason,
    }


# This is a static adapter catalogue, not a control-flow proof. In particular,
# a successor tuple is only the next word in the exact image; the runtime
# observer must cancel a staged operation on every non-sequential exit before
# treating a later hit as completion.
SUPPLEMENTARY_SPECS = (
    _supplementary(
        "generic-selector.sr-copy", 0x6806c414, 0x7c862378, (4,), 0x53264426,
        DISPOSITION_SEMANTIC, "generic-selector-source-old-sr",
        "Copies the pre-update 68k SR from r4 into selector scratch r6."),
    _supplementary(
        "generic-selector.old-mode", 0x6806c418, 0x53264426, (6, 25), 0x7f843040,
        DISPOSITION_SEMANTIC, "generic-selector-source-old-mode",
        "Combines the saved SR bits with r25 before the outgoing bank lookup."),
    _supplementary(
        "generic-selector.new-mode", 0x6806c498, 0x5327e7be, (7, 25), 0x5099c636,
        DISPOSITION_SEMANTIC, "generic-selector-source-new-mode",
        "Selects the incoming mode-table index before the generic bank load."),
    _supplementary(
        "generic-selector.successor", 0x6806c4c4, 0x4c9a0020, (), 0x4d6b5842,
        DISPOSITION_SEMANTIC, "generic-bank-successor-candidate",
        "This is the exact word after the generic load; it is not completion without a live staged predecessor."),
    _supplementary(
        "move-usp.write", 0x6806c6f4, 0x909f0048, (4, 31), 0x4ca80020,
        DISPOSITION_SEMANTIC, "move-usp-bank-write",
        "Writes the opcode-named r4 value to the exact USP cell at r31+0x48."),
    _supplementary(
        "move-usp.write-successor", 0x6806c6f8, 0x4ca80020, (), 0x48000a18,
        DISPOSITION_SEMANTIC, "move-usp-write-successor-candidate",
        "This is the exact sequential word after the USP write, not a standalone completion proof."),
    _supplementary(
        "move-usp.read", 0x6806c70c, 0x809f0048, (31,), 0x4e800420,
        DISPOSITION_SEMANTIC, "move-usp-bank-read",
        "Reads the exact USP cell at r31+0x48 into r4; destination prestate is not a source operand."),
    _supplementary(
        "move-usp.read-successor", 0x6806c710, 0x4e800420, (), 0x57640578,
        DISPOSITION_SEMANTIC, "move-usp-read-successor-candidate",
        "This is the exact sequential word after the USP read, not a standalone completion proof."),
    _supplementary(
        "movec.indexed-read", 0x6806c78c, 0x7cff302e, (31, 6), 0xaf780002,
        DISPOSITION_REJECT, "reject.movec-indexed-read-unjoined",
        "The indexed read can address bank or non-bank control cells; live r6 is not authenticated here."),
    _supplementary(
        "movec.indexed-read-successor", 0x6806c790, 0xaf780002, (24,), 0x4d9e0420,
        DISPOSITION_REJECT, "reject.movec-read-successor-unjoined",
        "The next word cannot complete an indexed bank read without a live pending predecessor and selector."),
    _supplementary(
        "movec.to-a7-0", 0x6806c7e4, 0x7ce13b78, (7,), 0x4800002c,
        DISPOSITION_REJECT, "reject.movec-to-a7-path-unjoined",
        "The decoded MOVEC path copies r7 to A7/r1, but its selected control-register entry and completed transition are not joined."),
    _supplementary(
        "movec.to-a7-1", 0x6806c7f0, 0x7ce13b78, (7,), 0x48000020,
        DISPOSITION_REJECT, "reject.movec-to-a7-path-unjoined",
        "The decoded MOVEC path copies r7 to A7/r1, but its selected control-register entry and completed transition are not joined."),
    _supplementary(
        "movec.indexed-write", 0x6806c81c, 0x7cff312e, (7, 31, 6), 0x4ca80020,
        DISPOSITION_CONDITIONAL, "conditional.movec-vbr-indexed-write",
        "The exact indexed MOVEC write is non-stack only when live r6 selects the VBR cell at 0x54 and the exact successor completes."),
    _supplementary(
        "movec.indexed-write-successor", 0x6806c820, 0x4ca80020, (), 0x480008f0,
        DISPOSITION_CONDITIONAL, "conditional.movec-vbr-write-successor",
        "The exact successor completes a non-stack MOVEC only when immediately joined to an indexed-write predecessor whose live r6 is 0x54."),
    _supplementary(
        "movec.from-a7-0", 0x6806c82c, 0x7c270b78, (1,), 0x4e800020,
        DISPOSITION_REJECT, "reject.movec-from-a7-path-unjoined",
        "One decoded MOVEC path copies A7/r1 into r7, but its selected control-register entry is not joined."),
    _supplementary(
        "movec.from-a7-1", 0x6806c838, 0x7c270b78, (1,), 0x4e800020,
        DISPOSITION_REJECT, "reject.movec-from-a7-path-unjoined",
        "One decoded MOVEC path copies A7/r1 into r7, but its selected control-register entry is not joined."),
    _supplementary(
        "context.save-r1", 0x6806e190, 0x9023010c, (1, 3), 0x98030000,
        DISPOSITION_SEMANTIC, "context.save-r1-keyed-typed",
        "The exact store and successor atomically snapshot the already typed current-bank ledger under the r3 ContextBlock key."),
    _supplementary(
        "context.restore-r1", 0x6806e1a0, 0x8023010c, (3,), 0x807f0710,
        DISPOSITION_SEMANTIC, "context.restore-r1-keyed-typed",
        "The exact load and successor restore only the latest typed ledger previously committed for the same r3 ContextBlock key and matching numeric r1 guard."),
    _supplementary(
        "native-exit.save-dr-r1", 0x6806e86c, 0x903f003c, (1, 31), 0x3b18fffe,
        DISPOSITION_REJECT, "reject.native-exit-save-unjoined",
        "The DR-context save is decoded, but no authenticated cross-world transition lifetime exists."),
    _supplementary(
        "native-exit.load-native-r1", 0x6806e898, 0x803f007c, (31,), 0xb9610000,
        DISPOSITION_REJECT, "reject.native-exit-load-unjoined",
        "The native-context load is decoded, but no authenticated cross-world transition lifetime exists."),
    _supplementary(
        "reset.zero-vector-base", 0x6806e9b0, 0x3b000000, (), 0x80380000,
        DISPOSITION_CONDITIONAL, "conditional.reset-sequence-anchor",
        "The reset grammar begins by selecting absolute low memory; this anchor has no standalone context meaning."),
    _supplementary(
        "reset.load-ssp", 0x6806e9b4, 0x80380000, (24,), 0x83180004,
        DISPOSITION_CONDITIONAL, "conditional.reset-stack-seed",
        "The reset SSP load becomes semantic only after the exact cold-reset grammar reaches first handler dispatch."),
    _supplementary(
        "reset.load-pc", 0x6806e9b8, 0x83180004, (24,), 0x3b800000,
        DISPOSITION_CONDITIONAL, "conditional.reset-target-seed",
        "The reset PC load becomes semantic only after the exact cold-reset grammar reaches first handler dispatch."),
    *tuple(
        _supplementary(adapter_id, pc, opcode, operands, successor,
                       DISPOSITION_CONDITIONAL, "conditional.reset-sequence-anchor",
                       "This exact cold-reset instruction is an ordering anchor only; no standalone context claim is admitted.")
        for adapter_id, pc, opcode, operands, successor in (
            ("reset.clear-r28", 0x6806e9bc, 0x3b800000, (), 0x939f0054),
            ("reset.clear-vbr", 0x6806e9c0, 0x939f0054, (28, 31), 0x3b200027),
            ("reset.seed-sr", 0x6806e9c4, 0x3b200027, (), 0x4d6b5a42),
            ("reset.seed-supervisor", 0x6806e9c8, 0x4d6b5a42, (), 0x3b400000),
            ("reset.clear-r26", 0x6806e9cc, 0x3b400000, (), 0x7c080120),
            ("reset.restore-cr0", 0x6806e9d0, 0x7c080120, (0,), 0x7c0103a6),
            ("reset.restore-xer", 0x6806e9d4, 0x7c0103a6, (0,), 0xab780000),
            ("reset.first-fetch", 0x6806e9d8, 0xab780000, (24,), 0x537d1b78),
            ("reset.select-handler", 0x6806e9dc, 0x537d1b78, (27, 29), 0x7fa903a6),
            ("reset.arm-handler", 0x6806e9e0, 0x7fa903a6, (29,), 0xaf780002),
            ("reset.prefetch", 0x6806e9e4, 0xaf780002, (24,), 0x4e800420),
        )
    ),
    *tuple(
        _supplementary(
            "patched-veneer.%x" % base, base, 0x7c2903a6, (1,), 0x80202818,
            DISPOSITION_REJECT, "reject.post-plan-veneer-entry",
            "PatchROM installs this mtctr-r1 veneer; it is absent from raw v02.27 and has no stack/context lifetime.",
            SOURCE_POST_PLAN)
        for base in (0x6806f900, 0x6806fa00, 0x6806fb00,
                     0x6806fc00, 0x6806fd00)
    ),
)

SUPPLEMENTARY_TABLE_SPECS = (
    {
        "id": "generic-stack-selector",
        "pc": 0x6806c510,
        "bytes": "48484c50",
        "sha256": "a0addb1341899bf56639533b3b7a93b72bb60145c6c0b8d10a6d529797667a90",
        "disposition": DISPOSITION_SEMANTIC,
        "semantic_role": "generic-stack-selector-bytes",
        "source_phase": SOURCE_RAW,
        "reason": "The exact four-byte selector maps two user indices to 0x48, supervisor to 0x4c, and master to 0x50.",
        "claim_limit": "Authenticates exact static selector bytes only; live SR indexing and bank ownership require a staged runtime join.",
    },
    {
        "id": "movec-control-index",
        "pc": 0x6806c7b0,
        "bytes": "585c600000000000485464504c000000",
        "sha256": "34997423b6a69273382ff323f0a19a28ce95cf1923e52799031fb90a2e6205a0",
        "disposition": DISPOSITION_REJECT,
        "semantic_role": "reject.movec-control-index-unjoined",
        "source_phase": SOURCE_RAW,
        "reason": "The exact MOVEC index table includes bank and non-bank control offsets; bytes alone cannot classify a bank transition.",
        "claim_limit": "Authenticates only the exact 16 static table bytes; c7c0+ is distinct data, and no selected entry, control-register meaning, bank owner, or completion is admitted.",
    },
)


class InventoryError(ValueError):
    pass


def _strict_pairs(pairs):
    result = {}
    for key, value in pairs:
        if key in result:
            raise InventoryError("duplicate JSON key: %s" % key)
        result[key] = value
    return result


def load_json_strict(path):
    try:
        return json.loads(Path(path).read_text(encoding="utf-8"),
                          object_pairs_hook=_strict_pairs)
    except (OSError, json.JSONDecodeError) as exc:
        raise InventoryError("cannot read %s: %s" % (path, exc)) from exc


def _exact_keys(value, keys, where):
    if not isinstance(value, dict):
        raise InventoryError("%s: expected object" % where)
    expected = set(keys)
    actual = set(value)
    if actual != expected:
        raise InventoryError("%s: missing=%s unknown=%s" % (
            where, sorted(expected - actual), sorted(actual - expected)))


def _hex32(value, where):
    if (not isinstance(value, str) or len(value) != 10 or
            not value.startswith("0x")):
        raise InventoryError("%s: expected canonical 0xXXXXXXXX" % where)
    try:
        parsed = int(value[2:], 16)
    except ValueError as exc:
        raise InventoryError("%s: invalid hex" % where) from exc
    if value != "0x%08x" % parsed:
        raise InventoryError("%s: non-canonical hex" % where)
    return parsed


def _hash(value, length, where):
    if (not isinstance(value, str) or len(value) != length or
            any(c not in "0123456789abcdef" for c in value)):
        raise InventoryError("%s: expected lowercase hash" % where)


def _register_range_contains(start, count, wanted):
    """PPC string loads wrap through r31 to r0."""
    return any(((start + index) & 31) == wanted for index in range(count))


# Primary-31 X/XO instructions whose first GPR field is the destination and
# whose address/arithmetic inputs are RA and, where listed, RB.  The inventory
# is deliberately architecture-shaped rather than disassembler-text-shaped:
# aliases such as ``mr`` remain the underlying ``or`` encoding, and ``mtctr
# r1`` cannot be mistaken for an r1 write merely because r1 prints first.
_XO_OE_RT_RA_RB = {
    8: "subfc", 10: "addc", 40: "subf", 136: "subfe", 138: "adde",
    235: "mullw", 266: "add", 459: "divwu", 491: "divw",
}
_XO_OE_RT_RA = {
    104: "neg", 200: "subfze", 202: "addze", 232: "subfme",
    234: "addme",
}
_XO_RT_RA_RB = {
    11: "mulhwu", 20: "lwarx", 23: "lwzx", 55: "lwzux",
    75: "mulhw", 87: "lbzx", 119: "lbzux", 279: "lhzx",
    310: "eciwx", 311: "lhzux", 343: "lhax", 375: "lhaux",
    534: "lwbrx", 790: "lhbrx",
}
_XO_RA_RS_RB = {
    24: "slw", 28: "and", 60: "andc", 124: "nor", 284: "eqv",
    316: "xor", 412: "orc", 444: "or", 476: "nand", 536: "srw",
    792: "sraw",
}
_XO_RA_RS = {
    26: "cntlzw", 824: "srawi", 922: "extsh", 954: "extsb",
}
_XO_RT_NO_GPR_SOURCE = {
    19: "mfcr", 83: "mfmsr", 339: "mfspr", 371: "mftb", 595: "mfsr",
}

_XO_STORE_RS_RA_RB = {
    150: "stwcx.", 151: "stwx", 183: "stwux", 215: "stbx", 247: "stbux",
    407: "sthx", 439: "sthux", 662: "stwbrx", 918: "sthbrx",
}

_D_UPDATE_LOADS = {
    33: "lwzu", 35: "lbzu", 41: "lhzu", 43: "lhau",
}
_D_UPDATE_STORES = {
    37: "stwu", 39: "stbu", 45: "sthu",
}
_D_FP_UPDATE = {
    49: "lfsu", 51: "lfdu", 53: "stfsu", 55: "stfdu",
}
_XO_UPDATE_LOADS = {
    55: "lwzux", 119: "lbzux", 311: "lhzux", 375: "lhaux",
}
_XO_UPDATE_STORES = {
    183: "stwux", 247: "stbux", 439: "sthux",
}
_XO_FP_UPDATE = {
    567: "lfsux", 631: "lfdux", 695: "stfsux", 759: "stfdux",
}


def _oe_form(xo, table):
    """Decode an XO-form family without folding OE into the XO number.

    Bit 21 is OE for these arithmetic families, and therefore appears as bit
    9 of the ten-bit field extracted from bits 21..30. X-form opcodes still use
    the full ten bits and are deliberately handled by separate tables.
    """
    base = xo & 0x1ff
    if base not in table:
        return None
    return table[base] + ("o" if xo & 0x200 else "")


def classify_word(word):
    """Return a conservative syntactic r1-replacement record, or ``None``.

    "Replacement" is narrower than "writes r1": ordinary stack-relative
    arithmetic and update addressing consume old r1 and therefore stay outside
    this inventory.  This does not make them semantically safe; it makes the
    scope testable and corresponds to #1092's requested non-stack-relative
    census.
    """
    if type(word) is not int or word < 0 or word > 0xffffffff:
        raise InventoryError("word must be an unsigned 32-bit integer")

    primary = (word >> 26) & 0x3f
    rt_rs = (word >> 21) & 31
    ra = (word >> 16) & 31
    rb_nb = (word >> 11) & 31

    # D-form arithmetic.  RT is written; RA is the sole GPR input (RA=0 is the
    # architectural zero source for addi/addis).
    d_arith = {
        7: "mulli", 8: "subfic", 12: "addic", 13: "addic.",
        14: "addi", 15: "addis",
    }
    if primary in d_arith and rt_rs == 1 and ra != 1:
        return {"encoding": d_arith[primary], "write_shape": "direct-gpr"}

    # Logical-immediate/M-form instructions write RA from RS.  rlwimi is
    # omitted because it also consumes old RA by definition.
    logical = {
        21: "rlwinm", 23: "rlwnm", 24: "ori", 25: "oris",
        26: "xori", 27: "xoris", 28: "andi.", 29: "andis.",
    }
    if primary in logical and ra == 1 and rt_rs != 1:
        if primary == 23 and rb_nb == 1:
            return None
        return {"encoding": logical[primary], "write_shape": "direct-gpr"}

    # Integer D-form loads.  An r1 base consumes old r1, so it is outside the
    # non-stack-relative population even when the loaded destination is r1.
    loads = {
        32: "lwz", 33: "lwzu", 34: "lbz", 35: "lbzu",
        40: "lhz", 41: "lhzu", 42: "lha", 43: "lhau",
    }
    if primary in loads and rt_rs == 1 and ra != 1:
        return {"encoding": loads[primary], "write_shape": "memory-load"}

    # lmw writes RT..r31.  Only RT=r0/r1 can include r1; the base must again be
    # independent of old r1.
    if primary == 46 and rt_rs <= 1 and ra != 1:
        return {"encoding": "lmw", "write_shape": "multiple-load"}

    if primary != 31:
        return None

    xo = (word >> 1) & 0x3ff
    oe_name = _oe_form(xo, _XO_OE_RT_RA_RB)
    if oe_name is not None and rt_rs == 1 and ra != 1 and rb_nb != 1:
        return {"encoding": oe_name, "write_shape": "direct-gpr"}
    oe_name = _oe_form(xo, _XO_OE_RT_RA)
    if oe_name is not None and rt_rs == 1 and ra != 1:
        return {"encoding": oe_name, "write_shape": "direct-gpr"}
    if xo in _XO_RT_RA_RB and rt_rs == 1 and ra != 1 and rb_nb != 1:
        return {"encoding": _XO_RT_RA_RB[xo], "write_shape":
                "memory-load" if xo in {20, 23, 55, 87, 119, 279, 310, 311,
                                        343, 375, 534, 790} else "direct-gpr"}
    if xo in _XO_RA_RS_RB and ra == 1 and rt_rs != 1 and rb_nb != 1:
        return {"encoding": _XO_RA_RS_RB[xo], "write_shape": "direct-gpr"}
    if xo in _XO_RA_RS and ra == 1 and rt_rs != 1:
        return {"encoding": _XO_RA_RS[xo], "write_shape": "direct-gpr"}
    if xo in _XO_RT_NO_GPR_SOURCE and rt_rs == 1:
        return {"encoding": _XO_RT_NO_GPR_SOURCE[xo], "write_shape": "direct-gpr"}
    # mfsrin reads RB while writing RT.
    if xo == 659 and rt_rs == 1 and rb_nb != 1:
        return {"encoding": "mfsrin", "write_shape": "direct-gpr"}
    # lswi writes ceil(NB/4) GPRs, wrapping at r31; NB=0 means 32 bytes.
    if xo == 597 and ra != 1:
        byte_count = rb_nb if rb_nb else 32
        if _register_range_contains(rt_rs, (byte_count + 3) // 4, 1):
            return {"encoding": "lswi", "write_shape": "string-load"}
    # lswx obtains a runtime byte count from XER and can cover r1 from any RT.
    # Treat every old-r1-independent instance as a candidate rather than
    # pretending a static scan knows XER.
    if xo == 533 and ra != 1 and rb_nb != 1:
        return {"encoding": "lswx", "write_shape": "string-load-dynamic"}
    return None


def classify_dependent_word(word):
    """Return an r1 write which consumes the pre-instruction r1, or ``None``.

    This population is deliberately disjoint from :func:`classify_word`.
    It includes ordinary same-bank arithmetic and every update-addressing form
    whose RA is r1.  Loads and string/multiple operations remain conservative:
    syntactic inclusion says only that executing the word *can* replace r1,
    never that the aligned word is reachable code or changes stack ownership.
    """
    if type(word) is not int or word < 0 or word > 0xffffffff:
        raise InventoryError("word must be an unsigned 32-bit integer")

    primary = (word >> 26) & 0x3f
    rt_rs = (word >> 21) & 31
    ra = (word >> 16) & 31
    rb_nb = (word >> 11) & 31

    d_arith = {
        7: "mulli", 8: "subfic", 12: "addic", 13: "addic.",
        14: "addi", 15: "addis",
    }
    if primary in d_arith and rt_rs == 1 and ra == 1:
        return {"encoding": d_arith[primary],
                "write_shape": "old-r1-arithmetic"}

    # M-form logical instructions write RA. rlwimi also consumes the old RA,
    # while the other forms are dependent only when their RS/RB source is r1.
    logical = {
        21: "rlwinm", 23: "rlwnm", 24: "ori", 25: "oris",
        26: "xori", 27: "xoris", 28: "andi.", 29: "andis.",
    }
    if primary in logical and ra == 1 and (
            rt_rs == 1 or (primary == 23 and rb_nb == 1)):
        return {"encoding": logical[primary],
                "write_shape": "old-r1-logical"}
    if primary == 20 and ra == 1:  # rlwimi always reads its destination.
        return {"encoding": "rlwimi", "write_shape": "old-r1-logical"}

    loads = {
        32: "lwz", 33: "lwzu", 34: "lbz", 35: "lbzu",
        40: "lhz", 41: "lhzu", 42: "lha", 43: "lhau",
    }
    if primary in loads:
        # A base-r1 load into r1 consumes then replaces r1. Every update load
        # with RA=r1 also replaces the address register, regardless of RT.
        if ra == 1 and (rt_rs == 1 or primary in _D_UPDATE_LOADS):
            return {"encoding": loads[primary],
                    "write_shape": ("update-address-r1" if
                                    primary in _D_UPDATE_LOADS else
                                    "old-r1-memory-load")}

    if primary in _D_UPDATE_STORES and ra == 1:
        return {"encoding": _D_UPDATE_STORES[primary],
                "write_shape": "update-address-r1"}
    if primary in _D_FP_UPDATE and ra == 1:
        return {"encoding": _D_FP_UPDATE[primary],
                "write_shape": "update-address-r1"}
    if primary == 46 and rt_rs <= 1 and ra == 1:
        return {"encoding": "lmw", "write_shape": "old-r1-multiple-load"}

    if primary != 31:
        return None

    xo = (word >> 1) & 0x3ff
    oe_name = _oe_form(xo, _XO_OE_RT_RA_RB)
    if oe_name is not None and rt_rs == 1 and (ra == 1 or rb_nb == 1):
        return {"encoding": oe_name, "write_shape": "old-r1-arithmetic"}
    oe_name = _oe_form(xo, _XO_OE_RT_RA)
    if oe_name is not None and rt_rs == 1 and ra == 1:
        return {"encoding": oe_name, "write_shape": "old-r1-arithmetic"}
    if xo in _XO_RT_RA_RB and rt_rs == 1 and (ra == 1 or rb_nb == 1):
        return {"encoding": _XO_RT_RA_RB[xo],
                "write_shape": ("old-r1-memory-load" if xo in {
                    20, 23, 55, 87, 119, 279, 310, 311, 343, 375, 534, 790
                } else "old-r1-arithmetic")}
    if xo in _XO_RA_RS_RB and ra == 1 and (rt_rs == 1 or rb_nb == 1):
        return {"encoding": _XO_RA_RS_RB[xo],
                "write_shape": "old-r1-logical"}
    if xo in _XO_RA_RS and ra == 1 and rt_rs == 1:
        return {"encoding": _XO_RA_RS[xo],
                "write_shape": "old-r1-logical"}
    if xo in _XO_UPDATE_LOADS and ra == 1:
        return {"encoding": _XO_UPDATE_LOADS[xo],
                "write_shape": "update-address-r1"}
    if xo in _XO_UPDATE_STORES and ra == 1:
        return {"encoding": _XO_UPDATE_STORES[xo],
                "write_shape": "update-address-r1"}
    if xo in _XO_FP_UPDATE and ra == 1:
        return {"encoding": _XO_FP_UPDATE[xo],
                "write_shape": "update-address-r1"}
    if xo == 597:
        byte_count = rb_nb if rb_nb else 32
        if (ra == 1 and
                _register_range_contains(rt_rs, (byte_count + 3) // 4, 1)):
            return {"encoding": "lswi",
                    "write_shape": "old-r1-string-load"}
    if xo == 533 and (ra == 1 or rb_nb == 1):
        return {"encoding": "lswx",
                "write_shape": "old-r1-string-load-dynamic"}
    return None


def dependent_source_gprs(word, classification):
    """Return named GPR inputs for a dependent/update r1 writer."""
    primary = (word >> 26) & 0x3f
    rt_rs = (word >> 21) & 31
    ra = (word >> 16) & 31
    rb_nb = (word >> 11) & 31
    values = []

    def add(reg):
        if reg not in values:
            values.append(reg)

    if primary in {7, 8, 12, 13, 14, 15}:
        add(ra)
    elif primary in {20, 21, 24, 25, 26, 27, 28, 29}:
        add(rt_rs)
        if primary == 20:
            add(ra)
    elif primary == 23:
        add(rt_rs)
        add(rb_nb)
    elif primary in set(_D_UPDATE_LOADS) | set(_D_UPDATE_STORES) | set(_D_FP_UPDATE):
        if primary in _D_UPDATE_STORES:
            add(rt_rs)
        add(ra)
    elif primary in {32, 34, 40, 42, 46}:
        add(ra)
    elif primary == 31:
        xo = (word >> 1) & 0x3ff
        if _oe_form(xo, _XO_OE_RT_RA_RB) is not None:
            add(ra); add(rb_nb)
        elif _oe_form(xo, _XO_OE_RT_RA) is not None:
            add(ra)
        elif xo in _XO_RT_RA_RB:
            add(ra); add(rb_nb)
        elif xo in _XO_RA_RS_RB:
            add(rt_rs); add(rb_nb)
        elif xo in _XO_RA_RS:
            add(rt_rs)
        elif xo in _XO_UPDATE_STORES:
            add(rt_rs); add(ra); add(rb_nb)
        elif xo in _XO_UPDATE_LOADS | _XO_FP_UPDATE:
            add(ra); add(rb_nb)
        elif xo in {533, 597}:
            add(ra)
            if xo == 533:
                add(rb_nb)
        else:
            raise InventoryError("no dependent operand rule for %s" %
                                 classification["encoding"])
    if len(values) > 3:
        raise InventoryError("dependent candidate names more than three GPR inputs")
    return values


def source_gprs(word, classification):
    """Return unique GPR inputs named by the candidate encoding.

    Destination r1 is intentionally absent.  A zero RA in an ``*_or_0``
    address/addi form denotes architectural zero, not sampled r0.  XER is not a
    GPR and therefore cannot be smuggled into the observer operand list.
    """
    primary = (word >> 26) & 0x3f
    rt_rs = (word >> 21) & 31
    ra = (word >> 16) & 31
    rb_nb = (word >> 11) & 31
    encoding = classification["encoding"]
    values = []

    def add(reg):
        if reg not in values:
            values.append(reg)

    if primary in {7, 8, 12, 13}:
        add(ra)
    elif primary in {14, 15}:
        if ra != 0:
            add(ra)
    elif primary in {21, 24, 25, 26, 27, 28, 29}:
        add(rt_rs)
    elif primary == 23:
        add(rt_rs)
        add(rb_nb)
    elif primary in {32, 34, 40, 42, 46}:
        if ra != 0:
            add(ra)
    elif primary in {33, 35, 41, 43}:
        add(ra)
    elif primary == 31:
        xo = (word >> 1) & 0x3ff
        if _oe_form(xo, _XO_OE_RT_RA_RB) is not None:
            add(ra)
            add(rb_nb)
        elif _oe_form(xo, _XO_OE_RT_RA) is not None:
            add(ra)
        elif xo in _XO_RT_RA_RB:
            if xo in {20, 23, 87, 279, 310, 343, 534, 790} and ra == 0:
                pass
            else:
                add(ra)
            add(rb_nb)
        elif xo in _XO_RA_RS_RB:
            add(rt_rs)
            add(rb_nb)
        elif xo in _XO_RA_RS:
            add(rt_rs)
        elif xo == 659:
            add(rb_nb)
        elif xo == 597:
            if ra != 0:
                add(ra)
        elif xo == 533:
            if ra != 0:
                add(ra)
            add(rb_nb)
        elif xo in _XO_RT_NO_GPR_SOURCE:
            pass
        else:
            raise InventoryError("no operand rule for %s" % encoding)
    if len(values) > 3:
        raise InventoryError("candidate names more than three GPR inputs")
    return values


def classify_companion_word(word):
    """Return a conservative r1-to-cell store record, or ``None``.

    These stores do not redefine r1.  They are a separate companion census so
    a generic SAVE half cannot disappear merely because the primary inventory
    is correctly limited to r1 writers.
    """
    if type(word) is not int or word < 0 or word > 0xffffffff:
        raise InventoryError("word must be an unsigned 32-bit integer")
    primary = (word >> 26) & 0x3f
    rs = (word >> 21) & 31
    ra = (word >> 16) & 31
    rb_nb = (word >> 11) & 31
    d_stores = {
        36: "stw", 37: "stwu", 38: "stb", 39: "stbu",
        44: "sth", 45: "sthu",
    }
    if primary in d_stores and rs == 1 and ra != 1:
        return {"encoding": d_stores[primary],
                "write_shape": "direct-r1-store"}
    # stmw stores RS..r31.  Only RS=r0/r1 can include r1.
    if primary == 47 and rs <= 1 and ra != 1:
        return {"encoding": "stmw", "write_shape": "multiple-r1-store"}
    if primary != 31:
        return None
    xo = (word >> 1) & 0x3ff
    if xo in _XO_STORE_RS_RA_RB and rs == 1 and ra != 1 and rb_nb != 1:
        return {"encoding": _XO_STORE_RS_RA_RB[xo],
                "write_shape": "direct-r1-store"}
    # stswi/stswx mirror their load forms: source registers can wrap through
    # r1 even when RS itself is not r1.
    if xo == 725 and ra != 1:
        byte_count = rb_nb if rb_nb else 32
        if _register_range_contains(rs, (byte_count + 3) // 4, 1):
            return {"encoding": "stswi", "write_shape": "string-r1-store"}
    if xo == 661 and ra != 1 and rb_nb != 1:
        return {"encoding": "stswx", "write_shape": "string-r1-store-dynamic"}
    return None


def companion_source_gprs(word, classification):
    primary = (word >> 26) & 0x3f
    rs = (word >> 21) & 31
    ra = (word >> 16) & 31
    rb_nb = (word >> 11) & 31
    values = []

    def add(reg):
        if reg not in values:
            values.append(reg)

    # A direct store names r1.  Multiple/string stores name only the start
    # register; whether their range reaches r1 is the conservative classifier's
    # question and may not be turned into a forged r1 operand sample.
    add(rs)
    if primary in {36, 38, 44, 47}:
        if ra != 0:
            add(ra)
    elif primary in {37, 39, 45}:
        add(ra)
    elif primary == 31:
        xo = (word >> 1) & 0x3ff
        if xo in _XO_STORE_RS_RA_RB:
            if xo in {150, 151, 215, 407, 662, 918} and ra == 0:
                pass
            else:
                add(ra)
            add(rb_nb)
        elif xo in {661, 725}:
            if ra != 0:
                add(ra)
            if xo == 661:
                add(rb_nb)
        else:
            raise InventoryError("no companion operand rule for %s" %
                                 classification["encoding"])
    if len(values) > 3:
        raise InventoryError("companion names more than three GPR inputs")
    return values


def _evidence_for(pc, companion=False):
    if pc == 0x68065970:
        return {
            "evidence_disposition": DISPOSITION_REJECT,
            "semantic_role": "reject.r1-replacement-unclassified",
            "reason": "The candidate A5 producer receipt was overwritten by exact foreign writer 0x680649b4 before any live helper continuation; no versioned return join is established.",
            "claim_limit": "No semantic transition or ownership claim is admitted; the observer may count the bounded candidate route but must never transfer typed authority or push/pop NkDrBoundaryState.",
        }
    dependent_update = {
        0x680661ec: (
            "dependent-update.a6-generic-unlk",
            "The exact v02.27 LINK/UNLK grammar proves that this addi transfers the already typed A6 cursor to r1; its exact successor proves completion. The generic saved-A6 source is not authenticated, so the restored A6 remains Unknown.",
            "Transfers only an existing typed A6 alias after the complete pinned grammar. Numeric equality cannot mint stack authority, restore typed A6 provenance, or push/pop NkDrBoundaryState."),
        0x68068868: (
            "dependent-update.a6-optimized-unlk",
            "The exact v02.27 optimized UNLK grammar binds the saved-A6 load to the exact top retained LINK record, transfers the already typed A6 cursor to r1, and restores only that record's prior typed A6 alias after the successful successor.",
            "Requires the complete pinned grammar and exact top LINK record; no deeper search or numeric authority is admitted, and this cursor transition never pushes or pops NkDrBoundaryState."),
    }.get(pc)
    if dependent_update is not None:
        return {
            "evidence_disposition": DISPOSITION_SEMANTIC,
            "semantic_role": dependent_update[0],
            "reason": dependent_update[1],
            "claim_limit": dependent_update[2],
        }
    classified_same_context = {
        0x680633cc: (
            "same-bank.decoded-handler-a7-assignment",
            "The exact A7-specialized decoded-handler form assigns opcode-named r4 to r1; the guest mnemonic and lifetime remain unclaimed."),
        0x680689a8: (
            "same-bank.movem-predecrement-a7-writeback",
            "The exact MOVEM store-helper tail writes its final address cursor back to A7/r1 without selecting another saved stack bank."),
        0x68068ae4: (
            "same-bank.movem-postincrement-a7-writeback",
            "The exact MOVEM load-helper tail writes its postincremented address cursor back to A7/r1 without selecting another saved stack bank."),
        0x6806e8b0: (
            "cold-entry.init-stack-seed",
            "The exact cold entry derives the temporary PPC initialization stack from r3 before calling InitEmulator; it does not establish the later 68k reset context."),
    }
    classified_non_transition = {
        0x68068994: (
            "non-transition.movem-a7-register-store",
            "The exact MOVEM register-store ladder writes the current A7/r1 value through its address cursor; it does not redefine active r1 or select a saved bank."),
    }
    classified = (classified_non_transition if companion else
                  classified_same_context).get(pc)
    if classified is not None:
        return {
            "evidence_disposition": DISPOSITION_SEMANTIC,
            "semantic_role": classified[0],
            "reason": classified[1],
            "claim_limit": SEMANTIC_CLAIM_LIMIT,
        }
    semantic = (SEMANTIC_COMPANION_EVENTS if companion else
                SEMANTIC_R1_EVENTS).get(pc)
    if semantic is not None:
        return {
            "evidence_disposition": DISPOSITION_SEMANTIC,
            "semantic_role": semantic[0],
            "reason": semantic[1],
            "claim_limit": SEMANTIC_CLAIM_LIMIT,
        }
    if 0x6806a900 <= pc < 0x6806ac10:
        role = "reject.dynamic-string-r1-coverage"
        reason = ("The XER-sized string operation can include r1, but the exact "
                  "runtime count and semantic transition are not authenticated.")
    elif pc == 0x6806ea04:
        role = "reject.embedded-data-aligned-word"
        reason = ("The aligned word lies in embedded text; the conservative scan "
                  "retains it because reachability is not inferred from bytes.")
    elif 0x6806f900 <= pc <= 0x6806fd10:
        role = "reject.r0-stub-untriaged"
        reason = ("The repeated r0-based stub uses r1 transiently, but no live "
                  "stack/context meaning or completion join is established.")
    elif pc == 0x6806e190:
        return {
            "evidence_disposition": DISPOSITION_SEMANTIC,
            "semantic_role": "context.save-r1-keyed-typed",
            "reason": ("The exact store and successor atomically snapshot the "
                       "already typed current-bank ledger under the r3 ContextBlock key."),
            "claim_limit": ("Only the exact e190/e194 compound may create or supersede "
                            "a bounded keyed receipt; numeric r1 and r3 never mint authority."),
        }
    elif pc == 0x6806e1a0:
        return {
            "evidence_disposition": DISPOSITION_SEMANTIC,
            "semantic_role": "context.restore-r1-keyed-typed",
            "reason": ("The exact load and successor restore only the latest typed ledger "
                       "previously committed for the same r3 ContextBlock key and matching numeric r1 guard."),
            "claim_limit": ("Only the exact e1a0/e1a4 compound may reinstate a saved typed snapshot; "
                            "missing, stale, mismatched, or partial evidence invalidates live bank authority."),
        }
    elif pc == 0x6806e86c:
        role = "reject.native-exit-save-unjoined"
        reason = ("The DR-context save is decoded, but no authenticated "
                  "cross-world transition lifetime exists.")
    elif pc == 0x6806e898:
        role = "reject.native-exit-load-unjoined"
        reason = ("The native-context load is decoded, but no authenticated "
                  "cross-world transition lifetime exists.")
    elif pc == 0x6806e9b4:
        return {
            "evidence_disposition": DISPOSITION_CONDITIONAL,
            "semantic_role": "conditional.reset-stack-seed",
            "reason": ("The reset SSP load becomes semantic only after the exact "
                       "cold-reset grammar reaches first handler dispatch."),
            "claim_limit": RESET_CONDITIONAL_CLAIM_LIMIT,
        }
    elif pc in {0x6806c7e4, 0x6806c7f0}:
        role = "reject.movec-to-a7-path-unjoined"
        reason = ("The decoded MOVEC path copies r7 to A7/r1, but its selected "
                  "control-register entry and completed transition are not joined.")
    else:
        role = ("reject.direct-bank-cell-untriaged" if companion else
                "reject.r1-replacement-unclassified")
        reason = ("The exact encoding can participate in stack/context state, but "
                  "no versioned live semantic classification is established.")
    return {
        "evidence_disposition": DISPOSITION_REJECT,
        "semantic_role": role,
        "reason": reason,
        "claim_limit": REJECT_CLAIM_LIMIT,
    }


PRIOR_UNJOINED_UPDATE_PCS = {
    0x68067d24, 0x68067d74, 0x68067e54, 0x68067e88, 0x68067ea0,
    0x680684a8, 0x68069560, 0x68069758, 0x6806e244,
}


def _dependent_evidence_for(pc, classification):
    if _source_phase_for(pc) == SOURCE_POST_PLAN:
        return {
            "evidence_disposition": DISPOSITION_REJECT,
            "semantic_role": "reject.post-plan-veneer-r1-update",
            "reason": (
                "PatchROM installs this exact r1 increment inside a veneer "
                "which temporarily repurposes r1; no 68k stack lifetime is joined."),
            "claim_limit": REJECT_CLAIM_LIMIT,
        }
    if pc in PRIOR_UNJOINED_UPDATE_PCS:
        return {
            "evidence_disposition": DISPOSITION_SEMANTIC,
            "semantic_role": "same-bank.prior-unjoined-lifetime",
            "reason": (
                "The exact update consumes old r1 and writes the resulting cell "
                "back to r1, so it is a same-bank mutation even though the seam "
                "catalogue separately retains the call/trap lifetime reject."),
            "claim_limit": SEMANTIC_CLAIM_LIMIT,
        }
    return {
        "evidence_disposition": DISPOSITION_SEMANTIC,
        "semantic_role": "same-bank.%s" % classification["write_shape"],
        "reason": (
            "The exact opcode consumes and replaces old r1 without selecting a "
            "different saved bank; runtime completion may record a same-bank A7 "
            "mutation but cannot infer owner, realm, or epoch."),
        "claim_limit": SEMANTIC_CLAIM_LIMIT,
    }


def _source_phase_for(pc):
    for base in (0x6806f900, 0x6806fa00, 0x6806fb00,
                 0x6806fc00, 0x6806fd00):
        if base <= pc <= base + 0x14:
            return SOURCE_POST_PLAN
    return SOURCE_RAW


def scan_bytes(data):
    if len(data) != DECODED_END - DECODED_START:
        raise InventoryError("arena slice must be exactly 65536 bytes")
    candidates = []
    for relative in range(0, len(data), 4):
        word = int.from_bytes(data[relative:relative + 4], "big")
        classification = classify_word(word)
        if classification is None:
            continue
        decoded_offset = DECODED_START + relative
        pc = RELOCATED_START + relative
        if relative + 8 > len(data):
            raise InventoryError("candidate has no in-slice successor word")
        record = {
            "decoded_offset": "0x%08x" % decoded_offset,
            "pc": "0x%08x" % pc,
            "opcode_be": "%08x" % word,
            "encoding": classification["encoding"],
            "write_shape": classification["write_shape"],
            "source_phase": _source_phase_for(pc),
            "operand_gprs": source_gprs(word, classification),
            "successor": {
                "pc": "0x%08x" % (pc + 4),
                "opcode_be": data[relative + 4:relative + 8].hex(),
            },
        }
        record.update(_evidence_for(pc))
        candidates.append(record)
    return candidates


def scan_dependent_bytes(data):
    if len(data) != DECODED_END - DECODED_START:
        raise InventoryError("arena slice must be exactly 65536 bytes")
    candidates = []
    for relative in range(0, len(data), 4):
        word = int.from_bytes(data[relative:relative + 4], "big")
        classification = classify_dependent_word(word)
        if classification is None:
            continue
        if classify_word(word) is not None:
            raise InventoryError("dependent and independent scans overlap")
        if relative + 8 > len(data):
            raise InventoryError("dependent candidate has no in-slice successor word")
        decoded_offset = DECODED_START + relative
        pc = RELOCATED_START + relative
        record = {
            "decoded_offset": "0x%08x" % decoded_offset,
            "pc": "0x%08x" % pc,
            "opcode_be": "%08x" % word,
            "encoding": classification["encoding"],
            "write_shape": classification["write_shape"],
            "source_phase": _source_phase_for(pc),
            "operand_gprs": dependent_source_gprs(word, classification),
            "successor": {
                "pc": "0x%08x" % (pc + 4),
                "opcode_be": data[relative + 4:relative + 8].hex(),
            },
        }
        record.update(_dependent_evidence_for(pc, classification))
        candidates.append(record)
    return candidates


def scan_companion_bytes(data):
    if len(data) != DECODED_END - DECODED_START:
        raise InventoryError("arena slice must be exactly 65536 bytes")
    candidates = []
    for relative in range(0, len(data), 4):
        word = int.from_bytes(data[relative:relative + 4], "big")
        classification = classify_companion_word(word)
        if classification is None:
            continue
        if relative + 8 > len(data):
            raise InventoryError("companion has no in-slice successor word")
        decoded_offset = DECODED_START + relative
        pc = RELOCATED_START + relative
        record = {
            "decoded_offset": "0x%08x" % decoded_offset,
            "pc": "0x%08x" % pc,
            "opcode_be": "%08x" % word,
            "encoding": classification["encoding"],
            "write_shape": classification["write_shape"],
            "source_phase": _source_phase_for(pc),
            "operand_gprs": companion_source_gprs(word, classification),
            "successor": {
                "pc": "0x%08x" % (pc + 4),
                "opcode_be": data[relative + 4:relative + 8].hex(),
            },
        }
        record.update(_evidence_for(pc, companion=True))
        candidates.append(record)
    return candidates


def _supplementary_record(spec):
    relative = spec["pc"] - RELOCATED_START
    return {
        "id": spec["id"],
        "decoded_offset": "0x%08x" % (DECODED_START + relative),
        "pc": "0x%08x" % spec["pc"],
        "opcode_be": "%08x" % spec["opcode"],
        "operand_gprs": list(spec["operands"]),
        "successor": {
            "pc": "0x%08x" % (spec["pc"] + 4),
            "opcode_be": "%08x" % spec["successor_opcode"],
        },
        "source_phase": spec["source_phase"],
        "evidence_disposition": spec["disposition"],
        "semantic_role": spec["semantic_role"],
        "reason": spec["reason"],
        "claim_limit": (
            SUPPLEMENTARY_SEMANTIC_CLAIM_LIMIT
            if spec["disposition"] == DISPOSITION_SEMANTIC else
            RESET_CONDITIONAL_CLAIM_LIMIT
            if spec["semantic_role"].startswith("conditional.reset-") else
            SUPPLEMENTARY_CONDITIONAL_CLAIM_LIMIT
            if spec["disposition"] == DISPOSITION_CONDITIONAL else
            SUPPLEMENTARY_REJECT_CLAIM_LIMIT),
    }


def scan_supplementary_bytes(data):
    if len(data) != DECODED_END - DECODED_START:
        raise InventoryError("arena slice must be exactly 65536 bytes")
    records = []
    for spec in SUPPLEMENTARY_SPECS:
        relative = spec["pc"] - RELOCATED_START
        if relative < 0 or relative + 8 > len(data) or relative & 3:
            raise InventoryError("supplementary adapter outside aligned arena")
        opcode = int.from_bytes(data[relative:relative + 4], "big")
        successor = int.from_bytes(data[relative + 4:relative + 8], "big")
        if opcode != spec["opcode"] or successor != spec["successor_opcode"]:
            raise InventoryError("supplementary adapter bytes mismatch: %s" %
                                 spec["id"])
        records.append(_supplementary_record(spec))
    return records


def _supplementary_table_record(spec):
    relative = spec["pc"] - RELOCATED_START
    expected = bytes.fromhex(spec["bytes"])
    return {
        "id": spec["id"],
        "decoded_offset": "0x%08x" % (DECODED_START + relative),
        "pc": "0x%08x" % spec["pc"],
        "length_bytes": len(expected),
        "bytes": spec["bytes"],
        "sha256": spec["sha256"],
        "source_phase": spec["source_phase"],
        "evidence_disposition": spec["disposition"],
        "semantic_role": spec["semantic_role"],
        "reason": spec["reason"],
        "claim_limit": spec["claim_limit"],
    }


def scan_supplementary_tables(data):
    if len(data) != DECODED_END - DECODED_START:
        raise InventoryError("arena slice must be exactly 65536 bytes")
    records = []
    for spec in SUPPLEMENTARY_TABLE_SPECS:
        relative = spec["pc"] - RELOCATED_START
        expected = bytes.fromhex(spec["bytes"])
        actual = data[relative:relative + len(expected)]
        if actual != expected or hashlib.sha256(actual).hexdigest() != spec["sha256"]:
            raise InventoryError("supplementary table bytes mismatch: %s" %
                                 spec["id"])
        records.append(_supplementary_table_record(spec))
    return records


def _catalogue_tuples(manifest):
    admitted = {
        (event["adapter_key"]["pc"], event["adapter_key"]["opcode_be"])
        for event in manifest["events"]
        if event["adapter_key"]["execution_world"] == "ppc"
    }
    rejected = {
        (item["adapter_key"]["pc"], item["adapter_key"]["opcode_be"])
        for rejection in manifest["explicit_rejects"]
        for item in rejection["known_adapters"]
        if item["adapter_key"]["execution_world"] == "ppc"
    }
    return admitted, rejected


def _tuple_projection(record):
    return {key: record[key] for key in (
        "decoded_offset", "pc", "opcode_be", "encoding", "write_shape")}


def _tuple_digest(rows):
    return hashlib.sha256("".join(
        "|".join(item[key] for key in (
            "decoded_offset", "pc", "opcode_be", "encoding", "write_shape")) + "\n"
        for item in rows).encode("ascii")).hexdigest()


def validate_fixture(fixture, seam_manifest):
    _exact_keys(fixture, {
        "schema_version", "inventory_kind", "claim_limit",
        "source_artifacts", "scan", "candidates", "dependent_candidates",
        "companion_candidates",
        "supplementary_adapters", "supplementary_tables",
    }, "fixture")
    if fixture["schema_version"] != 1:
        raise InventoryError("fixture.schema_version: expected 1")
    if fixture["inventory_kind"] != "nk-dr-conservative-r1-writers":
        raise InventoryError("fixture.inventory_kind: unexpected value")
    expected_limit = (
        "Syntactic evidence only: a candidate neither proves reachable code nor "
        "identifies a stack bank, owner, address realm, or completed transition."
    )
    if fixture["claim_limit"] != expected_limit:
        raise InventoryError("fixture.claim_limit: exact no-authority text required")

    sources = fixture["source_artifacts"]
    _exact_keys(sources, {"raw_decoded_rom", "post_plan_runtime_image"},
                "fixture.source_artifacts")
    raw_source = sources["raw_decoded_rom"]
    _exact_keys(raw_source, {"kind", "size_bytes", "md5", "sha256", "authority"},
                "fixture.source_artifacts.raw_decoded_rom")
    if raw_source != {
        "kind": "raw-unpatched-decoded-rom",
        "size_bytes": ARTIFACT_SIZE,
        "md5": RAW_ARTIFACT_MD5,
        "sha256": RAW_ARTIFACT_SHA256,
        "authority": "runtime-admission-source-bytes",
    }:
        raise InventoryError("fixture.source_artifacts.raw_decoded_rom: exact identity mismatch")
    post_source = sources["post_plan_runtime_image"]
    _exact_keys(post_source, {
        "kind", "size_bytes", "md5", "sha256", "derived_from_md5", "authority",
    }, "fixture.source_artifacts.post_plan_runtime_image")
    if post_source != {
        "kind": "post-patchrom-runtime-image",
        "size_bytes": ARTIFACT_SIZE,
        "md5": POST_PLAN_ARTIFACT_MD5,
        "sha256": POST_PLAN_ARTIFACT_SHA256,
        "derived_from_md5": RAW_ARTIFACT_MD5,
        "authority": "post-plan-static-bytes-only",
    }:
        raise InventoryError("fixture.source_artifacts.post_plan_runtime_image: exact identity mismatch")
    admission = seam_manifest.get("runtime_admission")
    evidence_artifact = seam_manifest.get("evidence_artifact")
    if (not isinstance(admission, dict) or
            admission.get("decoded_rom_sha256") != RAW_ARTIFACT_SHA256):
        raise InventoryError(
            "manifest.runtime_admission: raw decoded-ROM identity mismatch")
    if (not isinstance(evidence_artifact, dict) or
            evidence_artifact.get("md5") != POST_PLAN_ARTIFACT_MD5 or
            evidence_artifact.get("sha256") != POST_PLAN_ARTIFACT_SHA256 or
            evidence_artifact.get("authority") != "disassembly-evidence-only"):
        raise InventoryError(
            "manifest.evidence_artifact: post-plan evidence identity mismatch")

    scan = fixture["scan"]
    _exact_keys(scan, {
        "decoded_offset_start", "decoded_offset_end_exclusive",
        "relocated_pc_start", "instruction_width_bytes", "scan_image_phase",
        "raw_slice_sha256", "post_plan_slice_sha256", "raw_candidate_count",
        "raw_candidate_tuples_sha256", "raw_dependent_count",
        "raw_dependent_tuples_sha256", "raw_companion_count",
        "raw_companion_tuples_sha256", "candidate_count",
        "candidate_tuples_sha256", "dependent_count",
        "dependent_tuples_sha256", "companion_count",
        "companion_tuples_sha256", "evidence_records_sha256",
        "selection_rule", "dependent_rule", "companion_rule",
    }, "fixture.scan")
    if (_hex32(scan["decoded_offset_start"], "fixture.scan.decoded_offset_start") !=
            DECODED_START or
            _hex32(scan["decoded_offset_end_exclusive"],
                   "fixture.scan.decoded_offset_end_exclusive") != DECODED_END or
            _hex32(scan["relocated_pc_start"],
                   "fixture.scan.relocated_pc_start") != RELOCATED_START or
            scan["instruction_width_bytes"] != 4 or
            scan["scan_image_phase"] != "post-patchrom-with-raw-provenance" or
            scan["raw_slice_sha256"] != RAW_SLICE_SHA256 or
            scan["post_plan_slice_sha256"] != POST_PLAN_SLICE_SHA256 or
            scan["raw_candidate_count"] != RAW_CANDIDATE_COUNT or
            scan["raw_candidate_tuples_sha256"] != RAW_CANDIDATE_TUPLES_SHA256 or
            scan["raw_dependent_count"] != RAW_DEPENDENT_COUNT or
            scan["raw_dependent_tuples_sha256"] != RAW_DEPENDENT_TUPLES_SHA256 or
            scan["raw_companion_count"] != RAW_COMPANION_COUNT or
            scan["raw_companion_tuples_sha256"] != RAW_COMPANION_TUPLES_SHA256 or
            scan["candidate_count"] != CANDIDATE_COUNT or
            scan["candidate_tuples_sha256"] != CANDIDATE_TUPLES_SHA256 or
            scan["dependent_count"] != DEPENDENT_COUNT or
            scan["dependent_tuples_sha256"] != DEPENDENT_TUPLES_SHA256 or
            scan["companion_count"] != COMPANION_COUNT or
            scan["companion_tuples_sha256"] != COMPANION_TUPLES_SHA256 or
            scan["evidence_records_sha256"] != EVIDENCE_RECORDS_SHA256):
        raise InventoryError("fixture.scan: exact bounded scan identity mismatch")
    _hash(scan["raw_slice_sha256"], 64, "fixture.scan.raw_slice_sha256")
    _hash(scan["post_plan_slice_sha256"], 64,
          "fixture.scan.post_plan_slice_sha256")
    _hash(scan["raw_candidate_tuples_sha256"], 64,
          "fixture.scan.raw_candidate_tuples_sha256")
    _hash(scan["raw_dependent_tuples_sha256"], 64,
          "fixture.scan.raw_dependent_tuples_sha256")
    _hash(scan["raw_companion_tuples_sha256"], 64,
          "fixture.scan.raw_companion_tuples_sha256")
    _hash(scan["candidate_tuples_sha256"], 64,
          "fixture.scan.candidate_tuples_sha256")
    _hash(scan["dependent_tuples_sha256"], 64,
          "fixture.scan.dependent_tuples_sha256")
    _hash(scan["companion_tuples_sha256"], 64,
          "fixture.scan.companion_tuples_sha256")
    _hash(scan["evidence_records_sha256"], 64,
          "fixture.scan.evidence_records_sha256")
    expected_rule = (
        "Every aligned PPC encoding in the bounded arena that can write r1 "
        "without consuming old r1; embedded data and unreachable words remain "
        "conservative candidates."
    )
    if scan["selection_rule"] != expected_rule:
        raise InventoryError("fixture.scan.selection_rule: exact rule required")
    expected_dependent_rule = (
        "Every aligned PPC encoding in the bounded arena that can write r1 "
        "while consuming old r1, including integer/floating update-addressing "
        "forms; rows remain conditional semantics, not reachability or ownership."
    )
    if scan["dependent_rule"] != expected_dependent_rule:
        raise InventoryError("fixture.scan.dependent_rule: exact rule required")
    expected_companion_rule = (
        "Every aligned PPC encoding in the bounded arena that can store r1 "
        "through a non-r1 address; direct bank saves and dynamic string ranges "
        "remain evidence candidates, not ownership."
    )
    if scan["companion_rule"] != expected_companion_rule:
        raise InventoryError("fixture.scan.companion_rule: exact rule required")

    candidates = fixture["candidates"]
    if not isinstance(candidates, list) or not candidates:
        raise InventoryError("fixture.candidates: expected non-empty list")
    companions = fixture["companion_candidates"]
    if not isinstance(companions, list) or not companions:
        raise InventoryError("fixture.companion_candidates: expected non-empty list")
    dependents = fixture["dependent_candidates"]
    if not isinstance(dependents, list) or not dependents:
        raise InventoryError("fixture.dependent_candidates: expected non-empty list")
    supplementary = fixture["supplementary_adapters"]
    if not isinstance(supplementary, list) or not supplementary:
        raise InventoryError("fixture.supplementary_adapters: expected non-empty list")
    tables = fixture["supplementary_tables"]
    if not isinstance(tables, list) or not tables:
        raise InventoryError("fixture.supplementary_tables: expected non-empty list")
    admitted, rejected = _catalogue_tuples(seam_manifest)
    seen = set()

    def validate_record(candidate, index, kind):
        collection = {
            "independent": "candidates",
            "dependent": "dependent_candidates",
            "companion": "companion_candidates",
        }[kind]
        where = "fixture.%s[%d]" % (collection, index)
        _exact_keys(candidate, {
            "decoded_offset", "pc", "opcode_be", "encoding", "write_shape",
            "source_phase", "operand_gprs", "successor", "evidence_disposition",
            "semantic_role", "reason", "claim_limit",
        }, where)
        decoded_offset = _hex32(candidate["decoded_offset"],
                                where + ".decoded_offset")
        pc = _hex32(candidate["pc"], where + ".pc")
        if not (DECODED_START <= decoded_offset < DECODED_END):
            raise InventoryError("%s: outside bounded arena" % where)
        if pc != RELOCATED_START + decoded_offset - DECODED_START:
            raise InventoryError("%s: decoded/relocated mapping mismatch" % where)
        opcode = candidate["opcode_be"]
        if (not isinstance(opcode, str) or len(opcode) != 8 or
                any(c not in "0123456789abcdef" for c in opcode)):
            raise InventoryError("%s.opcode_be: expected exact BE32" % where)
        classifier = {
            "independent": classify_word,
            "dependent": classify_dependent_word,
            "companion": classify_companion_word,
        }[kind]
        classification = classifier(int(opcode, 16))
        if classification is None:
            raise InventoryError("%s: opcode is not a conservative candidate" % where)
        if candidate["encoding"] != classification["encoding"] or candidate[
                "write_shape"] != classification["write_shape"]:
            raise InventoryError("%s: classifier mismatch" % where)
        if candidate["source_phase"] != _source_phase_for(pc):
            raise InventoryError("%s.source_phase: exact provenance mismatch" % where)
        operands = candidate["operand_gprs"]
        if (not isinstance(operands, list) or len(operands) > 3 or
                any(type(reg) is not int or reg < 0 or reg > 31 for reg in operands) or
                len(operands) != len(set(operands))):
            raise InventoryError("%s.operand_gprs: expected up to three unique GPR indices" % where)
        operand_decoder = {
            "independent": source_gprs,
            "dependent": dependent_source_gprs,
            "companion": companion_source_gprs,
        }[kind]
        expected_operands = operand_decoder(int(opcode, 16), classification)
        if operands != expected_operands:
            raise InventoryError("%s.operand_gprs: encoding-derived mismatch" % where)
        successor = candidate["successor"]
        _exact_keys(successor, {"pc", "opcode_be"}, where + ".successor")
        if _hex32(successor["pc"], where + ".successor.pc") != pc + 4:
            raise InventoryError("%s.successor: must be the exact next PPC word" % where)
        successor_opcode = successor["opcode_be"]
        if (not isinstance(successor_opcode, str) or len(successor_opcode) != 8 or
                any(c not in "0123456789abcdef" for c in successor_opcode)):
            raise InventoryError("%s.successor.opcode_be: expected exact BE32" % where)
        expected_evidence = (_dependent_evidence_for(pc, classification)
                             if kind == "dependent" else
                             _evidence_for(pc, companion=(kind == "companion")))
        for field, expected in expected_evidence.items():
            if candidate[field] != expected:
                raise InventoryError("%s.%s: versioned evidence mismatch" %
                                     (where, field))
        disposition = candidate["evidence_disposition"]
        if disposition not in ALLOWED_DISPOSITIONS:
            raise InventoryError("%s: unsupported disposition" % where)
        key = (candidate["pc"], opcode)
        if key in seen:
            raise InventoryError("%s: duplicate candidate tuple" % where)
        seen.add(key)
        # The older seam manifest is not authority for this inventory, but an
        # overlapping tuple may not contradict it.
        if disposition == DISPOSITION_REJECT and key in admitted:
            raise InventoryError("%s: rejects an older admitted semantic event" % where)
        # These exact update opcodes prove a same-bank r1 mutation while the
        # older manifest separately rejects their unjoined call/trap lifetime.
        # Keeping those claims distinct prevents a lifetime reject from hiding
        # an opcode-defined transition fact needed by the epoch census.
        lifetime_only_overlap = (
            kind == "dependent" and pc in PRIOR_UNJOINED_UPDATE_PCS and
            candidate["semantic_role"] == "same-bank.prior-unjoined-lifetime")
        if (disposition == DISPOSITION_SEMANTIC and key in rejected and
                not lifetime_only_overlap):
            raise InventoryError("%s: promotes an older explicit reject" % where)
        return _tuple_projection(candidate)

    canonical = [validate_record(item, index, "independent")
                 for index, item in enumerate(candidates)]
    canonical_dependents = [validate_record(item, index, "dependent")
                            for index, item in enumerate(dependents)]
    canonical_companions = [validate_record(item, index, "companion")
                            for index, item in enumerate(companions)]

    if canonical != sorted(canonical, key=lambda item: item["decoded_offset"]):
        raise InventoryError("fixture.candidates: must be sorted by decoded offset")
    if canonical_companions != sorted(
            canonical_companions, key=lambda item: item["decoded_offset"]):
        raise InventoryError("fixture.companion_candidates: must be sorted by decoded offset")
    if canonical_dependents != sorted(
            canonical_dependents, key=lambda item: item["decoded_offset"]):
        raise InventoryError("fixture.dependent_candidates: must be sorted by decoded offset")
    if (len(canonical) != CANDIDATE_COUNT or
            _tuple_digest(canonical) != CANDIDATE_TUPLES_SHA256):
        raise InventoryError("fixture.candidates: exact tuple census mismatch")
    if (len(canonical_dependents) != DEPENDENT_COUNT or
            _tuple_digest(canonical_dependents) != DEPENDENT_TUPLES_SHA256):
        raise InventoryError("fixture.dependent_candidates: exact tuple census mismatch")
    if (len(canonical_companions) != COMPANION_COUNT or
            _tuple_digest(canonical_companions) != COMPANION_TUPLES_SHA256):
        raise InventoryError("fixture.companion_candidates: exact tuple census mismatch")
    expected_supplementary = [
        _supplementary_record(spec) for spec in SUPPLEMENTARY_SPECS
    ]
    if supplementary != expected_supplementary:
        raise InventoryError(
            "fixture.supplementary_adapters: exact versioned adapter mismatch")
    primary_by_tuple = {
        (row["pc"], row["opcode_be"]): row
        for row in candidates + dependents + companions
    }
    for row in supplementary:
        primary = primary_by_tuple.get((row["pc"], row["opcode_be"]))
        if primary is None:
            continue
        for field in ("operand_gprs", "source_phase", "evidence_disposition",
                      "semantic_role", "reason"):
            if row[field] != primary[field]:
                raise InventoryError(
                    "fixture.supplementary_adapters: duplicate tuple contradicts %s" %
                    field)
    expected_tables = [
        _supplementary_table_record(spec) for spec in SUPPLEMENTARY_TABLE_SPECS
    ]
    if tables != expected_tables:
        raise InventoryError(
            "fixture.supplementary_tables: exact versioned table mismatch")
    evidence_bytes = json.dumps({
        "candidates": candidates,
        "dependent_candidates": dependents,
        "companion_candidates": companions,
        "supplementary_adapters": supplementary,
        "supplementary_tables": tables,
    }, sort_keys=True, separators=(",", ":")).encode("utf-8")
    if hashlib.sha256(evidence_bytes).hexdigest() != EVIDENCE_RECORDS_SHA256:
        raise InventoryError("fixture: exact evidence record digest mismatch")
    all_records = candidates + dependents + companions + supplementary + tables
    return {
        "candidates": len(candidates),
        "dependents": len(dependents),
        "companions": len(companions),
        "supplementary": len(supplementary),
        "tables": len(tables),
        "semantic": sum(c["evidence_disposition"] == DISPOSITION_SEMANTIC
                        for c in all_records),
        "explicit_reject": sum(c["evidence_disposition"] == DISPOSITION_REJECT
                               for c in all_records),
        "conditional": sum(c["evidence_disposition"] == DISPOSITION_CONDITIONAL
                           for c in all_records),
    }


def _read_exact_artifact(path, md5, sha256, label):
    try:
        raw = Path(path).read_bytes()
    except OSError as exc:
        raise InventoryError("cannot read %s artifact %s: %s" %
                             (label, path, exc)) from exc
    if len(raw) != ARTIFACT_SIZE:
        raise InventoryError("%s artifact size mismatch: %d" %
                             (label, len(raw)))
    if hashlib.md5(raw).hexdigest() != md5:
        raise InventoryError("%s artifact MD5 mismatch" % label)
    if hashlib.sha256(raw).hexdigest() != sha256:
        raise InventoryError("%s artifact SHA-256 mismatch" % label)
    return raw


def _verify_phase_record(raw_arena, post_arena, record):
    pc = int(record["pc"], 16)
    relative = pc - RELOCATED_START
    length = (record.get("length_bytes") or
              (len(record["bytes"]) // 2 if "bytes" in record else 4))
    raw_bytes = raw_arena[relative:relative + length]
    post_bytes = post_arena[relative:relative + length]
    expected = (bytes.fromhex(record["bytes"]) if "bytes" in record else
                bytes.fromhex(record["opcode_be"]))
    if post_bytes[:len(expected)] != expected:
        raise InventoryError("post-plan record bytes mismatch: %s" % record["pc"])
    if record["source_phase"] == SOURCE_RAW:
        if raw_bytes[:len(expected)] != expected:
            raise InventoryError("raw provenance mismatch: %s" % record["pc"])
    elif record["source_phase"] == SOURCE_POST_PLAN:
        if raw_bytes[:len(expected)] == expected:
            raise InventoryError("post-plan-only row is present in raw image: %s" %
                                 record["pc"])
    else:
        raise InventoryError("unsupported source phase: %s" % record["source_phase"])
    if "successor" in record:
        expected_successor = bytes.fromhex(record["successor"]["opcode_be"])
        raw_successor = raw_arena[relative + 4:relative + 8]
        post_successor = post_arena[relative + 4:relative + 8]
        if post_successor != expected_successor:
            raise InventoryError("post-plan successor bytes mismatch: %s" %
                                 record["pc"])
        if record["source_phase"] == SOURCE_RAW:
            if raw_successor != expected_successor:
                raise InventoryError("raw successor provenance mismatch: %s" %
                                     record["pc"])
        elif raw_successor == expected_successor:
            raise InventoryError(
                "post-plan-only successor is present in raw image: %s" %
                record["pc"])


def verify_artifacts(raw_path, post_plan_path, fixture):
    raw = _read_exact_artifact(
        raw_path, RAW_ARTIFACT_MD5, RAW_ARTIFACT_SHA256, "raw")
    post = _read_exact_artifact(
        post_plan_path, POST_PLAN_ARTIFACT_MD5, POST_PLAN_ARTIFACT_SHA256,
        "post-plan")
    raw_arena = raw[DECODED_START:DECODED_END]
    post_arena = post[DECODED_START:DECODED_END]
    if hashlib.sha256(raw_arena).hexdigest() != RAW_SLICE_SHA256:
        raise InventoryError("raw bounded arena slice SHA-256 mismatch")
    if hashlib.sha256(post_arena).hexdigest() != POST_PLAN_SLICE_SHA256:
        raise InventoryError("post-plan bounded arena slice SHA-256 mismatch")

    raw_candidates = scan_bytes(raw_arena)
    raw_dependents = scan_dependent_bytes(raw_arena)
    raw_companions = scan_companion_bytes(raw_arena)
    raw_candidate_tuples = [_tuple_projection(row) for row in raw_candidates]
    raw_dependent_tuples = [_tuple_projection(row) for row in raw_dependents]
    raw_companion_tuples = [_tuple_projection(row) for row in raw_companions]
    if (len(raw_candidate_tuples) != RAW_CANDIDATE_COUNT or
            _tuple_digest(raw_candidate_tuples) != RAW_CANDIDATE_TUPLES_SHA256 or
            len(raw_dependent_tuples) != RAW_DEPENDENT_COUNT or
            _tuple_digest(raw_dependent_tuples) != RAW_DEPENDENT_TUPLES_SHA256 or
            len(raw_companion_tuples) != RAW_COMPANION_COUNT or
            _tuple_digest(raw_companion_tuples) != RAW_COMPANION_TUPLES_SHA256):
        raise InventoryError("raw bounded tuple census mismatch")

    scanned = scan_bytes(post_arena)
    scanned_dependents = scan_dependent_bytes(post_arena)
    scanned_companions = scan_companion_bytes(post_arena)
    scanned_supplementary = scan_supplementary_bytes(post_arena)
    scanned_tables = scan_supplementary_tables(post_arena)
    if (scanned != fixture["candidates"] or
            scanned_dependents != fixture["dependent_candidates"] or
            scanned_companions != fixture["companion_candidates"] or
            scanned_supplementary != fixture["supplementary_adapters"] or
            scanned_tables != fixture["supplementary_tables"]):
        raise InventoryError("artifact scan differs from checked-in inventory")
    for record in (fixture["candidates"] + fixture["dependent_candidates"] +
                   fixture["companion_candidates"] +
                   fixture["supplementary_adapters"] +
                   fixture["supplementary_tables"]):
        _verify_phase_record(raw_arena, post_arena, record)


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--fixture", type=Path, default=DEFAULT_FIXTURE)
    parser.add_argument("--manifest", type=Path, default=DEFAULT_SEAM_MANIFEST)
    parser.add_argument("--raw-artifact", type=Path,
                        help="exact raw unpatched decoded-ROM artifact")
    parser.add_argument("--post-plan-artifact", type=Path,
                        help="exact post-PatchROM runtime-image artifact")
    args = parser.parse_args(argv)
    try:
        fixture = load_json_strict(args.fixture)
        manifest = load_json_strict(args.manifest)
        summary = validate_fixture(fixture, manifest)
        if (args.raw_artifact is None) != (args.post_plan_artifact is None):
            raise InventoryError(
                "artifact replay requires both --raw-artifact and --post-plan-artifact")
        if args.raw_artifact is not None:
            verify_artifacts(args.raw_artifact, args.post_plan_artifact, fixture)
    except InventoryError as exc:
        print("FAIL nk-dr-r1-writer-inventory: %s" % exc, file=sys.stderr)
        return 1
    print("PASS nk-dr-r1-writer-inventory candidates=%d dependents=%d companions=%d "
          "supplementary=%d tables=%d semantic=%d explicit_reject=%d conditional=%d artifacts=%s" % (
              summary["candidates"], summary["dependents"], summary["companions"],
              summary["supplementary"], summary["tables"],
              summary["semantic"], summary["explicit_reject"], summary["conditional"],
              "verified" if args.raw_artifact else "not-requested"))
    return 0


if __name__ == "__main__":
    sys.exit(main())
