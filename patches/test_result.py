import io
import json
import os
import subprocess
import sys
import tempfile
import unittest
from argparse import Namespace
from pathlib import Path
from unittest import mock

sys.path.insert(0, str(Path(__file__).resolve().parent))
import catalog as c
import result as r


class Result(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.root = Path(tmp.name)
        self.store = self.root / "m"
        for name, value in (("ROOT", self.root), ("STORE", self.store), ("LOG", "log.md")):
            p = mock.patch.object(c, name, value)
            p.start()
            self.addCleanup(p.stop)
        (self.root / "log.md").write_text("# Log\n\n- 2026-12-25 WDDM 0.0.7.0 full (`x…`): old; compared with 0.0.8.0. Boot: pending.\n")
        for n, status in ((7, "Stable"), (8, "Testing")):
            pkg = self.root / f"v{n}"
            pkg.mkdir()
            (pkg / "garnetwddm.inf").write_text(f"DriverVer=12/24/2026,0.0.{n}.0\n")
            (pkg / "garnetwddm.sys").write_bytes(b"sys%d" % n)
            (pkg / "SHA256SUMS").write_text("".join(f"{c.sha(p)}  {p.name}\n" for p in sorted(pkg.iterdir())))
            row = c.record(pkg, "full")
            row.update(status=status, args=["refresh"], dependencies={"umd": "umd1"})
            c.save(self.store / f"{n}.json", row)
        live = self.root / "v8.tests/live"
        live.mkdir(parents=True)
        (live / "log.txt").touch()

    def run_cmd(self, func, body, **kw):
        base = dict(version="0.0.8.0", boot="now", tests=None, evidence=None, issues=None, stable=False)
        with mock.patch("sys.stdin", io.StringIO(body)), mock.patch("sys.stdout", io.StringIO()):
            func(Namespace(**(base | kw)))

    def row(self, n):
        return json.loads((self.store / f"{n}.json").read_text())

    def log(self):
        return (self.root / "log.md").read_text()

    def test_new_then_done_touches_only_its_entry(self):
        first = self.log().splitlines()[2]
        self.run_cmd(r.new, "a `b`\n$(c)\n")
        self.assertIn("a `b` $(c) Boot: pending.", self.log())
        self.run_cmd(r.done, "PASS.", evidence="v8.tests/live")
        lines = self.log().splitlines()
        self.assertEqual(lines[2], first)
        self.assertTrue(lines[3].endswith("Boot now, `v8.tests/live`: PASS."))
        self.run_cmd(r.done, "second.", boot="later")
        self.assertTrue(self.log().endswith("PASS. Boot later: second.\n"))
        self.assertEqual(self.row(8)["status"], "Testing")
        self.assertEqual(self.row(8)["evidence"], "v8.tests/live")

    def test_stable_moves_the_old_one_to_rollback(self):
        self.run_cmd(r.new, "x.")
        self.run_cmd(r.done, "full run ALL PASS.", tests="full ALL PASS", evidence="v8.tests/live", stable=True)
        self.assertEqual((self.row(7)["status"], self.row(8)["status"]), ("Rollback", "Stable"))

    def test_refused_stable_changes_nothing(self):
        self.run_cmd(r.new, "x.")
        before = self.log(), self.row(7), self.row(8)
        with self.assertRaises(ValueError):
            self.run_cmd(r.done, "quick PASS.", tests="quick", evidence="v8.tests/live", stable=True)
        self.assertEqual(before, (self.log(), self.row(7), self.row(8)))

    def test_refusals(self):
        for func, kw in ((r.done, {}), (r.new, {"version": "0.0.7.0"}), (r.new, {"version": "0.0.9.0"}),
                         (r.done, {"version": "0.0.7.0", "evidence": "missing"})):
            before = self.log()
            with self.assertRaises(SystemExit):
                self.run_cmd(func, "x", **kw)
            self.assertEqual(before, self.log())


if __name__ == "__main__":
    unittest.main()
