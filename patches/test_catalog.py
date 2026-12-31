import hashlib
import json
import tempfile
import unittest
from unittest.mock import patch
from pathlib import Path
import sys

sys.path.insert(0, str(Path(__file__).parent))
import catalog as c


class Package(unittest.TestCase):
    def test_umd_programs_bound_to_package(self):
        for name in ("umd_test.exe", "umd_rt_test.exe", "rt_test.exe"):
            (self.pkg.parent / name).write_bytes(b"test")
        row = c.record(self.pkg, "full")
        row["dependencies"] = {"umd": str(self.pkg.parent), "programs": c.programs(self.pkg.parent)}
        self.assertEqual(c.test_dir(row), self.pkg.parent)
        (self.pkg.parent / "rt_test.exe").write_bytes(b"changed")
        with self.assertRaises(ValueError):
            c.test_dir(row)

    def test_missing_and_reused_versions(self):
        with self.assertRaises(ValueError):
            c.coverage([], {self.pkg})
        row = c.record(self.pkg, "full")
        with self.assertRaises(ValueError):
            c.coverage([dict(row, legacy=True), dict(row, package="other")], set())

    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        log = Path(tmp.name) / "boot.log"
        log.touch()
        self.enterContext(patch.object(c, "LOG", str(log)))
        self.pkg = Path(tmp.name) / "v99"
        self.pkg.mkdir()
        (self.pkg / "garnetwddm.inf").write_text("DriverVer=12/24/2026,0.0.99.0\n")
        (self.pkg / "garnetwddm.sys").write_bytes(b"test")
        self.sums = self.pkg / "SHA256SUMS"
        self.sums.write_text("".join(f"{hashlib.sha256(p.read_bytes()).hexdigest()}  {p.name}\n"
                                     for p in self.pkg.iterdir()))

    def test_hash_and_version(self):
        self.assertEqual(c.version(self.pkg), ("12/24/2026", "0.0.99.0"))
        self.assertIn("garnetwddm.sys", c.artifacts(self.pkg))
        (self.pkg / "garnetwddm.sys").write_bytes(b"changed")
        with self.assertRaises(ValueError):
            c.artifacts(self.pkg)

    def test_extra_file_or_unsafe_entry(self):
        extra = self.pkg / "unlisted"
        extra.touch()
        with self.assertRaises(ValueError):
            c.artifacts(self.pkg)
        extra.unlink()
        self.sums.write_text(self.sums.read_text() + "0"*64 + "  ../outside\n")
        with self.assertRaises(ValueError):
            c.artifacts(self.pkg)

    def test_missing_provenance_never_stable(self):
        row = c.record(self.pkg, "full")
        self.assertEqual(row["status"], "Testing")
        self.assertEqual(row["source"], "UNKNOWN")
        row["status"] = "Stable"
        with self.assertRaises(ValueError):
            c.check(row, self.pkg)

    def test_no_overwrite(self):
        p = self.pkg.parent / "m.json"
        c.save(p, {"a": 1})
        with self.assertRaises(FileExistsError):
            c.save(p, {"a": 2})
        self.assertEqual(json.loads(p.read_text()), {"a": 1})

    def test_empty_directory_is_not_stability_evidence(self):
        row = c.record(self.pkg, "full")
        row.update(status="Stable", tests="full ALL PASS", evidence=str(self.pkg.parent))
        with self.assertRaises(ValueError):
            c.check(row, self.pkg)


if __name__ == "__main__":
    unittest.main()
