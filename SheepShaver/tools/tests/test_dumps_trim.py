import importlib.util, json, os, tempfile, time, unittest

spec = importlib.util.spec_from_file_location("dumps_trim", os.path.join(os.path.dirname(os.path.dirname(__file__)), "core", "dumps-trim.py"))
dt = importlib.util.module_from_spec(spec); spec.loader.exec_module(dt)
MB = 1024 * 1024
NOW = time.time()


def mk(root, rel, size, age_days):
    p = os.path.join(root, rel); os.makedirs(os.path.dirname(p), exist_ok=True)
    with open(p, "wb") as f:
        f.truncate(size)
    t = NOW - age_days * 86400; os.utime(p, (t, t)); return p


def fake_run(open_issues=(), closed=(), docs=(), fail=False):
    def run(cmd):
        if fail:
            raise RuntimeError("gh down")
        if cmd[0] == "gh" and cmd[2] == "list":
            return json.dumps([{"number": 1, "body": b, "comments": []} for b in open_issues])
        if cmd[0] == "gh":
            return json.dumps({"state": "CLOSED" if int(cmd[3]) in closed else "OPEN"})
        if cmd[0] == "git":
            if any(d in cmd for d in docs):
                return ""
            raise dt.CmdError("git failed:", 1)
        raise AssertionError(cmd)
    return run


class T(unittest.TestCase):
    def setUp(self):
        self.td = tempfile.TemporaryDirectory(); self.d = self.td.name
    def tearDown(self):
        self.td.cleanup()
    def plan(self, **kw):
        argv = kw.pop("argv", "")
        return dt.plan(self.d, dt.Oracle(".", fake_run(**kw)), NOW, argv=argv)

    def test_closed_issue_old_trimmed_small_and_text_kept(self):
        mk(self.d, "i2604-x/a.dsk", 60 * MB, 10)
        mk(self.d, "i2604-x/run.log", 60 * MB, 10)
        mk(self.d, "i2604-x/small.bin", MB, 10)
        c, p, _ = self.plan(closed=[2604])
        self.assertEqual([os.path.basename(x[1]) for x in c], ["a.dsk"])

    def test_open_issue_blocks(self):
        mk(self.d, "i2604-x/a.dsk", 60 * MB, 40)
        c, p, _ = self.plan(open_issues=["see dumps/i2604-x"], closed=[2604])
        self.assertFalse(c); self.assertIn("open issue", p[0][2])

    def test_docs_reference_blocks(self):
        mk(self.d, "i2604-x/a.dsk", 60 * MB, 40)
        c, p, _ = self.plan(closed=[2604], docs=["i2604-x"])
        self.assertFalse(c)

    def test_gh_failure_fails_closed(self):
        mk(self.d, "i2604-x/a.dsk", 60 * MB, 40)
        c, p, _ = self.plan(fail=True)
        self.assertFalse(c); self.assertIn("fail closed", p[0][2])

    def test_age_rules(self):
        mk(self.d, "i1-old/a.dsk", 60 * MB, 31)
        mk(self.d, "nolink-mid/a.dsk", 60 * MB, 10)
        mk(self.d, "i3-young/a.dsk", 60 * MB, 3)
        mk(self.d, "i5-open/a.dsk", 60 * MB, 10)
        c, p, _ = self.plan(closed=[3])
        self.assertEqual({x[0] for x in c}, {"i1-old"})

    def test_fresh_file_and_argv_skipped(self):
        mk(self.d, "i1-a/new.dsk", 60 * MB, 0.1)
        mk(self.d, "i1-b/a.dsk", 60 * MB, 40)
        c, _, _ = self.plan(argv="qemu -drive file=%s/i1-b/a.dsk" % self.d)
        self.assertFalse(c)

    def test_readme_linkage(self):
        mk(self.d, "misc/a.dsk", 60 * MB, 10)
        with open(os.path.join(self.d, "misc", "README.md"), "w") as f:
            f.write("Refs #77\n")
        old = NOW - 10 * 86400
        os.utime(os.path.join(self.d, "misc", "README.md"), (old, old))
        c, _, _ = self.plan(closed=[77])
        self.assertEqual(len(c), 1)

    def test_apply_writes_manifest_then_deletes(self):
        p = mk(self.d, "i1-old/a.dsk", 60 * MB, 40)
        c, _, _ = self.plan()
        freed, fails = dt.apply(self.d, c, "20261026", "t")
        self.assertEqual(freed, sum(x[2] for x in c)); self.assertFalse(os.path.exists(p))
        line = open(os.path.join(self.d, "TRIM-20261026.txt")).read().splitlines()[1]
        self.assertTrue(line.endswith(p)); self.assertEqual(len(line.split("\t")[1]), 16)

    def test_permission_denied_not_fatal(self):
        mk(self.d, "i1-old/a.dsk", 60 * MB, 40)
        sub = os.path.join(self.d, "i1-old", "locked"); os.makedirs(sub); os.chmod(sub, 0)
        try:
            c, _, errs = self.plan()
            self.assertEqual(len(c), 1)
        finally:
            os.chmod(sub, 0o700)


if __name__ == "__main__":
    unittest.main()
