"""Check PPC extended arithmetic against Python integers. Run from SheepShaver."""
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


def run(root, jit):
    vectors = list(cases())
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
    native = re.findall(r"NS_TEST_JIT: native blocks executed=(\d+) reached_sentinel=(\d+)", proc.stderr)
    if len(native) != (len(vectors) if jit else 0) or any(
            int(blocks) == 0 or reached != "1" for blocks, reached in native):
        raise RuntimeError(f"unexpected native execution coverage, jit={jit} receipts={len(native)}")
    actual = {}
    key = None
    for line in proc.stderr.splitlines():
        if line.startswith("=== VECTOR "):
            key = line.split()[2]
        if line.startswith("REGDUMP:"):
            if key is None or key in actual:
                raise RuntimeError("unpaired register dump")
            fields = {k: int(v, 16) for k, v in re.findall(r"(\w+)=([0-9a-fA-F]+)", line)}
            actual[key] = (fields["GPR0"], fields["GPR3"], fields["GPR4"],
                           fields["XER"] >> 29, fields["CR"] >> 28)
            key = None
    bad = [(name, words, expected, actual.get(name)) for name, words, expected in vectors
           if actual.get(name) != expected]
    print(f"jit={jit} expected={len(vectors)} received={len(actual)} failures={len(bad)}")
    for item in bad[:5]:
        print(item)
    return not bad and len(actual) == len(vectors)


if __name__ == "__main__":
    with tempfile.TemporaryDirectory() as temp:
        results = [run(Path(temp), mode) for mode in (False, True)]
    raise SystemExit(0 if all(results) else 1)
