"""Left/right modifier fidelity: does the GUEST honour the right-hand modifier keys?

SheepShaver advertises an Apple Extended Keyboard II, whose right-hand Shift, Option
and Control keys have their own raw ADB codes (0x7b / 0x7c / 0x7d). The SDL backends
used to fold them onto the left-hand codes, so this module proves two separate things,
which are easy to conflate:

  1. PRODUCER (ours): the emulator delivers the distinct code. Read straight out of
     the `[input] VNC key down ... mac=0x..` trace, so it is exact, not inferred.
  2. CONSUMER (the guest): Mac OS actually treats that code as the modifier. No trace
     can show this -- only a guest reaction can, because the question is what the
     guest's Event Manager does with a KeyMap bit we merely set.

WHY THE CONSUMER TEST READS FILENAMES AND NOT PIXELS
----------------------------------------------------
The first version of this compared framebuffer snapshots of a Finder name field with
and without Shift held, calibrated against a left-Shift positive control. It reported
a confident PASS on a boot where the keystrokes never reached the Finder at all: the
benchmark disk auto-launches Speedometer, so the "control" it measured was an
unrelated control-strip icon toggling at the bottom of the screen. Every threshold was
satisfied and every number was real; they just described something else.

So the consumer evidence is now a structured readback. The guest names one folder per
arm and the host mounts the stopped disk afterwards and reads the names back off the
filesystem. A name cannot be produced by a blinking icon, and the letters differ per
arm so no two arms can be confused with each other.

The arms are organised into FAMILIES, one per right-hand key under test, because the
keys fail independently:

  * shift   right Shift types 'abc' -> 'ABC'; left Shift types 'def' -> 'DEF'
  * option  right Option types 'g'  -> '(c)'; left Option types 'r'  -> '(r)'

Each family carries its OWN left-hand control. Sharing one control across families
would let a working Shift vouch for an Option that never arrived -- they travel as
different codes and produce different effects, so one says nothing about the other.

A control that misbehaves makes its family INCONCLUSIVE, never FAIL: a key known to
work coming back wrong means the typing did not reach the guest, which is a statement
about the run and not about the right-hand key. Across families, a definite FAIL
outranks an INCONCLUSIVE -- an uncertifiable Option does not erase a proven broken
Shift.

One arm sits outside the families: the unmodified arm types 'hij' and must come back
verbatim. If plain letters are not landing intact, nothing else here can be attributed
to a modifier at all.
"""

from __future__ import annotations

from dataclasses import dataclass, field
import re


VERDICT_PASS = "pass"
VERDICT_FAIL = "fail"
VERDICT_INCONCLUSIVE = "inconclusive"

# `[input] VNC key down sdl=0x400000e5 mac=0x7b mods=0x40`
KEY_TRACE = re.compile(
    r"\[input\] VNC key (?P<edge>down|up) sdl=0x(?P<sdl>[0-9a-f]+) "
    r"mac=0x(?P<mac>[0-9a-f]{2})")


@dataclass(frozen=True)
class Arm:
    """One typed folder: what was sent, and what the guest should have written."""
    name: str           # arm label, e.g. "rshift"
    modifier: str       # vncdotool key name, or "" for the unmodified arm
    typed: str          # letters sent, always unmodified lowercase
    expected: str       # folder name the guest should end up with


@dataclass(frozen=True)
class Family:
    """A right-hand modifier and the left-hand key that proves the effect is real.

    Each family carries its OWN control rather than sharing one. Shift and Option
    reach the guest through different codes and produce different effects, so a
    working Shift says nothing about whether Option arrived.
    """
    name: str
    measured: Arm       # the right-hand key under test
    control: Arm        # its left-hand counterpart, known to work


# The unmodified arm, shared by every family: it shows that the letters themselves
# land and that nothing is transforming them on their own.
NEGATIVE = Arm("plain", "", "hij", "hij")

# Option-g and Option-r are ordinary (non-dead) US-layout keys producing © and ®.
# Dead keys such as Option-e would need a second keystroke to compose and would make
# a missing modifier and a missing follow-up indistinguishable.
FAMILIES = (
    Family("shift",
           Arm("rshift", "rshift", "abc", "ABC"),
           Arm("lshift", "lshift", "def", "DEF")),
    Family("option",
           Arm("ralt", "ralt", "g", "©"),
           Arm("lalt", "lalt", "r", "®")),
)

# Typing order. Distinct letters per arm so a readback can never confuse two arms.
ARMS = tuple(
    [arm for family in FAMILIES for arm in (family.measured, family.control)]
    + [NEGATIVE])


