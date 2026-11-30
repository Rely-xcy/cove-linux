import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest


SMOKE = Path(__file__).resolve().with_name("apk_smoke.sh")
DNS = Path(__file__).resolve().with_name("alpine_dns.sh")
SHELL = "/bin/sh"


class AlpineSmokeTests(unittest.TestCase):
    def setUp(self):
        temporary = tempfile.TemporaryDirectory(prefix="cove-alpine-smoke-")
        self.addCleanup(temporary.cleanup)
        self.temp = Path(temporary.name)
        self.kit = self.temp / "kit with spaces"
        self.kit.mkdir()
        self.root = self.kit / "alpine-rootfs"
        for directory in ("etc/apk/keys", "lib", "sbin", "usr/bin", "etc", "var/lib"):
            (self.root / directory).mkdir(parents=True, exist_ok=True)
        for path, contents in (
            (self.root / "sbin/apk", "fixture only; never executed by this test\n"),
            (self.root / "lib/ld-musl-aarch64.so.1", "fixture only\n"),
            (self.root / "etc/apk/repositories", "https://dl-cdn.alpinelinux.org/alpine/v3.24/main\n"),
            (self.root / "etc/apk/keys/alpine-devel@lists.alpinelinux.org-616ae350.rsa.pub", "fixture key\n"),
        ):
            path.write_text(contents)
            path.chmod(0o755 if path.name in ("apk", "ld-musl-aarch64.so.1") else 0o644)
        self.resolver = self.temp / "resolver config with spaces"
        self.resolver.write_text("# Android network DNS\nnameserver 192.0.2.53\nnameserver 2001:db8::53\n")
        self.log = self.temp / "Cove invocations.txt"
        self.cove = self.kit / "cove-linux"
        self.write_cove_stub(0)
        self.write_scripts()

    @staticmethod
    def write_executable(path, contents):
        path.write_text(contents)
        path.chmod(0o755)

    def write_cove_stub(self, apk_status, installed_status=0,
                        hook_log="pre-commit\ndac-override=PASS\npost-commit\n"):
        self.write_executable(
            self.cove,
            "#!/bin/sh\n"
            "if [ \"${1-}\" = --check ]; then echo 'cove-linux: seccomp/SIGSYS round-trip OK'; exit 0; fi\n"
            "printf '%s\\n' \"$@\" >> " + self.shell_quote(self.log) + "\n"
            "while [ \"$#\" -gt 0 ] && [ \"$1\" != -- ]; do shift; done\n"
            "[ \"$#\" -gt 1 ] || exit 91\n"
            "shift\n"
            "case \"$1\" in\n"
            "  /bin/busybox) printf 'uid=0(root) gid=0(root) groups=0(root)\\n'; exit 0 ;;\n"
            "  /sbin/apk)\n"
            "    shift\n"
            f"    if [ \"${{4-}}\" = info ] && [ \"${{5-}}\" = -e ] && [ \"${{6-}}\" = jq ]; then printf 'jq\\n'; exit {installed_status}; fi\n"
            f"    [ -x {self.shell_quote(self.root / 'etc/apk/commit_hooks.d/cove-alpine-smoke')} ] || exit 93; "
            f"    mkdir -p {self.shell_quote(self.root / 'usr/bin')}; "
            f"printf '#!/bin/sh\\n' > {self.shell_quote(self.root / 'usr/bin/jq')}; "
            f"chmod 755 {self.shell_quote(self.root / 'usr/bin/jq')}; "
            f"printf '%s' {self.shell_quote(hook_log)} > {self.shell_quote(self.root / 'var/lib/cove-apk-commit-hook.log')}; "
            f"exit {apk_status} ;;\n"
            "  /usr/bin/jq) printf 'cove:6\\n'; exit 0 ;;\n"
            "  *) exit 91 ;;\n"
            "esac\n",
        )

    @staticmethod
    def shell_quote(value):
        return "'" + str(value).replace("'", "'\\''") + "'"

    def write_scripts(self):
        shutil.copyfile(SMOKE, self.kit / "apk-smoke.sh")
        shutil.copyfile(DNS, self.kit / "alpine-dns.sh")

    def run_smoke(self, resolver=None, *, env=None, cwd=None):
        environment = {"PATH": "/bin:/usr/bin", "HOME": str(self.kit), "LC_ALL": "C"}
        if env:
            environment.update(env)
        args = [SHELL, str(self.kit / "apk-smoke.sh")]
        if resolver is not None:
            args.append(str(resolver))
        return subprocess.run(
            args,
            cwd=cwd or self.kit,
            env=environment,
            capture_output=True,
            text=True,
            timeout=5,
            check=False,
        )

    def test_alpine_dns_filters_and_installs_explicit_nameservers(self):
        result = subprocess.run(
            [SHELL, str(self.kit / "alpine-dns.sh"), str(self.root), str(self.resolver)],
            cwd=self.kit,
            capture_output=True,
            text=True,
            timeout=5,
            check=False,
        )

        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual(
            (self.root / "etc/resolv.conf").read_text(),
            "nameserver 192.0.2.53\nnameserver 2001:db8::53\n",
        )

    def test_alpine_dns_reads_android_dns_and_never_emits_injected_lines(self):
        result = subprocess.run(
            [SHELL, str(self.kit / "alpine-dns.sh"), str(self.root)],
            cwd=self.kit,
            env={"PATH": "/bin:/usr/bin", "ANDROID_DNS": "192.0.2.9 999.0.0.1 garbage 2001:db8::9 2001:::1"},
            capture_output=True,
            text=True,
            timeout=5,
            check=False,
        )

        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual(
            (self.root / "etc/resolv.conf").read_text(),
            "nameserver 192.0.2.9\nnameserver 2001:db8::9\n",
        )

    def test_alpine_dns_requires_valid_resolver_and_preserves_target(self):
        target = self.root / "etc/resolv.conf"
        target.write_text("preserve me\n")
        invalid = self.temp / "invalid resolv.conf"
        invalid.write_text("nameserver not-an-ip\nnameserver 999.0.0.1\nnameserver 2001:::1\nsearch example.test\n")
        result = subprocess.run(
            [SHELL, str(self.kit / "alpine-dns.sh"), str(self.root), str(invalid)],
            cwd=self.kit,
            capture_output=True,
            text=True,
            timeout=5,
            check=False,
        )

        self.assertEqual(result.returncode, 1)
        self.assertEqual(target.read_text(), "preserve me\n")
        self.assertIn("no usable resolver", result.stderr)

    def test_alpine_dns_refuses_to_replace_a_rootfs_resolver_symlink(self):
        target = self.root / "etc/resolv.conf"
        if target.exists() or target.is_symlink():
            target.unlink()
        (self.root / "etc/original-resolver.conf").write_text("nameserver 192.0.2.53\n")
        target.symlink_to("original-resolver.conf")
        result = subprocess.run(
            [SHELL, str(self.kit / "alpine-dns.sh"), str(self.root), str(self.resolver)],
            cwd=self.kit,
            capture_output=True,
            text=True,
            timeout=5,
            check=False,
        )

        self.assertEqual(result.returncode, 1)
        self.assertEqual(os.readlink(target), "original-resolver.conf")
        self.assertEqual((self.root / "etc/original-resolver.conf").read_text(), "nameserver 192.0.2.53\n")
        self.assertIn("refusing to replace a resolver symlink", result.stderr)

    def test_alpine_dns_refuses_missing_explicit_resolver(self):
        missing = self.temp / "missing resolver"
        result = subprocess.run(
            [SHELL, str(self.kit / "alpine-dns.sh"), str(self.root), str(missing)],
            cwd=self.kit,
            capture_output=True,
            text=True,
            timeout=5,
            check=False,
        )

        self.assertEqual(result.returncode, 1)
        self.assertIn("resolver file is not readable", result.stderr)

    def test_apk_smoke_requires_guest_root_dac_override_hook_marker(self):
        self.write_cove_stub(0, hook_log="pre-commit\npost-commit\n")

        result = self.run_smoke(self.resolver)

        self.assertEqual(result.returncode, 1)
        self.assertIn("apk commit hook did not prove DAC override", result.stderr)
        self.assertNotIn("ALPINE APK PASS", result.stdout)
        self.assertTrue((self.root / "usr/bin/jq").is_file())
        self.assertNotIn("info", self.log.read_text())

    def test_apk_smoke_runs_official_add_and_checks_installed_elf(self):
        self.log.unlink(missing_ok=True)
        result = self.run_smoke(self.resolver)

        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        self.assertEqual(result.stdout.splitlines()[-2:], ["installed Alpine jq output: cove:6", "ALPINE APK PASS"])
        invocation = self.log.read_text().splitlines()
        divider = invocation.index("/sbin/apk")
        jq_root_id = invocation.index("--root-id", divider + 1)
        apk_args = invocation[divider:jq_root_id]
        self.assertEqual(
            apk_args,
            [
                "/sbin/apk", "--root", "/", "--no-cache", "--no-progress",
                "--no-interactive", "--timeout", "45", "add", "jq",
            ],
        )
        status_divider = invocation.index("/sbin/apk", jq_root_id + 1)
        jq_status_start = invocation.index("--root-id", status_divider + 1)
        self.assertEqual(
            invocation[status_divider:jq_status_start],
            ["/sbin/apk", "--root", "/", "--no-cache", "info", "-e", "jq"],
        )
        self.assertIn("/usr/bin/jq", invocation)
        self.assertGreaterEqual(invocation.count("--root-id"), 4)
        self.assertEqual((self.root / "var/lib/cove-apk-commit-hook.log").read_text(),
                         "pre-commit\ndac-override=PASS\npost-commit\n")
        self.assertIn("apk installed status: jq", result.stdout)
        self.assertIn("apk commit hook stages and DAC override check: pre-commit dac-override=PASS post-commit", result.stdout)
        for forbidden in ("--no-chown", "--no-scripts", "--no-commit-hooks", "--no-check-certificate",
                          "--allow-untrusted", "--force-no-chroot"):
            self.assertNotIn(forbidden, invocation)
        self.assertFalse((self.root / "etc/apk/commit_hooks.d/cove-alpine-smoke").exists())
        self.assertFalse((self.root / "etc/apk/commit_hooks.d").exists())
        self.assertIn("--bind", invocation)
        self.assertIn("/dev/null:/dev/null", invocation)
        self.assertEqual((self.root / "etc/resolv.conf").read_text(), "nameserver 192.0.2.53\nnameserver 2001:db8::53\n")

    def test_apk_smoke_reports_apk_failure_and_never_executes_jq(self):
        self.write_cove_stub(27)

        result = self.run_smoke(self.resolver)

        self.assertEqual(result.returncode, 27)
        self.assertIn("apk add failed with status 27", result.stderr)
        self.assertNotIn("ALPINE APK PASS", result.stdout)
        invocation = self.log.read_text().splitlines()
        self.assertIn("/sbin/apk", invocation)
        self.assertNotIn("info", invocation)
        self.assertNotIn("/usr/bin/jq", invocation)

    def test_apk_smoke_uses_kit_paths_when_started_from_another_directory(self):
        work = self.temp / "external working directory"
        work.mkdir()
        result = self.run_smoke(self.resolver, cwd=work)

        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        self.assertIn("ALPINE APK PASS", result.stdout)
        self.assertEqual(
            (self.root / "etc/resolv.conf").read_text(),
            "nameserver 192.0.2.53\nnameserver 2001:db8::53\n",
        )

    def test_apk_smoke_requires_both_commit_hook_stages(self):
        self.write_cove_stub(0, hook_log="pre-commit\\n")

        result = self.run_smoke(self.resolver)

        self.assertEqual(result.returncode, 1)
        self.assertIn("apk commit hook did not run both expected stages", result.stderr)
        self.assertNotIn("ALPINE APK PASS", result.stdout)
        invocation = self.log.read_text().splitlines()
        self.assertNotIn("info", invocation)
        self.assertNotIn("/usr/bin/jq", invocation)

    def test_apk_smoke_rejects_a_missing_apk_database_record(self):
        self.write_cove_stub(0, installed_status=1)

        result = self.run_smoke(self.resolver)

        self.assertEqual(result.returncode, 1)
        self.assertIn("could not confirm jq in the apk database", result.stderr)
        self.assertNotIn("ALPINE APK PASS", result.stdout)
        invocation = self.log.read_text().splitlines()
        self.assertIn("info", invocation)
        self.assertNotIn("/usr/bin/jq", invocation)

    def test_apk_smoke_without_dns_fails_before_guest_command(self):
        result = self.run_smoke(env={"PATH": "/bin:/usr/bin"})

        self.assertEqual(result.returncode, 1)
        self.assertIn("no usable resolver", result.stderr)
        self.assertFalse(self.log.exists())

    def test_apk_smoke_requires_a_fresh_rootfs(self):
        jq = self.root / "usr/bin/jq"
        jq.write_text("existing test file\n")

        result = self.run_smoke(self.resolver)

        self.assertEqual(result.returncode, 1)
        self.assertIn("jq already exists", result.stderr)
        self.assertFalse(self.log.exists())


if __name__ == "__main__":
    unittest.main(verbosity=2)
