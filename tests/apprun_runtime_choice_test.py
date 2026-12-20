#!/usr/bin/env python3
"""packaging/linux/AppRun's choice between the host's libstdc++ and the bundled one.

Runs the real AppRun in a scratch tree whose usr/bin/AetherSDR only prints the
LD_LIBRARY_PATH it was given. The libstdc++ files are stand-ins: an ELF header
for the class and machine AppRun reads, and the GLIBCXX_3.4.N names it greps.
A stub ldconfig on PATH plays the system cache. The loader searches inherited
LD_LIBRARY_PATH entries before that cache, so a copy found there is the one the
choice must be measured against. No sockets.

APPRUN=<path> runs another AppRun against the same cases.
"""
from __future__ import annotations

import os
import platform
import shutil
import stat
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

APPRUN = Path(os.environ.get("APPRUN") or
              Path(__file__).resolve().parents[1] / "packaging/linux/AppRun")
MACHINES = {"x86_64": (62, "x86-64"), "aarch64": (183, "AArch64")}
BUNDLED_LEVEL = 36   # GCC 16.2's libstdc++ defines up to GLIBCXX_3.4.36


def fake_libstdcxx(path: Path, level: int, elf_class: int = 2) -> Path:
    machine = MACHINES[platform.machine()][0]
    header = bytearray(64)
    header[0:4] = b"\x7fELF"
    header[4] = elf_class
    header[5] = 1                                   # little-endian
    header[18:20] = machine.to_bytes(2, "little")
    names = b"".join(b"GLIBCXX_3.4.%d\0" % n for n in range(20, level + 1))
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_bytes(bytes(header) + names)
    return path


@unittest.skipUnless(sys.platform.startswith("linux") and platform.machine() in MACHINES,
                     "AppRun is for x86_64 and aarch64 Linux")
class AppRunChoiceTest(unittest.TestCase):
    def setUp(self):
        temporary = tempfile.TemporaryDirectory()
        self.addCleanup(temporary.cleanup)
        self.base = Path(temporary.name)
        self.tree = self.base / "tree"
        (self.tree / "usr/bin").mkdir(parents=True)
        shutil.copy(APPRUN, self.tree / "AppRun")
        app = self.tree / "usr/bin/AetherSDR"
        app.write_text('#!/bin/sh\nprintf "%s\\n" "${LD_LIBRARY_PATH-<unset>}"\n')
        for script in (self.tree / "AppRun", app):
            script.chmod(script.stat().st_mode | stat.S_IXUSR)
        self.bundled = self.tree / "usr/optional/libstdc++"
        fake_libstdcxx(self.bundled / "libstdc++.so.6", BUNDLED_LEVEL)
        self.bin = self.base / "bin"
        self.bin.mkdir()

    def cache(self, level: int) -> None:
        """Make the stub ldconfig report a system libstdc++ at GLIBCXX_3.4.<level>."""
        lib = fake_libstdcxx(self.base / "system" / "libstdc++.so.6", level)
        tag = MACHINES[platform.machine()][1]
        ldconfig = self.bin / "ldconfig"
        ldconfig.write_text("#!/bin/sh\n"
                            f"printf '\\tlibstdc++.so.6 (libc6,{tag}) => %s\\n' '{lib}'\n")
        ldconfig.chmod(0o755)

    def run_apprun(self, inherited: str | None) -> str:
        env = {"PATH": f"{self.bin}:/usr/bin:/bin", "AETHER_APPRUN_DEBUG": "1"}
        if inherited is not None:
            env["LD_LIBRARY_PATH"] = inherited
        done = subprocess.run([str(self.tree / "AppRun")], env=env, capture_output=True,
                              text=True, timeout=30)
        self.assertEqual(done.returncode, 0, done.stderr)
        return done.stdout.strip()

    def test_older_system_runtime_takes_the_bundled_one(self):
        self.cache(30)
        self.assertEqual(self.run_apprun(None), str(self.bundled))

    def test_newer_system_runtime_is_used(self):
        self.cache(37)
        self.assertEqual(self.run_apprun(None), "<unset>")

    def test_newer_inherited_runtime_is_kept_over_an_older_system_one(self):
        self.cache(30)
        newer = fake_libstdcxx(self.base / "newer" / "libstdc++.so.6", 37).parent
        self.assertEqual(self.run_apprun(str(newer)), str(newer))

    def test_older_inherited_runtime_gets_the_bundled_one_ahead_of_it(self):
        self.cache(37)
        older = fake_libstdcxx(self.base / "conda" / "libstdc++.so.6", 29).parent
        self.assertEqual(self.run_apprun(str(older)), f"{self.bundled}:{older}")

    def test_inherited_entries_without_a_runtime_are_kept_and_passed_over(self):
        self.cache(37)
        empty = self.base / "plugins"
        empty.mkdir()
        self.assertEqual(self.run_apprun(f"{empty}:/nonexistent"), f"{empty}:/nonexistent")

    def test_a_runtime_for_another_machine_is_passed_over(self):
        self.cache(30)
        lib32 = fake_libstdcxx(self.base / "lib32" / "libstdc++.so.6", 40, elf_class=1).parent
        self.assertEqual(self.run_apprun(str(lib32)), f"{self.bundled}:{lib32}")

    def test_an_inherited_bundled_entry_is_dropped(self):
        self.cache(37)
        stale = fake_libstdcxx(self.base / "old/usr/optional/libstdc++" / "libstdc++.so.6", 36).parent
        keep = self.base / "keep"
        keep.mkdir()
        self.assertEqual(self.run_apprun(f"{stale}:{keep}"), str(keep))


if __name__ == "__main__":
    unittest.main()
