#!/usr/bin/env python3
import argparse
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest


PROJECT = Path(__file__).resolve().parents[1]
OUT = PROJECT / "out"
MAX_ARGS = 2048


class NativeArgsTests(unittest.TestCase):
    def setUp(self):
        temporary = tempfile.TemporaryDirectory(prefix="native-args-", dir=OUT)
        self.addCleanup(temporary.cleanup)
        self.case = Path(temporary.name)
        self.root = self.case / "rootfs"
        work = self.root / "work"
        work.mkdir(parents=True)
        self.host = self.case / "bound file"
        for file in (work / "probe", self.host):
            file.write_bytes(b"not an ELF or script\n")
            file.chmod(0o755)

    def expect_error(self, *args, message, errno=22):
        result = subprocess.run(
            [self.binary, *args], cwd=self.case,
            env={"PATH": "/work", "LC_ALL": "C", "HOME": str(self.case), "TMPDIR": str(self.case)},
            capture_output=True, text=True, errors="replace", timeout=15,
        )
        self.assertEqual(result.returncode, 125, result.stderr)
        self.assertEqual(result.stdout, "", result.stderr)
        self.assertIn(f"cove-linux: {message} (errno {errno})", result.stderr)
        return result.stderr

    def expect_probe(self, *args):
        stderr = self.expect_error(*args, message="cannot execute command", errno=8)
        self.assertIn("command preparation failed: guest command / ELF open/validation", stderr)

    def test_rootfs(self):
        for args in (("-r", self.root), ("-r", "rootfs"), ("--root", "./rootfs"),
                     ("--rootfs", self.root), (f"--rootfs={self.root}",)):
            with self.subTest(args=args):
                self.expect_probe(*args, "--", "/work/probe")

    def test_root_id_rejects_directory_during_guest_lookup(self):
        stderr = self.expect_error("-r", self.root, "-0", "--", "/work",
                                   message="cannot execute command", errno=13)
        self.assertIn("command preparation failed: guest command / guest path resolution", stderr)

    def test_bind(self):
        # A same-path bind still needs its parent directories in the guest.
        self.root.joinpath(*self.host.parent.parts[1:]).mkdir(parents=True)
        for spec, guest in ((str(self.host), self.host), (f"{self.host}:/mapped", "/mapped")):
            for args in (("-b", spec), ("--bind", spec), (f"--bind={spec}",)):
                with self.subTest(args=args):
                    self.expect_probe("-r", self.root, *args, "--", guest)

    def test_cwd(self):
        for args in (("-w", "/work"), ("--cwd", "/work"), ("--cwd=/work",)):
            with self.subTest(args=args):
                self.expect_probe("-r", self.root, *args, "--", "./probe")

    def test_implicit_command_stops_option_parsing(self):
        with self.subTest(command="absolute"):
            self.expect_probe("-r", self.root, "/work/probe", "-w", "/missing", "--kill-on-exit")
        with self.subTest(command="relative"):
            self.expect_probe(f"--rootfs={self.root}", "-0", "-b", f"{self.host}:/work/tool",
                              "--cwd=/work", "./tool", "-c", "two words", "--link2symlink")

    def test_implicit_command_keeps_guest_arguments(self):
        script = self.root / "work" / "script"
        script.write_text("#!/missing\n")
        script.chmod(0o755)
        tail = ("-0", "--bind=/missing", "--kill-on-exit", "--", "two words", "")
        # Shebang expansion adds one argv entry before opening the missing interpreter.
        for argc, errno in ((MAX_ARGS - 1, 2), (MAX_ARGS, 7)):
            padding = ["x"] * (argc - 1 - len(tail))
            for separator in (("--",), ()):
                with self.subTest(argc=argc, separator=separator):
                    self.expect_error("-r", self.root, *separator, "script", *tail, *padding,
                                      message="cannot execute command", errno=errno)

    def test_missing_option_value(self):
        for option in ("-r", "--rootfs", "-w", "--cwd", "-b", "--bind"):
            with self.subTest(option=option):
                self.expect_error(option, message="option requires a value")

    def test_missing_root_or_command(self):
        for args in (("--", "/work/probe"), ("-r", self.root), ("-r", self.root, "--")):
            with self.subTest(args=args):
                self.expect_error(*args, message="rootfs and command are required")

    def test_invalid_paths(self):
        with self.subTest(args=("--rootfs=",)):
            self.expect_error("--rootfs=", "--", "/work/probe", message="invalid rootfs")
        for args in (("--cwd=",), ("-w", "work")):
            with self.subTest(args=args):
                self.expect_error("-r", self.root, *args, "--", "/work/probe",
                                  message="invalid working directory")

    def test_invalid_bind(self):
        for spec in ("", ":/guest", f"{self.host.name}:/guest", f"{self.host}:relative",
                     f"{self.host}:/guest:/other"):
            with self.subTest(spec=spec):
                self.expect_error("-r", self.root, "--bind", spec, "--", "/work/probe",
                                  message="invalid bind")

    def test_unsupported_flags_are_not_noops(self):
        for option in ("--link2symlink", "--kill-on-exit"):
            with self.subTest(option=option):
                self.expect_error("-r", self.root, option, "--", "/work/probe", message="unknown option")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description="Test the native cove-linux argument parser")
    parser.add_argument("binary", type=Path)
    NativeArgsTests.binary = parser.parse_args().binary.resolve()
    if not NativeArgsTests.binary.is_file():
        parser.error("missing binary: " + str(NativeArgsTests.binary))
    if PROJECT not in OUT.resolve().parents:
        parser.error("refusing output directory outside the project")
    OUT.mkdir(exist_ok=True)
    unittest.main(argv=[sys.argv[0]], verbosity=2)
