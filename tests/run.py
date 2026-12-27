#!/usr/bin/env python3
import argparse
import os
from pathlib import Path, PurePosixPath
import re
import select
import shutil
import subprocess
import sys
import tempfile
import unittest


PROJECT = Path(__file__).resolve().parents[1]
OUT = PROJECT / "out"
OPTIONS = None


def fixture_path(root, guest):
    root = Path(root).resolve()
    out = OUT.resolve()
    if root == Path("/") or root == out or not root.is_relative_to(out):
        raise ValueError("fixture root must be a private directory below project out/")
    path = PurePosixPath(guest)
    if not path.is_absolute() or ".." in path.parts:
        raise ValueError("fixture guest paths must be absolute and contain no '..'")
    target = root.joinpath(*path.parts[1:])
    if not target.resolve().is_relative_to(root):
        raise ValueError("fixture path escapes its root")
    return target


def copy_fixture(source, root, guest):
    target = fixture_path(root, guest)
    target.parent.mkdir(parents=True, exist_ok=True)
    shutil.copyfile(source, target)
    target.chmod(0o755)
    return target


class CoveTests(unittest.TestCase):
    @classmethod
    def command(cls, args, *, cwd=None, env=None, timeout=None):
        return subprocess.run(
            [str(arg) for arg in args], cwd=cwd or cls.work,
            env=env or cls.environment, capture_output=True, text=True,
            errors="replace", timeout=timeout or OPTIONS.timeout,
        )

    @classmethod
    def setUpClass(cls):
        cls.binary = OPTIONS.binary.resolve()
        if not cls.binary.is_file():
            raise RuntimeError("missing " + str(cls.binary) + "; run python3 build.py first")
        temporary = tempfile.TemporaryDirectory(prefix="tests-", dir=OUT)
        cls.addClassCleanup(temporary.cleanup)
        cls.work = Path(temporary.name)
        cls.environment = {
            "PATH": os.environ.get("PATH", "/usr/bin:/bin"),
            "LC_ALL": "C", "LANG": "C", "HOME": str(cls.work), "TMPDIR": str(cls.work),
        }
        cls.busybox = Path("/bin/busybox")
        header = cls.busybox.read_bytes()[:64]
        if header[:6] != b"\x7fELF\x02\x01" or header[18:20] != b"\xb7\x00":
            raise RuntimeError("/bin/busybox must be a little-endian ELF64 AArch64 binary")
        result = cls.command(["readelf", "-lW", cls.busybox])
        if result.returncode:
            raise RuntimeError("readelf failed: " + result.stderr)
        match = re.search(r"\[Requesting program interpreter:\s*([^\]]+)\]", result.stdout)
        if not match:
            raise RuntimeError("/bin/busybox has no PT_INTERP; dynamic BusyBox coverage is required")
        cls.interpreter_guest = match.group(1).strip()
        cls.interpreter = Path(cls.interpreter_guest)
        if not cls.interpreter.is_absolute() or not cls.interpreter.is_file():
            raise RuntimeError("missing PT_INTERP file: " + cls.interpreter_guest)

        cls.probe = cls.build_probe("probe")
        gate = cls.command([cls.binary, "--check"])
        cls.guest_backend_unavailable = (
            gate.returncode == 125 and not gate.stdout and
            gate.stderr == "cove-linux: seccomp/SIGSYS round-trip unavailable; guest not started (errno 38)\\n"
        )

    def require_guest_backend(self):
        if self.guest_backend_unavailable:
            self.skipTest("outer PRoot converts the seccomp SIGSYS trap to ENOSYS; no guest ran")

    @classmethod
    def build_probe(cls, name, sources=None, ldflags=()):
        target = cls.work / name
        if sources is None:
            sources = (f"tests/{name}.c", f"tests/{name}_start.S")
        objects, commands = [], []
        for source in sources:
            path = PROJECT / source
            obj = cls.work / (name + "-" + path.stem + ".o")
            flags = ["-g", "-fno-pie", "-mgeneral-regs-only"]
            if path.suffix == ".c":
                flags += ["-std=c11", "-O2", "-Wall", "-Wextra", "-Werror", "-ffreestanding",
                          "-fno-builtin", "-fno-stack-protector", "-fno-unwind-tables",
                          "-fno-asynchronous-unwind-tables", "-I", PROJECT / "src"]
            commands.append([OPTIONS.cc, *flags, "-c", path, "-o", obj])
            objects.append(obj)
        commands.append([OPTIONS.cc, *objects, "-nostdlib", "-static", "-no-pie",
                         "-Wl,-e,_start", "-Wl,-z,noexecstack", *ldflags, "-o", target])
        for command in commands:
            result = cls.command(command, timeout=120)
            if result.returncode:
                raise RuntimeError("probe compiler command failed: " + repr([str(arg) for arg in command]) + "\n" + result.stderr)
        return target

    def setUp(self):
        temporary = tempfile.TemporaryDirectory(prefix="case-", dir=self.work)
        self.addCleanup(temporary.cleanup)
        self.case = Path(temporary.name)
        self.root = self.case / "rootfs"
        for guest in ("/bin", "/data/sub/deep", "/dev", "/work", "/tmp", "/mnt/bind"):
            fixture_path(self.root, guest).mkdir(parents=True, exist_ok=True)
        copy_fixture(self.busybox, self.root, "/bin/busybox")
        copy_fixture(self.interpreter, self.root, self.interpreter_guest)
        copy_fixture(self.probe, self.root, "/bin/probe")
        fixture_path(self.root, "/dev/null").write_bytes(b"null-placeholder")
        fixture_path(self.root, "/data/message").write_text("guest-data\n")
        fixture_path(self.root, "/data/sub/message").write_text("symlink-parent\n")
        fixture_path(self.root, "/message").write_text("root-data\n")
        fixture_path(self.root, "/data/absolute-link").symlink_to("/data/message")
        fixture_path(self.root, "/data/jump").symlink_to("/data/sub/deep", target_is_directory=True)
        self.outside = self.case / "message"
        self.outside.write_text("outside-root\n")

    def launch(self, *guest_args, cwd=None, binds=(), env=None, short_root=False, null_bind=False,
               root_id=False):
        command = [self.binary, "-r" if short_root else "--root", self.root]
        if root_id:
            command.append("--root-id")
        for host, guest in binds:
            command.extend(["--bind", str(host) + ":" + guest])
        if null_bind:
            command.extend(["--bind", "/dev/null:/dev/null"])
        if cwd is not None:
            command.extend(["--cwd", cwd])
        command.extend(["--", *guest_args])
        environment = dict(self.environment)
        if env:
            environment.update(env)
        return self.command(command, cwd=self.case, env=environment)

    def shell(self, script, **kwargs):
        kwargs.setdefault("null_bind", True)
        return self.launch("/bin/busybox", "sh", "-c", script, **kwargs)

    def expect(self, result, stdout="", status=0):
        gate = "cove-linux: seccomp/SIGSYS round-trip unavailable; guest not started (errno 38)" + chr(10)
        if status != 125 and result.returncode == 125 and result.stderr == gate:
            self.skipTest("outer PRoot converts seccomp SIGSYS to ENOSYS; guest did not run")
        self.assertEqual(result.returncode, status, msg="stdout=" + repr(result.stdout) + "\nstderr=" + repr(result.stderr))
        self.assertEqual(result.stdout, stdout, msg="stderr=" + repr(result.stderr))

    def test_help(self):
        result = self.command([self.binary, "--help"])
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertIn("--root", result.stdout + result.stderr)

    def test_backend_check_matches_independent_probe(self):
        probe = self.command([self.build_probe("seccomp_probe")])
        self.assertIn(probe.returncode, (0, 1, 2), (probe.stdout, probe.stderr))
        check = self.command([self.binary, "--check"])
        guest = self.launch("/bin/busybox", "echo", "guest-entered")
        if probe.returncode == 0:
            self.assertIn("SIGSYS handler reached", probe.stdout)
            self.assertIn("getpid result=12345", probe.stdout)
            self.assertEqual(check.returncode, 0, check.stderr)
            self.assertIn("SIGSYS round-trip OK", check.stdout + check.stderr)
            self.expect(guest, "guest-entered\n")
        else:
            for result in (check, guest):
                self.expect(result, status=125)
                self.assertIn("seccomp/SIGSYS", result.stderr)
            self.assertEqual(guest.stderr, check.stderr)

    def test_resume_without_inherited_backend_is_rejected(self):
        result = self.command([self.binary, "--resume", "--root", self.root,
                               "--exec", "/bin/busybox", "--", "/bin/busybox", "echo", "guest-entered"], cwd=self.root)
        self.expect(result, status=125)
        self.assertIn("seccomp/SIGSYS", result.stderr)

    def test_root_id_resume_refuses_missing_private_anchors(self):
        result = self.command([self.binary, "--resume", "--root-id", "--root", self.root,
                               "--", "/bin/busybox", "true"], cwd=self.root)
        self.expect(result, status=125)
        self.assertIn("resume requires inherited", result.stderr)

    def test_root_id_resume_requires_root_and_cwd_fd_as_a_pair(self):
        result = self.command([self.binary, "--resume", "--root-id", "--program-fd", "5",
                               "--exec", "/bin/tool", "--root-fd", "3",
                               "--", "/bin/busybox", "true"], cwd=self.root)
        self.expect(result, status=125)
        self.assertIn("invalid launcher resume state", result.stderr)

    def test_supervision(self):
        probe = self.build_probe("supervise", ("tests/supervise_check.c", "src/start.S",
                                               "src/runtime.c", "src/supervise.c"))
        self.expect(self.command([probe, "echo hello; exit 23"]), "hello\n", 23)
        for cancel in (False, True):
            with self.subTest(cancel=cancel):
                script = "trap '' TERM; sleep 10 & echo $!; " + ("wait" if cancel else "exit 17")
                with subprocess.Popen([probe, script], stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                                      text=True, cwd=self.case, env=self.environment) as p:
                    try:
                        self.assertTrue(select.select([p.stdout], [], [], 4)[0], "no child announcement")
                        line = p.stdout.readline().strip()
                        if not line.isdigit(): self.fail("child failed: " + p.stderr.read())
                        if cancel: p.terminate()
                        self.assertEqual(p.wait(timeout=4), 143 if cancel else 17)
                        with self.assertRaises(ProcessLookupError):
                            os.kill(int(line), 0)
                    finally:
                        if p.poll() is None: p.kill()
        failure = self.command([self.binary, "--supervise", "-r", self.root, "--", "/missing"])
        self.assertEqual(failure.returncode, 125)
        self.assertIn("cannot execute command", failure.stderr)

    def test_startup_uses_one_elf_preparation_per_file(self):
        binary = self.build_probe("launch-io", ("tests/launch_io.c", "src/start.S", "src/runtime.c", "src/main.c",
                                               "src/elf.c", "src/path.c", "src/dispatch.c", "src/trap.c", "src/supervise.c"),
                                  ("-Wl,-Ttext-segment=0x6000000000,--wrap=c_syscall,--wrap=c_require_backend,--wrap=c_enter",))
        for command in ("/bin/busybox", "busybox"):
            with self.subTest(command=command):
                result = self.command([binary, "-r", self.root, "--", command, "echo", "started"],
                                      env=dict(self.environment, PATH="/bin"))
                match = re.search(r"^lookup I/O: (\d+)/(\d+)/(\d+)/(\d+)$", result.stderr, re.M)
                self.assertIsNotNone(match, result.stderr)
                opens, reads, seeks, checks = map(int, match.groups())
                self.assertEqual(opens, 2)
                self.assertLessEqual(reads, 5)
                self.assertLessEqual(seeks, 2)
                self.assertLessEqual(checks, 2)
                if result.returncode == 125:
                    self.assertIn("seccomp/SIGSYS", result.stderr)
                    self.assertNotIn("entry I/O:", result.stderr)
                    self.assertEqual(result.stdout, "")
                else:
                    self.expect(result, "started\n")
                    self.assertIn("entry I/O: " + "/".join(match.groups()) + "\n", result.stderr)

    def test_dynamic_busybox_echo(self):
        self.require_guest_backend()
        self.expect(self.launch("/bin/busybox", "echo", "dynamic busybox"), "dynamic busybox\n")

    def test_short_root_option(self):
        self.require_guest_backend()
        self.expect(self.launch("/bin/busybox", "echo", "short root", short_root=True), "short root\n")

    def test_single_file_bind_overlays_null_device(self):
        result = self.shell("printf discarded >/dev/null; printf retained", null_bind=True)
        self.expect(result, "retained")
        self.assertEqual(fixture_path(self.root, "/dev/null").read_bytes(), b"null-placeholder")

    def test_default_cwd_is_guest_root(self):
        self.require_guest_backend()
        self.expect(self.launch("/bin/busybox", "pwd"), "/\n")

    def test_read_absolute_and_relative(self):
        self.require_guest_backend()
        self.expect(self.launch("/bin/busybox", "cat", "/data/message", "message", cwd="/data"), "guest-data\nguest-data\n")

    def test_write_absolute_and_relative(self):
        self.require_guest_backend()
        self.expect(self.shell("printf absolute > /data/absolute; printf relative > relative", cwd="/work"))
        self.assertEqual(fixture_path(self.root, "/data/absolute").read_text(), "absolute")
        self.assertEqual(fixture_path(self.root, "/work/relative").read_text(), "relative")

    def test_mkdir_absolute_and_relative(self):
        self.require_guest_backend()
        self.expect(self.launch("/bin/busybox", "mkdir", "/data/newdir", "relative-dir", cwd="/work"))
        self.assertTrue(fixture_path(self.root, "/data/newdir").is_dir())
        self.assertTrue(fixture_path(self.root, "/work/relative-dir").is_dir())

    def test_rename_absolute_and_relative(self):
        self.require_guest_backend()
        fixture_path(self.root, "/work/source").write_text("rename-data\n")
        self.expect(self.launch("/bin/busybox", "mv", "source", "/data/renamed", cwd="/work"))
        self.assertFalse(fixture_path(self.root, "/work/source").exists())
        self.assertEqual(fixture_path(self.root, "/data/renamed").read_text(), "rename-data\n")
        self.expect(self.launch("/bin/busybox", "mv", "/data/renamed", "final", cwd="/work"))
        self.assertFalse(fixture_path(self.root, "/data/renamed").exists())
        self.assertEqual(fixture_path(self.root, "/work/final").read_text(), "rename-data\n")

    def test_absolute_symlink_stays_in_guest_root(self):
        self.require_guest_backend()
        self.expect(self.launch("/bin/busybox", "cat", "/data/absolute-link"), "guest-data\n")

    def test_symlink_dotdot_follows_target_before_parent(self):
        self.require_guest_backend()
        self.expect(self.launch("/bin/busybox", "cat", "/data/jump/../message"), "symlink-parent\n")

    def test_dotdot_cannot_leave_guest_root(self):
        self.require_guest_backend()
        self.expect(self.launch("/bin/busybox", "cat", "/../../message", "../message"), "root-data\nroot-data\n")
        self.assertEqual(self.outside.read_text(), "outside-root\n")

    def test_argv_and_environment(self):
        self.require_guest_backend()
        result = self.launch(
            "/bin/probe", "state", "argument with spaces", "",
            env={"COVE_TEST_VALUE": "env value with spaces"},
        )
        self.expect(result, "argc=4\nargv[0]=/bin/probe\nargv[1]=state\nargv[2]=argument with spaces\nargv[3]=\nenv=env value with spaces\n")

    def test_shell_executes_external_child(self):
        self.require_guest_backend()
        self.expect(self.shell("/bin/busybox echo external-child; /bin/busybox cat /data/message; wait"), "external-child\nguest-data\n")

    def test_exec_runs_guest_shebang_script(self):
        self.require_guest_backend()
        fixture_path(self.root, "/bin/sh").symlink_to("busybox")
        script = fixture_path(self.root, "/data/shebang-test")
        script.write_text("#!/bin/sh\nprintf shebang-ok\n")
        script.chmod(0o755)
        self.expect(self.shell("/data/shebang-test"), "shebang-ok\n")

    def test_phone_workload_in_reference_shell(self):
        work = fixture_path(self.root, "/work")
        message = fixture_path(self.root, "/data/message")
        script = PROJECT / "tests/phone/shell_case.sh"
        args = ["/bin/sh", script, self.busybox, "/bin/sh", message, work]
        result = self.command(args, cwd=work)
        self.assertEqual(result.returncode, 1, result.stderr)
        self.assertIn("marker", result.stderr)
        self.assertFalse((work / "result").exists())
        message.write_text("cove-shell-data\n")
        self.expect(self.command(args, cwd=work), status=37)
        self.assertEqual((work / "result").read_bytes(), b"cove-shell-data\nsecond line\n")
        self.assertFalse((work / "source").exists())

    def test_phone_workload_through_dynamic_bin_sh(self):
        self.require_guest_backend()
        fixture_path(self.root, "/bin/sh").symlink_to("busybox")
        fixture_path(self.root, "/data/message").write_text("cove-shell-data\n")
        script = fixture_path(self.root, "/data/shell_case.sh")
        shutil.copyfile(PROJECT / "tests/phone/shell_case.sh", script)
        result = self.launch("/bin/sh", "/data/shell_case.sh", "/bin/busybox", "/bin/sh",
                             "/data/message", "/work", cwd="/work", null_bind=True)
        self.expect(result, status=37)
        self.assertEqual(fixture_path(self.root, "/work/result").read_bytes(), b"cove-shell-data\nsecond line\n")
        self.assertFalse(fixture_path(self.root, "/work/source").exists())

    def test_cwd_and_exit_status(self):
        self.require_guest_backend()
        self.expect(self.shell("/bin/busybox pwd; exit 37", cwd="/work"), "/work\n", status=37)

    def test_exec_preserves_argv_env_and_cwd(self):
        self.require_guest_backend()
        result = self.launch("/bin/probe", "exec", cwd="/work", env={"COVE_TEST_VALUE": "exec environment"})
        self.expect(result, "argc=4\nargv[0]=custom argv zero\nargv[1]=state-cwd\nargv[2]=argument with spaces\nargv[3]=\nenv=exec environment\ncwd=/work\n")

    def test_bind_reads_and_writes_host_directory(self):
        self.require_guest_backend()
        host = self.case / "bound"
        host.mkdir()
        (host / "input").write_text("bound-input\n")
        result = self.shell("/bin/busybox cat /mnt/bind/input; printf bound-output > /mnt/bind/output", binds=[(host, "/mnt/bind")])
        self.expect(result, "bound-input\n")
        self.assertEqual((host / "output").read_text(), "bound-output")
        self.assertFalse(fixture_path(self.root, "/mnt/bind/output").exists())

    def test_missing_command_returns_enoent(self):
        self.require_guest_backend()
        self.expect(self.launch("/bin/probe", "missing"), "errno=2\n")

    def test_initial_missing_command_is_rejected(self):
        result = self.launch("/bin/cove-test-missing")
        self.expect(result, status=125)
        self.assertIn("cannot execute command (errno 2)", result.stderr)

    def test_bench_timer_reports_only_successful_commands(self):
        timer = self.build_probe("bench-time", ("tests/phone/bench_time.c", "tests/probe_start.S"))
        result = self.command([timer, "/bin/sh", "-c", "printf child-output"])
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertRegex(result.stdout, r"^[0-9]+\n$")
        self.assertEqual(result.stderr, "child-output")
        self.expect(self.command([timer, "/bin/sh", "-c", "exit 23"]), status=23)
        self.expect(self.command([timer, self.work / "nonexistent-program"]), status=127)

    def test_setgid_is_emulated_without_changing_host_credentials(self):
        checker = self.build_probe("setgid_check", ("tests/setgid_check.c", "src/start.S", "src/runtime.c",
                                                    "src/dispatch.c", "src/path.c"), ("-Wl,--wrap=c_syscall",))
        self.expect(self.command([checker]))

    def test_root_id_emulation_never_changes_host_credentials(self):
        fixture_path(self.root, "/tmp/probe").write_text("P")
        fixture_path(self.root, "/tmp/outside-probe").write_text("X")
        fixture_path(self.root, "/tmp/absolute-probe").symlink_to("/probe")
        fixture_path(self.root, "/tmp/owner").write_text("owner")
        checker = self.build_probe("root_id_check", ("tests/root_id_check.c", "src/start.S", "src/runtime.c",
                                                    "src/path.c", "src/dispatch.c"), ("-Wl,--wrap=c_syscall",))
        self.expect(self.command([checker, self.root]))

    def test_root_id_reports_guest_uid_gid_as_zero(self):
        self.require_guest_backend()
        result = self.launch("/bin/busybox", "id", "-u", root_id=True)
        self.expect(result, "0\n")
        result = self.launch("/bin/busybox", "id", "-g", root_id=True)
        self.expect(result, "0\n")
        result = self.launch("/bin/busybox", "id", "-G", root_id=True)
        self.expect(result, "0\n")

    def test_root_id_grants_guest_root_dac_without_leaving_host_mode_residue(self):
        sealed = fixture_path(self.root, "/sealed")
        sealed.write_text("cove-sealed-data\n")
        sealed.chmod(0o000)
        locked = fixture_path(self.root, "/locked")
        locked.mkdir()
        locked_file = fixture_path(self.root, "/locked/open")
        locked_file.write_text("cove-locked-data\n")
        locked_file.chmod(0o644)
        locked.chmod(0o000)
        plain = fixture_path(self.root, "/plain")
        plain.write_text("cove-plain-data\n")
        plain.chmod(0o644)
        checker = self.build_probe("root_id_dac_check", ("tests/root_id_dac_check.c", "src/start.S",
                                                         "src/runtime.c", "src/path.c", "src/dispatch.c"),
                                   ("-Wl,--wrap=c_syscall",))
        result = self.command([checker, self.root])
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual(sealed.stat().st_mode & 0o7777, 0, "sealed mode after guest root access")
        self.assertEqual(locked.stat().st_mode & 0o7777, 0, "locked directory mode after guest root access")
        self.assertEqual(locked_file.stat().st_mode & 0o7777, 0o644, "locked child mode")
        self.assertEqual(plain.stat().st_mode & 0o7777, 0o600, "guest chmod mode after the probe exits")

    def test_root_id_state_survives_guest_chroot_and_exec_without_host_chroot(self):
        self.require_guest_backend()
        checker = self.build_probe("root_id_exec_check", ("tests/root_id_exec_check.c", "tests/probe_start.S",
                                                           "src/runtime.c"))
        copy_fixture(checker, self.root, "/bin/root_id_exec_check")
        fixture_path(self.root, "/tmp/root_id_exec_check").parent.mkdir(parents=True, exist_ok=True)
        copy_fixture(checker, self.root, "/tmp/root_id_exec_check")
        fixture_path(self.root, "/tmp/probe").write_text("P")
        for guest in ("/tmp/bin", "/tmp/proc/self/fd"):
            fixture_path(self.root, guest).mkdir(parents=True, exist_ok=True)
        fixture_path(self.root, "/bin/sh").symlink_to("busybox")
        fixture_path(self.root, "/tmp/bin").mkdir(parents=True, exist_ok=True)
        fixture_path(self.root, "/tmp/lib").mkdir(parents=True, exist_ok=True)
        copy_fixture(self.busybox, self.root, "/tmp/bin/busybox")
        copy_fixture(self.interpreter, self.root, self.interpreter_guest.replace("/lib/", "/tmp/lib/"))
        fixture_path(self.root, "/tmp/bin/sh").symlink_to("busybox")
        script_fd = fixture_path(self.root, "/tmp/pkg-script")
        script_fd.write_text("#!/bin/sh\nprintf hook-ok\n")
        script_fd.chmod(0o755)
        fixture_path(self.root, "/tmp/proc/self/fd/91").symlink_to("/tmp/pkg-script")
        result = self.launch("/bin/root_id_exec_check", root_id=True)
        self.expect(result, "hook-ok\n")

    def test_sigreturn_preserves_guest_signal_mask(self):
        checker = self.build_probe("signal_check", ("tests/signal_check.c", "src/start.S", "src/runtime.c",
                                                  "src/trap.c", "src/dispatch.c", "src/path.c"))
        self.expect(self.command([checker]))

    def test_elf_probe_load_unload_without_guest_execution(self):
        checker = self.build_probe("elf_check", ("tests/elf_check.c", "src/elf.c", "src/runtime.c", "src/start.S"),
                                   ("-Wl,--wrap=c_syscall",))
        result = self.command([checker, fixture_path(self.root, "/bin/busybox"),
                               fixture_path(self.root, self.interpreter_guest), self.interpreter_guest])
        self.expect(result)

    def test_path_diagnostic_resolves_packaged_shell_runtime(self):
        fixture_path(self.root, "/lib").mkdir(parents=True, exist_ok=True)
        fixture_path(self.root, "/bin/sh").symlink_to("busybox")
        fixture_path(self.root, "/lib/libc.musl-aarch64.so.1").symlink_to("ld-musl-aarch64.so.1")
        shutil.copyfile(PROJECT / "tests/phone/shell_case.sh", fixture_path(self.root, "/data/shell_case.sh"))
        diagnostic = self.build_probe("path-check", ("tests/phone/path_check.c", "src/start.S", "src/runtime.c",
                                                     "src/path.c", "src/elf.c"), ("-Wl,--wrap=c_syscall",))
        fixture_path(self.root, "/work/case.test").mkdir()
        diagnostic_cwd = fixture_path(self.root, "/work/diagnostic")
        diagnostic_cwd.mkdir()
        result = self.command([diagnostic, self.root, "/work/case.test"])
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertIn("readlinkat /bin/sh errno=13", result.stderr)
        self.assertIn("readlinkat parent-fd relative errno=13", result.stderr)
        self.assertIn("readlinkat symlink-fd AT_EMPTY_PATH errno=13", result.stderr)
        self.assertIn("path /bin/sh resolve ok", result.stderr)
        self.assertIn("bind host /dev/null ok", result.stderr)
        self.assertIn("bound /dev/null character-device check ok", result.stderr)
        self.assertEqual(fixture_path(self.root, "/dev/null").read_bytes(), b"null-placeholder")
        self.assertIn("path /work/case.test resolve ok", result.stderr)
        self.assertIn("elf /bin/busybox header ok interpreter=/lib/ld-musl-aarch64.so.1", result.stderr)
        self.assertIn("elf /lib/ld-musl-aarch64.so.1 header ok interpreter=static", result.stderr)
        self.assertTrue(fixture_path(self.root, "/bin/sh").is_symlink())
        self.assertTrue(fixture_path(self.root, "/lib/libc.musl-aarch64.so.1").is_symlink())

    def test_execute_permission_required_for_both_images(self):
        for target in ("/bin/busybox", self.interpreter_guest):
            with self.subTest(target=target):
                file = fixture_path(self.root, target)
                file.chmod(0o644)
                result = self.launch("/bin/busybox", "true")
                file.chmod(0o755)
                self.expect(result, status=125)
                self.assertIn("cannot execute command (errno 13)", result.stderr)
                expected = "guest command / execute permission check" if target == "/bin/busybox" else "guest ELF interpreter / execute permission check"
                self.assertIn("command preparation failed: " + expected, result.stderr)

    def test_interpreter_with_its_own_interpreter_is_rejected(self):
        shutil.copyfile(self.busybox, fixture_path(self.root, self.interpreter_guest))
        result = self.launch("/bin/busybox", "true")
        self.expect(result, status=125)
        self.assertIn("cannot execute command (errno 8)", result.stderr)

    def test_path_releases_failed_candidates(self):
        bad = copy_fixture(self.busybox, self.root, "/bad/busybox")
        old = self.interpreter_guest.encode() + b"\0"
        data = bad.read_bytes()
        self.assertEqual(data.count(old), 1)
        bad.write_bytes(data.replace(old, b"/" + b"x" * (len(old) - 2) + b"\0"))
        env = dict(self.environment, PATH=":".join(["/bad"] * 32 + ["/bin"]))
        result = self.command(["/bin/sh", "-c", 'ulimit -n 24 && exec "$@"', "limit", self.binary,
                               "--root", self.root, "--", "busybox", "echo", "found"], env=env)
        if result.returncode == 125:
            self.assertIn("seccomp/SIGSYS", result.stderr)
            self.assertEqual(result.stdout, "")
        else:
            self.expect(result, "found\n")

    def test_missing_guest_elf_interpreter_is_rejected(self):
        fixture_path(self.root, self.interpreter_guest).unlink()
        result = self.launch("/bin/busybox", "echo", "guest-entered")
        self.expect(result, status=125)
        self.assertIn("cannot execute command (errno 2)", result.stderr)

    def test_corrupt_elf_is_rejected(self):
        target = fixture_path(self.root, "/bin/corrupt-elf")
        target.write_bytes(b"\x7fELF\x02\x01")
        target.chmod(0o755)
        result = self.launch("/bin/corrupt-elf")
        self.expect(result, status=125)
        self.assertIn("cannot execute command (errno 8)", result.stderr)

    def test_wrong_architecture_elf_is_rejected(self):
        image = bytearray(self.probe.read_bytes())
        image[18:20] = b"\x3e\x00"
        target = fixture_path(self.root, "/bin/wrong-architecture")
        target.write_bytes(image)
        target.chmod(0o755)
        result = self.launch("/bin/wrong-architecture")
        self.expect(result, status=125)
        self.assertIn("cannot execute command (errno 8)", result.stderr)

    def test_fixture_refuses_host_root(self):
        with self.assertRaises(ValueError):
            fixture_path(Path("/"), "/cove-test-write")
        with self.assertRaises(ValueError):
            fixture_path(self.root, "/../escape")


def main():
    global OPTIONS
    parser = argparse.ArgumentParser(description="Run isolated AArch64 cove-linux integration tests; pass unittest test names to filter.")
    parser.add_argument("--binary", type=Path, default=OUT / "cove-linux")
    parser.add_argument("--cc", default="cc", help="Compiler executable for the independent syscall fixture")
    parser.add_argument("--timeout", type=float, default=15, help="Per guest/readelf command timeout in seconds")
    OPTIONS, remaining = parser.parse_known_args()
    if OPTIONS.timeout <= 0:
        parser.error("--timeout must be positive")
    try:
        output = OUT.resolve()
        if output == PROJECT or not output.is_relative_to(PROJECT):
            raise ValueError("refusing output directory outside the project")
        OUT.mkdir(parents=True, exist_ok=True)
        program = unittest.main(argv=[sys.argv[0], *remaining], verbosity=2, exit=False)
        return 0 if program.result.wasSuccessful() else 1
    except (OSError, ValueError) as error:
        print("tests: " + str(error), file=sys.stderr)
        return 1


if __name__ == "__main__":
    sys.exit(main())
