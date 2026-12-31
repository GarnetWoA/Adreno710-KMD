import json
import os
from pathlib import Path
import sys
import tempfile
import unittest
from unittest import mock

sys.path.insert(0, str(Path(__file__).parent))
import catalog as c
import phone_tests as p

W = "drivers/garnet-wddm/"


class Choose(unittest.TestCase):
    def parts(self, changed, files=(), old=(), new=(), inf=False, diff=""):
        return p.choose(changed, list(files), list(old), list(new), inf, diff)[0]

    def test_only_the_version(self):
        self.assertEqual(self.parts(["garnetwddm.inf"]), [])

    def test_screen_only(self):
        self.assertEqual(self.parts([p.SYS], [W + "vidpn.c", W + "flip_swap.h"]), [])

    def test_kernel(self):
        self.assertEqual(self.parts([p.SYS], [W + "vidpn.c", W + "kmd.c"]), ["kernel"])

    def test_flag_without_source(self):
        self.assertEqual(self.parts([p.SYS], [], ["refresh", "temperature"], ["refresh", "ifpc-a"]), ["kernel"])
        self.assertEqual(self.parts([p.SYS], [], [], ["temperature"]), ["kernel", "temp"])

    def test_unexplained_sys_and_unknown_file(self):
        self.assertEqual(self.parts([p.SYS]), ["kernel"])
        self.assertEqual(self.parts(["new.dll"]), ["kernel"])

    def test_user_mode(self):
        self.assertEqual(self.parts(["amdgpu_wddm_vkd3d.dll"]), ["d3d12"])
        self.assertEqual(self.parts(["libvulkan_freedreno.dll"]), ["d3d11", "d3d12", "turnip"])

    def test_reset_note(self):
        self.assertTrue(p.choose([p.SYS], [W + "exec.c"], [], [], False, "+ ex_reset(x);")[1])

    def test_outside(self):
        for name in ("phone/kmd.ps1", "test_full.c", "refresh_fake.h", "build.sh"):
            self.assertTrue(p.OUTSIDE.search(W + name), name)
        for name in ("kmd.c", "refresh.h", "mmu.h", "flip_swap.h"):
            self.assertFalse(p.OUTSIDE.search(W + name), name)


class Risks(unittest.TestCase):
    def test_files(self):
        for name in ("drivers/garnet-gpu/hw_a710.c", W + "exec.c", W + "mmu.h", "drivers/garnet-gmuboot/a.c"):
            self.assertTrue(p.risks([name], [], []), name)
        for name in (W + "vidpn.c", W + "kmd.c", W + "refresh.h", "drivers/garnet-gpu/keep_log.h"):
            self.assertFalse(p.risks([name], [], []), name)

    def test_flags(self):
        self.assertEqual(p.risks([], ["temperature"], ["ifpc-a"]), ["flag ifpc-a"])
        self.assertEqual(p.risks([], [], ["redirect"]), [])
        self.assertFalse(p.risks([], ["temperature"], []))
        self.assertTrue(p.risks([], [], []))  # unexplained binary


class Gate(unittest.TestCase):
    changed = [W + "exec.c"]

    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        root = Path(tmp.name)
        for patch in (mock.patch.object(c, "ROOT", root), mock.patch.object(c, "STORE", root / "m"),
                      mock.patch.object(p, "sources", lambda old, new: self.changed),
                      mock.patch.dict(os.environ)):
            patch.start()
            self.addCleanup(patch.stop)
        os.environ.pop("WHY", None)
        os.environ.pop("REVIEW", None)
        (root / "m").mkdir()
        for n, tests, sys_hash in ((1, p.FULL, "a"), (2, "UNKNOWN", "b"), (3, "UNKNOWN", "b"), (4, "UNKNOWN", "a")):
            (root / f"v{n}").mkdir()
            (root / "m" / f"full-0.0.{n}.0.json").write_text(json.dumps(dict(
                version=f"0.0.{n}.0", package=f"v{n}", tests=tests, artifacts={p.SYS: sys_hash}, args=[], source="x")))
        self.root = root

    def verdict(self, n, text):
        (self.root / f"v{n}.tests").mkdir(exist_ok=True)
        (self.root / f"v{n}.tests" / "review.md").write_text(text)

    def test_full_needs_reason(self):
        with self.assertRaises(SystemExit):
            p.gate(self.root / "v4", "full")
        os.environ["WHY"] = "before Stable"
        p.gate(self.root / "v4", "full")

    def test_review(self):
        for text in (None, "", "VERDICT: FIX\n", "looks fine\nVERDICT: PASS\n"):
            if text is not None:
                self.verdict(2, text)
            with self.assertRaises(SystemExit):
                p.gate(self.root / "v2", "quick")
        self.verdict(2, "VERDICT: PASS\n")
        p.gate(self.root / "v2", "quick")
        p.gate(self.root / "v3", "quick")  # same miniport as the reviewed one

    def test_rollback_needs_no_review(self):
        f = self.root / "m" / "full-0.0.2.0.json"
        f.write_text(json.dumps({**json.loads(f.read_text()), "tests": p.FULL}))
        p.gate(self.root / "v2", "quick")

    def test_screen_change_needs_no_review(self):
        self.changed = [W + "vidpn.c"]
        p.gate(self.root / "v2", "quick")

    def test_same_miniport_or_skip(self):
        p.gate(self.root / "v4", "quick")
        os.environ["REVIEW"] = "skip"
        p.gate(self.root / "v2", "quick")


if __name__ == "__main__":
    unittest.main()