@dataclass
class ProducerEvidence:
    """What the emulator's own input trace recorded for each held modifier."""
    codes: dict[str, list[int]] = field(default_factory=dict)

    def add(self, label: str, code: int) -> None:
        self.codes.setdefault(label, []).append(code)

    def distinct(self, left_label: str, right_label: str) -> bool:
        left = set(self.codes.get(left_label, ()))
        right = set(self.codes.get(right_label, ()))
        return bool(left) and bool(right) and not (left & right)


def producer_codes(log: str, *, sdl_keycode: int) -> list[int]:
    """Every Mac keycode the emulator delivered for one SDL keycode, in order."""
    found = []
    for match in KEY_TRACE.finditer(log):
        if int(match.group("sdl"), 16) == sdl_keycode:
            found.append(int(match.group("mac"), 16))
    return found


@dataclass
class FamilyVerdict:
    family: str
    verdict: str
    reason: str


@dataclass
class ConsumerVerdict:
    verdict: str
    reason: str
    observed: dict[str, str]
    families: list[FamilyVerdict] = field(default_factory=list)

    @property
    def ok(self) -> bool:
        return self.verdict == VERDICT_PASS


def _match(names: set[str], expected: str) -> str | None:
    """Find the arm's folder however the guest cased it.

    HFS is case-insensitive but case-preserving, so a case-insensitive lookup finds
    the folder and the returned spelling is the evidence.
    """
    for name in names:
        if name.lower() == expected.lower():
            return name
    return None


def classify_consumer(names: set[str], families=FAMILIES,
                      negative=NEGATIVE) -> ConsumerVerdict:
    """Judge each right-hand modifier from the folder names read off the disk."""
    observed: dict[str, str] = {}
    for arm in [a for f in families for a in (f.measured, f.control)] + [negative]:
        found = _match(names, arm.expected)
        observed[arm.name] = found if found is not None else ""

    # The shared negative control first: if unmodified typing did not come back
    # verbatim, no modifier result below can be attributed to the modifier.
    if observed[negative.name] != negative.expected:
        got = observed[negative.name] or "no folder at all"
        return ConsumerVerdict(
            VERDICT_INCONCLUSIVE,
            f"negative control failed: typing {negative.typed!r} with NO modifier "
            f"produced {got!r}, not {negative.expected!r}. The letters themselves are "
            "not landing verbatim, so nothing here can be attributed to a modifier",
            observed)

    results: list[FamilyVerdict] = []
    for family in families:
        control, measured = family.control, family.measured
        if observed[control.name] != control.expected:
            got = observed[control.name] or "no folder at all"
            results.append(FamilyVerdict(
                family.name, VERDICT_INCONCLUSIVE,
                f"{family.name}: positive control failed — typing {control.typed!r} "
                f"with the LEFT key held produced {got!r}, not {control.expected!r}. "
                "That key is known to work, so the guest did not receive this typing "
                "and the run says nothing about the right-hand key either way"))
        elif observed[measured.name] == measured.expected:
            results.append(FamilyVerdict(
                family.name, VERDICT_PASS,
                f"{family.name}: typing {measured.typed!r} with the RIGHT key held "
                f"produced {measured.expected!r}, against a passing left-hand control "
                f"({control.expected!r})"))
        elif observed[measured.name] == measured.typed:
            results.append(FamilyVerdict(
                family.name, VERDICT_FAIL,
                f"{family.name}: typing {measured.typed!r} with the RIGHT key held "
                f"produced {measured.typed!r} — the guest ignored the right-hand code "
                "as a modifier while its control behaved"))
        else:
            got = observed[measured.name] or "no folder at all"
            results.append(FamilyVerdict(
                family.name, VERDICT_FAIL,
                f"{family.name}: typing {measured.typed!r} with the RIGHT key held "
                f"produced {got!r}, which is neither {measured.expected!r} nor "
                f"{measured.typed!r} — the right-hand code did something, but not "
                f"{family.name}"))

    # A definite defect outranks a family we could not certify: an unusable control
    # elsewhere does not make a proven failure go away.
    if any(r.verdict == VERDICT_FAIL for r in results):
        overall = VERDICT_FAIL
    elif any(r.verdict == VERDICT_INCONCLUSIVE for r in results):
        overall = VERDICT_INCONCLUSIVE
    else:
        overall = VERDICT_PASS
    reason = "; ".join(r.reason for r in results)
    return ConsumerVerdict(overall, reason, observed, results)
