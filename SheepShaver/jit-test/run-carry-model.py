"""Check carry arithmetic and native completion of the #205 vectors."""
import itertools
import os
from pathlib import Path
import re
import subprocess
import tempfile

MASK = 0xffffffff


def signed(n):
    return n if n < 2**31 else n - 2**32


def cases():
    # r0 is an ordinary source in these XO forms. Snapshot inputs before
    # overwriting either operand, and test every prefix as its own vector.
    values = (0, 1, 0x7fffffff, 0x80000000, MASK)
    for x, y, carry, dest in itertools.product(values, values, (0, 1), (0, 3, 4)):
        regs = {0: x, 3: y, 4: 0}
        code = []
        for r, value in regs.items():
            code += [0x3c000000 | r << 21 | value >> 16,
                     0x60000000 | r << 21 | r << 16 | (value & 65535)]
        # Seed CA using addic with -1 or zero as the source.
        code += [0x38a00000 | (65535 if carry else 0), 0x30a50001]
        ca, ov, so = carry, 0, 0
        for step, (d, a, b, sub, oe) in enumerate((
                (dest, 0, 3, False, True), (3, dest, 0, True, True),
                (0, 3, 3, False, False), (4, 0, dest, True, False))):
            lhs, rhs = regs[a], regs[b]
            total = (MASK - lhs if sub else lhs) + rhs + ca
            exact = (-signed(lhs) - 1 if sub else signed(lhs)) + signed(rhs) + ca
            result = total & MASK
            ca = total >> 32
            if oe:
                ov = int(exact != signed(result))
                so |= ov
            regs[d] = result
            cr0 = (8 if signed(result) < 0 else 4 if result else 2) | so
            xo = 136 if sub else 138
            code.append(31 << 26 | d << 21 | a << 16 | b << 11 | oe << 10 | xo << 1 | 1)
            name = f"carry_{x:x}_{y:x}_{carry}_{dest}_{step}"
            yield name, " ".join(f"{word:08x}" for word in code), (
                regs[0], regs[3], regs[4], so << 2 | ov << 1 | ca, cr0)


def route_controls():
    # Keep run.sh as the sole source of opcodes and GPR expectations. The
    # shared scorer accepts interpreter fallback, so independently require
    # native dispatch through the sentinel for these ten short sequences.
    script = Path(__file__).with_name("run.sh").read_text()
    controls = re.findall(
        r'^T_(rc1_(?:dead|live)_lt_(?:set|clear)|fuzz_rlwinm_(?:rot16_high|high|swap16|'
        r'wrapmask(?:_blt_(?:taken|fallthrough))?))="([a-fA-F0-9 ]+)"$', script, re.M)
    if len(controls) != 10 or len(dict(controls)) != 10:
        raise RuntimeError("missing or duplicate rotate/CR0 controls in run.sh")
    return [(name, words, None) for name, words in controls]


def check_output(text, vectors, jit):
    # A missing receipt on one vector must not be offset by two on another.
    frames = re.split(r"^=== VECTOR (\S+) ===$", text, flags=re.M)[1:]
    if frames[::2] != [name for name, _, _ in vectors]:
        raise RuntimeError("missing, reordered or duplicate vector frames")
    failures = 0
    for (name, words, expected), frame in zip(vectors, frames[1::2]):
        native = re.findall(r"^NS_TEST_JIT: native blocks executed=(\d+) reached_sentinel=(\d+)$",
                            frame, re.M)
        dumps = re.findall(r"^REGDUMP:.*$", frame, re.M)
        if (len(dumps) != 1 or len(native) != int(jit) or
                any(int(blocks) == 0 or reached != "1" for blocks, reached in native)):
            print(f"FAIL {name} words={words} native={native} dumps={len(dumps)}")
            failures += 1
            continue
        if expected is None:
            continue
        fields = {k: int(v, 16) for k, v in re.findall(r"(\w+)=([0-9a-fA-F]+)", dumps[0])}
        actual = (fields["GPR0"], fields["GPR3"], fields["GPR4"],
                  fields["XER"] >> 29, fields["CR"] >> 28)
        if expected != actual:
            print(f"FAIL {name} words={words} expected={expected} actual={actual}")
            failures += 1
    return failures


def run(root, jit):
    vectors = list(cases())
    if len(vectors) != 600:
        raise RuntimeError("incomplete carry matrix")
    controls = route_controls() if jit else []
    vectors.extend(controls)
    prefs = root / "prefs"
    prefs.write_text("nogui true\nnosound true\nnocdrom true\nnoclipconversion true\nramsize 16777216\n")
    path = root / "vectors"
    path.write_text("".join(f"{key}\t{words}\n" for key, words, _ in vectors))
    env = {k: v for k, v in os.environ.items() if not k.startswith("NS_")}
    env.update(HOME=str(root), SDL_VIDEODRIVER="dummy", NS_USE_JIT="0",
               NS_M18_GUEST_VM_OFF="1", NS_TEST_HEX_FILE=str(path),
               NS_TEST_DUMP="1", NS_TEST_JIT="1" if jit else "")
    proc = subprocess.run(["src/Unix/SheepShaver", "--config", str(prefs)],
                          env=env, text=True, capture_output=True, timeout=90, check=True)
    failures = check_output(proc.stderr, vectors, jit)
    print(f"jit={jit} carry=600 rotate_cr0_routes={len(controls)} failures={failures}")
    return failures == 0


if __name__ == "__main__":
    with tempfile.TemporaryDirectory() as temp:
        results = [run(Path(temp), mode) for mode in (False, True)]
    raise SystemExit(0 if all(results) else 1)
