import json
import os
from pathlib import Path
import runpy
import unittest


PHONE = Path(__file__).resolve().parent
CHECK, ID, APK, JQ = "--check", "/bin/busybox", "/sbin/apk", "/usr/bin/jq"
STAGES = [CHECK, ID, APK, APK, JQ]
IDENTITY = "uid=0(root) gid=0(root) groups=0(root),42(fixture)"
DISALLOWED = {"--allow-untrusted", "--no-check-certificate", "--no-scripts", "--no-chown", "--force-no-chroot", "--no-commit-hooks"}


class RootIdSmokeTests(unittest.TestCase):
    # The standalone build invocation uses -I, so siblings aren't on sys.path.
    fixture_class = runpy.run_path(str(PHONE / "test_apk_smoke_cli.py"))["AlpineSmokeTests"]

    def fixture(self, *, check_status=0, identity=IDENTITY, id_status=0, apk_status=0,
                status_status=0, jq_mode="755", jq_output="cove:6", jq_status=0):
        f = self.fixture_class()
        self.addCleanup(f.doCleanups)
        f.setUp()
        quote = f.shell_quote
        f.write_executable(f.cove, f"""#!/bin/sh
set -eu
root={quote(f.root)}
work={quote(f.temp)}
printf '%s\\000' "$#" "$@" >> {quote(f.log)}
if [ "${{1-}}" = --check ]; then
    cat "$root/etc/resolv.conf" > "$work/dns at check"
    exit {check_status}
fi
while [ "$#" -gt 0 ] && [ "$1" != -- ]; do shift; done
[ "$#" -ge 2 ] || exit 91
shift
case "$1" in
    /bin/busybox) printf '%s\\n' {quote(identity)}; exit {id_status} ;;
    /sbin/apk)
        shift
        if [ "${{4-}}" = info ] && [ "${{5-}}" = -e ] && [ "${{6-}}" = jq ]; then
            printf 'jq\\n'
            exit {status_status}
        fi
        cat "$root/etc/apk/repositories" > "$work/repositories at add"
        cat "$root"/etc/apk/keys/*.pub > "$work/trust keys at add"
        if {"true" if jq_mode is not None else "false"}; then
            printf 'fixture only\\n' > "$root/usr/bin/jq"
            chmod {quote(jq_mode or '644')} "$root/usr/bin/jq"
        fi
        printf 'pre-commit\\ndac-override=PASS\\npost-commit\\n' > "$root/var/lib/cove-apk-commit-hook.log"
        printf 'fixture apk log\\n'
        exit {apk_status} ;;
    /usr/bin/jq)
        cat > "$work/jq stdin"
        printf '%s\\n' {quote(jq_output)}
        exit {jq_status} ;;
    *) exit 92 ;;
esac
""")
        return f

    def invocations(self, f):
        if not f.log.exists():
            return []
        fields = os.fsdecode(f.log.read_bytes()).split("\0")
        self.assertEqual(fields.pop(), "", "incomplete argv record")
        tokens = iter(fields)
        return [[next(tokens) for _ in range(int(argc))] for argc in tokens]

    def assert_rejected(self, f, result, status, stages, diagnostic=None):
        self.assertEqual(result.returncode, status, result.stdout + result.stderr)
        self.assertNotIn("ALPINE APK PASS", result.stdout + result.stderr)
        programs = [CHECK if argv == [CHECK] else argv[argv.index("--") + 1] for argv in self.invocations(f)]
        self.assertEqual(programs, STAGES[:stages])
        if diagnostic:
            self.assertIn(diagnostic, result.stderr)

    def test_fresh_rootfs_runs_id_then_signed_add_then_installed_jq(self):
        f = self.fixture()
        self.assertIn(" ", str(f.root))
        self.assertIn(" ", str(f.resolver))
        f.resolver.write_text("# fixture\nnameserver 192.0.2.53\nnameserver not-an-ip\n"
                              "search example.test\nnameserver 2001:db8::53\n")
        repositories = (f.root / "etc/apk/repositories").read_text()
        trust_keys = b"".join(key.read_bytes() for key in sorted((f.root / "etc/apk/keys").glob("*.pub")))
        self.assertTrue(trust_keys)
        self.assertTrue(repositories.startswith("https://"))
        self.assertFalse((f.root / "usr/bin/jq").exists())

        result = f.run_smoke(f.resolver, env={"ANDROID_DNS": "192.0.2.99"})

        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        check, identity, apk, apk_status, jq = self.invocations(f)
        self.assertEqual(check, [CHECK])
        for call in (identity, apk, apk_status, jq):
            opts = iter(call[:call.index("--")])
            pairs = [(opt, None if opt == "--root-id" else next(opts)) for opt in opts]
            self.assertCountEqual(pairs, [("--root-id", None), ("--root", str(f.root)),
                                          ("--bind", "/dev/null:/dev/null"), ("--cwd", "/")])
        self.assertEqual(identity[identity.index("--") + 1:], [ID, "id"])
        apk_args = apk[apk.index("--") + 1:]
        self.assertFalse(DISALLOWED.intersection(arg.partition("=")[0] for arg in apk_args), apk_args)
        self.assertEqual(apk_args, [APK, "--root", "/", "--no-cache", "--no-progress", "--no-interactive",
                                    "--timeout", "45", "add", "jq"])
        apk_status_args = apk_status[apk_status.index("--") + 1:]
        self.assertFalse(DISALLOWED.intersection(arg.partition("=")[0] for arg in apk_status_args), apk_status_args)
        self.assertEqual(apk_status_args, [APK, "--root", "/", "--no-cache", "info", "-e", "jq"])
        self.assertEqual(jq[jq.index("--") + 1:], [JQ, "-er", '.engine + ":" + (.values | add | tostring)'])
        self.assertEqual(json.loads((f.temp / "jq stdin").read_text()), {"engine": "cove", "values": [1, 2, 3]})
        self.assertEqual((f.temp / "dns at check").read_text(), "nameserver 192.0.2.53\nnameserver 2001:db8::53\n")
        self.assertEqual((f.temp / "repositories at add").read_text(), repositories)
        self.assertEqual((f.temp / "trust keys at add").read_bytes(), trust_keys)
        self.assertEqual((f.root / "var/lib/cove-apk-commit-hook.log").read_text(), "pre-commit\ndac-override=PASS\npost-commit\n")
        lines = result.stdout.splitlines()
        self.assertEqual(lines.count("ALPINE APK PASS"), 1)
        self.assertLess(next(i for i, s in enumerate(lines) if "Checking guest root identity" in s), lines.index(IDENTITY))
        install = next(i for i, s in enumerate(lines) if "Installing jq" in s)
        self.assertLess(lines.index(IDENTITY), install)
        self.assertLess(install, lines.index("fixture apk log"))
        self.assertIn("apk commit hook stages and DAC override check: pre-commit dac-override=PASS post-commit", lines)
        self.assertIn("apk installed status: jq", lines)
        self.assertEqual(lines[-2:], ["installed Alpine jq output: cove:6", "ALPINE APK PASS"])

    def test_failed_backend_or_id_never_reaches_install(self):
        for options, status, stages, message in (
            ({"check_status": 125}, 125, 1, None),
            ({"id_status": 37}, 1, 2, "could not start Alpine id"),
            ({"identity": "uid=1000(user) gid=0(root)"}, 1, 2, "guest identity is not root"),
            ({"identity": "uid=0(root) gid=1000(user)"}, 1, 2, "guest identity is not root"),
        ):
            with self.subTest(options=options):
                f = self.fixture(**options)
                self.assert_rejected(f, f.run_smoke(f.resolver), status, stages, message)

    def test_apk_exit_status_wins_even_if_jq_was_written(self):
        f = self.fixture(apk_status=27)
        result = f.run_smoke(f.resolver)
        self.assert_rejected(f, result, 27, 3, "apk add failed with status 27")
        self.assertTrue((f.root / "usr/bin/jq").is_file())
        self.assertIn("fixture apk log", result.stderr)

    def test_apk_success_requires_an_installed_executable_jq(self):
        for mode in (None, "644"):
            with self.subTest(mode=mode):
                f = self.fixture(jq_mode=mode)
                self.assert_rejected(f, f.run_smoke(f.resolver), 1, 4, "installed jq is missing")

    def test_failed_jq_or_wrong_result_is_not_a_pass(self):
        for options, message in (({"jq_status": 19}, "installed jq failed to execute"),
                                 ({"jq_output": "cove:0"}, "jq returned unexpected output")):
            with self.subTest(options=options):
                f = self.fixture(**options)
                self.assert_rejected(f, f.run_smoke(f.resolver), 1, 5, message)

    def test_bad_explicit_dns_preserves_resolver_and_blocks_launcher(self):
        f = self.fixture()
        saved = f.root / "etc/resolv.conf"
        saved.write_text("nameserver 192.0.2.1\n")
        f.resolver.write_text("nameserver not-an-address\nsearch example.test\n")
        result = f.run_smoke(f.resolver, env={"ANDROID_DNS": "192.0.2.99"})
        self.assert_rejected(f, result, 1, 0, "no usable resolver")
        self.assertEqual(saved.read_text(), "nameserver 192.0.2.1\n")

    def test_missing_trust_key_blocks_launcher(self):
        f = self.fixture()
        (f.root / "etc/apk/keys").rename(f.temp / "unused keys")
        self.assert_rejected(f, f.run_smoke(f.resolver), 1, 0, "trust keys are missing")

    def test_dangling_jq_is_not_a_fresh_rootfs(self):
        f = self.fixture()
        (f.root / "usr/bin/jq").symlink_to("missing-jq")
        self.assert_rejected(f, f.run_smoke(f.resolver), 1, 0, "jq already exists")


# Resume argv emission is not tested by this host-side CLI harness: reproducing the
# production inherited O_PATH descriptor table here would require an ELF guest and
# a working SIGSYS backend. tests/run.py covers fail-closed resume preconditions.
if __name__ == "__main__":
    unittest.main(verbosity=2)
