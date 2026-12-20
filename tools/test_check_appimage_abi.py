#!/usr/bin/env python3
"""check_appimage_abi.py's glibc floor, from injected readelf reports.

GLIBC_ABI_DT_RELR carries no release number. The checker once read it as
version zero, so an ELF linked with -z pack-relative-relocs, which needs
glibc 2.36, passed a 2.35 floor. Where this machine's compiler can link
such an ELF, one real file is checked too. No sockets.
"""
from __future__ import annotations

import contextlib
import io
import shutil
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

import check_appimage_abi as abi

ELF = b"\x7fELF" + bytes(60)


class GlibcFloorTest(unittest.TestCase):
    def setUp(self):
        temporary = tempfile.TemporaryDirectory()
        self.addCleanup(temporary.cleanup)
        self.root = Path(temporary.name) / "AppDir"
        optional = self.root / abi.OPTIONAL
        optional.mkdir(parents=True)
        for name in abi.RUNTIME:
            (optional / name).write_bytes(ELF)
        for name in abi.LICENSES:
            (optional / name).write_text("license\n")
        (self.root / "usr/bin").mkdir(parents=True)
        self.app = self.root / "usr/bin/AetherSDR"
        self.app.write_bytes(ELF)
        self.reports: dict[str, tuple[set[str], dict[str, set[str]]]] = {}
        real = abi.read_versions
        self.addCleanup(setattr, abi, "read_versions", real)
        abi.read_versions = lambda path: self.reports.get(path.name, (set(), {}))

    def check(self, needs: set[str], floor: str) -> tuple[int, str]:
        self.reports["AetherSDR"] = (set(), {"libc.so.6": needs})
        out, err = io.StringIO(), io.StringIO()
        with contextlib.redirect_stdout(out), contextlib.redirect_stderr(err):
            code = abi.main([str(self.root), "--max-glibc", floor])
        return code, out.getvalue() + err.getvalue()

    def test_numbered_versions_against_the_floor(self):
        self.assertEqual(self.check({"GLIBC_2.2.5", "GLIBC_2.34"}, "2.35")[0], 0)
        code, text = self.check({"GLIBC_2.2.5", "GLIBC_2.36"}, "2.35")
        self.assertEqual(code, 1)
        self.assertIn("needs GLIBC_2.36 from libc.so.6, above the 2.35 floor", text)

    def test_dt_relr_needs_glibc_2_36(self):
        code, text = self.check({"GLIBC_ABI_DT_RELR", "GLIBC_2.2.5", "GLIBC_2.34"}, "2.35")
        self.assertEqual(code, 1, text)
        self.assertIn("needs GLIBC_ABI_DT_RELR (glibc 2.36) from libc.so.6, above the 2.35 floor",
                      text)
        code, text = self.check({"GLIBC_ABI_DT_RELR", "GLIBC_2.2.5", "GLIBC_2.34"}, "2.36")
        self.assertEqual(code, 0, text)
        self.assertIn("nothing needs more than glibc 2.36", text)

    def test_an_unknown_unnumbered_version_is_refused(self):
        code, text = self.check({"GLIBC_ABI_SOMETHING_NEW", "GLIBC_2.17"}, "2.99")
        self.assertEqual(code, 1, text)
        self.assertIn("needs GLIBC_ABI_SOMETHING_NEW from libc.so.6, and this check does not know",
                      text)

    @unittest.skipUnless(sys.platform.startswith("linux") and shutil.which("cc")
                         and shutil.which("readelf"), "needs cc and readelf on Linux")
    def test_a_real_dt_relr_elf(self):
        build = Path(self.root.parent) / "relr"
        build.mkdir()
        (build / "probe.c").write_text(
            "#include <stdio.h>\nstatic const char *p[] = {\"a\", \"b\"};\n"
            "int main(int c, char **v) { (void)v; puts(p[c & 1]); return 0; }\n")
        made = subprocess.run(["cc", "-O2", "-fPIE", "-pie", "-Wl,-z,pack-relative-relocs",
                               "-o", str(build / "probe"), str(build / "probe.c")],
                              capture_output=True, text=True)
        if made.returncode != 0:
            self.skipTest(f"this toolchain cannot link DT_RELR: {made.stderr.strip()[:200]}")
        abi.read_versions = type(self).real_read_versions
        _, needed = abi.read_versions(build / "probe")
        if "GLIBC_ABI_DT_RELR" not in set().union(*needed.values()):
            self.skipTest("the linker did not emit a GLIBC_ABI_DT_RELR requirement")
        for name in abi.RUNTIME:
            (self.root / abi.OPTIONAL / name).unlink()
            shutil.copy(build / "probe", self.root / abi.OPTIONAL / name)
        self.app.unlink()
        shutil.copy(build / "probe", self.app)
        out, err = io.StringIO(), io.StringIO()
        with contextlib.redirect_stdout(out), contextlib.redirect_stderr(err):
            code = abi.main([str(self.root), "--max-glibc", "2.35"])
        self.assertEqual(code, 1, out.getvalue() + err.getvalue())
        self.assertIn("usr/bin/AetherSDR needs GLIBC_ABI_DT_RELR (glibc 2.36)", err.getvalue())


GlibcFloorTest.real_read_versions = staticmethod(abi.read_versions)

if __name__ == "__main__":
    unittest.main()
