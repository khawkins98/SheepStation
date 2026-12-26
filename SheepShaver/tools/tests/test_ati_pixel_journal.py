"""Offline RaveGlWitness journal mutations for #205."""
import sys
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "e2e"))
sys.path.insert(0, str(Path(__file__).resolve().parent))
from ati_pixel_journal import verify_ati_journal

# Independent fixture for the tags written by rave_gl_witness.c. Deriving it
# from the runner would also accept typos in the mandatory receipt names.
TAGS = (
    "NEG_CONTROL", "RAVE_GOURAUD", "RAVE_ZTEST", "RAVE_ALPHA", "RAVE_HAZE",
    "RAVE_T1555", "RAVE_T555", "RAVE_T8888", "GL_GOURAUD", "GL_ZTEST",
    "GL_ALPHA", "GL_FOG", "GL_TEX_NEAREST", "GL_TEX_BILINEAR",
    "GL_TEX_MIPMAP", "GL_TEX_WRAP_CLAMP", "GL_STRIP_FAN",
)


def record(tag):
    tail = "blk=(0,0):0 p0=(0,0):0,0,0/0,0,0"
    if tag == "NEG_CONTROL":
        return "PASS NEG_CONTROL bad=1 max=255 blk=(2,2):1\n"
    if tag.startswith("RAVE_"):
        return f"PASS {tag} bad=0 max=0 mean=0.00 {tail}\n"
    return f"PASS {tag} hw_kat=0/0 sw_kat=0/0 hw_sw=0/0 {tail}\n"


CLEAN = ("INFO START RaveGlWitness win=64x64\n"
         + "".join(map(record, TAGS))
         + "INFO SUMMARY passed=17 failed=0\n")


class AtiJournalTests(unittest.TestCase):
    def test_clean_and_tolerance_boundaries(self):
        self.assertEqual(len(TAGS), 17)
        boundary = CLEAN.replace("max=0 mean=0.00", "max=9 mean=4.00")
        boundary = boundary.replace("=0/0 ", "=0/12 ").replace("\n", "\r")
        for text in (CLEAN, boundary):
            ok, _, errors = verify_ati_journal(text)
            self.assertTrue(ok, errors)

    def test_missing_and_interrupted(self):
        for tag in TAGS:
            for replacement in ("", f"FAIL {tag} interrupted\n"):
                with self.subTest(tag=tag, replacement=replacement):
                    text = CLEAN.replace(record(tag), replacement)
                    self.assertFalse(verify_ati_journal(text)[0])

    def test_contradictory_pass_records(self):
        # Keep the verdict and summary unchanged to exercise the numeric audit.
        mutations = []
        for tag in TAGS:
            original = record(tag)
            mutations.append(CLEAN.replace(original, original * 2))
            if tag == "NEG_CONTROL":
                mutations.append(CLEAN.replace("bad=1 max=255", "bad=0 max=0"))
            elif tag.startswith("RAVE_"):
                mutations.append(CLEAN.replace(original, original.replace("bad=0", "bad=1")))
            else:
                for key in ("hw_kat", "sw_kat", "hw_sw"):
                    for replacement in ("", f"{key}=1/255"):
                        changed = original.replace(f"{key}=0/0", replacement)
                        mutations.append(CLEAN.replace(original, changed))
        self.assertEqual(len(set(mutations)), 79)
        for i, text in enumerate(mutations):
            with self.subTest(case=i):
                self.assertFalse(verify_ati_journal(text)[0])

    def test_one_run_with_expected_geometry(self):
        start, rest = CLEAN.split("\n", 1)
        for text in (rest, CLEAN.replace("64x64", "32x32"), start + "\n" + CLEAN,
                     CLEAN + CLEAN, CLEAN.replace("INFO SUMMARY",
                        "INFO  SUMMARY passed=0 failed=17\nINFO SUMMARY"),
                     CLEAN.replace("PASS NEG_CONTROL", "INFO  START other\nPASS NEG_CONTROL")):
            with self.subTest(first=text[:100]):
                self.assertFalse(verify_ati_journal(text)[0])
        diagnostic = start + '\nINFO RAVE_ENGINE idx=0 name="SUMMARY"\n' + rest
        self.assertTrue(verify_ati_journal(diagnostic)[0])

    def test_invalid_metrics_or_summary(self):
        for before, after in (
            ("max=0 mean=0.00", "max=10 mean=0.00"),
            ("max=0 mean=0.00", "max=9 mean=4.01"),
            ("mean=0.00", "mean=nan"),
            ("blk=(2,2):1", "blk=(4,4):1"),
            ("blk=(0,0):0", "blk=(0,0):1"),
            ("hw_kat=0/0", "hw_kat=0/13"),
            ("sw_kat=0/0", "sw_kat=0/13"),
            ("hw_sw=0/0", "hw_sw=0/13"),
            ("bad=0", "bad=1 bad=0"),
            ("INFO SUMMARY passed=17 failed=0", ""),
            ("passed=17", "passed=16"),
            ("INFO SUMMARY", "INFO SUMMARY passed=17 failed=0\nINFO SUMMARY"),
        ):
            with self.subTest(after=after):
                text = CLEAN.replace(before, after, 1)
                self.assertFalse(verify_ati_journal(text)[0])


if __name__ == "__main__":
    unittest.main()
