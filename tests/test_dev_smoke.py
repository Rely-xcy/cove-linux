import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest


SMOKE = Path(__file__).resolve().parent / "phone" / "dev_smoke.sh"
OUTPUT = "cc:42\npython3:43\nnode:86\ngit:86\n"


class DevSmokeTests(unittest.TestCase):
    def setUp(self):
        temporary = tempfile.TemporaryDirectory(prefix="dev smoke ")
        self.addCleanup(temporary.cleanup)
        self.cwd = Path(temporary.name).resolve()
        self.tmp = self.cwd / "scratch"
        self.tmp.mkdir()
        (self.cwd / "result.txt").write_text("preserve me")

    def smoke(self, *args, script=SMOKE, path=os.environ["PATH"]):
        result = subprocess.run(
            ["/bin/sh", script, *args], cwd=self.cwd, timeout=15,
            env={"PATH": path, "TMPDIR": str(self.tmp), "GIT_DIR": str(self.cwd / "foreign")},
            capture_output=True, text=True,
        )
        self.assertEqual((self.cwd / "result.txt").read_text(), "preserve me")
        self.assertFalse((self.cwd / "foreign").exists())
        self.assertEqual(list(self.tmp.iterdir()), [])
        return result

    def test_real_local_workload(self):
        result = self.smoke("--local")
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual(result.stdout, OUTPUT + "LOCAL DEV PASS\n")
        self.assertEqual(sorted(p.name for p in self.cwd.iterdir()), ["result.txt", "scratch"])

    def test_missing_tools_reported_together(self):
        tools = self.cwd / "bin"
        tools.mkdir()
        (tools / "env").symlink_to(shutil.which("env"))
        result = self.smoke("--local", path=str(tools))
        self.assertEqual(result.returncode, 127)
        self.assertIn("missing tools: python3 node git cc", result.stderr)
        self.assertNotIn("PASS", result.stdout)

    def test_wrong_result_or_nonzero_exit_cannot_pass(self):
        node = self.cwd / "node"
        for code, status in (("echo node:0; echo 0 > result.txt", 1), ("exit 37", 37)):
            with self.subTest(code=code):
                node.write_text("#!/bin/sh\n" + code + "\n")
                node.chmod(0o755)
                result = self.smoke("--local", path=f"{self.cwd}:{os.environ['PATH']}")
                self.assertEqual(result.returncode, status, result.stderr)
                self.assertNotIn("PASS", result.stdout)

    def test_kit_invocation_and_guest_output(self):
        kit = self.cwd / "existing kit"
        root = kit / "alpine-rootfs"
        root.mkdir(parents=True)
        script = kit / "dev-smoke.sh"
        shutil.copyfile(SMOKE, script)
        launcher = kit / "cove-linux"
        launcher.write_text('#!/bin/sh\n[ "$1" != --check ] || exit 0\n'
                            'printf "%s\\n" "$@" > argv\ncat > workload\ncat reply\n')
        launcher.chmod(0o755)
        (kit / "reply").write_text("")
        result = self.smoke(script=script)
        self.assertNotEqual(result.returncode, 0)
        self.assertNotIn("PASS", result.stdout)
        self.assertEqual((kit / "argv").read_text().splitlines(), [
            "--root-id", "--root", str(root), "--bind", "/dev/null:/dev/null",
            "--cwd", "/", "--", "/bin/sh", "-s",
        ])
        self.assertIn("git show HEAD:result.txt", (kit / "workload").read_text())
        (kit / "reply").write_text(OUTPUT)
        result = self.smoke(script=script)
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual(result.stdout, OUTPUT + "ALPINE DEV PASS\n")


if __name__ == "__main__":
    unittest.main()
