import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest


BENCH = Path(__file__).resolve().with_name("bench.sh")
SHELL = "/bin/sh"
GATE_STATUS = 73


class BenchCliTests(unittest.TestCase):
    def setUp(self):
        temporary = tempfile.TemporaryDirectory(prefix="bench-cli-")
        self.addCleanup(temporary.cleanup)
        self.temp = Path(temporary.name)
        self.work = self.temp / "benchmark kit with spaces"
        self.work.mkdir()
        self.script = self.work / "bench.sh"
        shutil.copyfile(BENCH, self.script)
        self.gate_marker = self.temp / "cove gate args.txt"
        self.cove_payload = self.temp / "cove payload args.txt"
        self.proot_marker = self.temp / "proot payload marker.txt"
        self.write_executable(
            self.work / "cove-linux",
            "#!/bin/sh\nprintf '%s\\n' \"$@\" > \"$BENCH_GATE_MARKER\"\nexit 73\n",
        )

    def environment(self, path):
        return {
            "PATH": str(path),
            "HOME": str(self.work),
            "LC_ALL": "C",
            "BENCH_GATE_MARKER": str(self.gate_marker),
            "BENCH_COVE_PAYLOAD_MARKER": str(self.cove_payload),
            "BENCH_PROOT_MARKER": str(self.proot_marker),
        }

    @staticmethod
    def shell_quote(value):
        return "'" + str(value).replace("'", "'\\''") + "'"

    @staticmethod
    def write_executable(path, content):
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_text(content)
        path.chmod(0o755)
        return path

    def fake_proot(self, path):
        return self.write_executable(
            path,
            "#!/bin/sh\nprintf 'invoked\\n' > \"$BENCH_PROOT_MARKER\"\nexit 99\n",
        )

    def native_library_dir(self, path, *, missing=()):
        path.mkdir(parents=True, exist_ok=True)
        components = (
            "libproot.so",
            "libproot-loader.so",
            "libproot-loader32.so",
            "libtalloc.so",
            "libandroid-shmem.so",
        )
        for name in components:
            if name not in missing:
                target = path / name
                target.write_text("test fixture only; never loaded\n")
                target.chmod(0o755 if name in components[:3] else 0o644)
        return path

    def fake_so_launcher(self, path):
        script = r"""#!/bin/sh
{
    echo "argc=$#"
    index=0
    for arg in "$@"; do
        echo "argv[$index]=$arg"
        index=$((index + 1))
    done
    echo "PROOT_TMP_DIR=${PROOT_TMP_DIR-<unset>}"
    echo "PROOT_LOADER=${PROOT_LOADER-<unset>}"
    echo "PROOT_LOADER_32=${PROOT_LOADER_32-<unset>}"
    echo "LD_LIBRARY_PATH=${LD_LIBRARY_PATH-<unset>}"
    echo "ANDROID_ROOT=${ANDROID_ROOT-<unset>}"
    echo "ANDROID_DATA=${ANDROID_DATA-<unset>}"
    echo "ANDROID_STORAGE=${ANDROID_STORAGE-<unset>}"
    echo "ANDROID_ART_ROOT=${ANDROID_ART_ROOT-<unset>}"
    echo "ANDROID_I18N_ROOT=${ANDROID_I18N_ROOT-<unset>}"
    echo "ANDROID_TZDATA_ROOT=${ANDROID_TZDATA_ROOT-<unset>}"
    echo "ANDROID_ASSETS=${ANDROID_ASSETS-<unset>}"
    echo "ASEC_MOUNTPOINT=${ASEC_MOUNTPOINT-<unset>}"
    echo "EXTERNAL_STORAGE=${EXTERNAL_STORAGE-<unset>}"
    echo "PROOT_NO_SECCOMP=${PROOT_NO_SECCOMP-<unset>}"
} > 'proot invocation.txt'
printf 'bench-warm-ok'
"""
        return self.write_executable(path, script)

    def run_bench(self, args=(), *, path=None, extra_env=None):
        if path is None:
            path = self.temp / "empty PATH"
            path.mkdir(exist_ok=True)
        environment = self.environment(path)
        if extra_env:
            environment.update(extra_env)
        return subprocess.run(
            [SHELL, str(self.script), *map(str, args)],
            cwd=self.work,
            env=environment,
            capture_output=True,
            text=True,
            timeout=5,
            check=False,
        )

    def assert_gate_reached(self, result):
        self.assertEqual(result.returncode, GATE_STATUS, result.stderr)
        self.assertTrue(self.gate_marker.is_file(), result.stderr)
        self.assertEqual(self.gate_marker.read_text(), "--check\n")
        self.assertFalse(self.proot_marker.exists(), "benchmark payload reached the fake PRoot")

    def assert_rejected_before_gate(self, result, status):
        self.assertEqual(result.returncode, status, result.stderr)
        self.assertFalse(self.gate_marker.exists(), "invalid input reached cove-linux --check")
        self.assertFalse(self.proot_marker.exists(), "invalid input reached the fake PRoot")

    def test_path_proot_is_found_and_seccomp_gate_precedes_payload(self):
        path = self.temp / "PATH directory with spaces"
        path.mkdir()
        self.fake_proot(path / "proot")

        result = self.run_bench(path=path)

        self.assert_gate_reached(result)

    def test_explicit_proot_executable_with_space_in_path_reaches_gate(self):
        proot_dir = self.temp / "single proot directory"
        executable = self.fake_proot(proot_dir / "proot executable")
        for name in ("libproot-loader.so", "libproot-loader32.so"):
            (proot_dir / name).write_text("fixture only\n")

        result = self.run_bench([executable])

        self.assert_gate_reached(result)

    def test_native_library_dir_with_spaces_and_all_components_reaches_gate(self):
        native_dir = self.native_library_dir(self.temp / "App nativeLibraryDir with spaces")

        result = self.run_bench([native_dir])

        self.assert_gate_reached(result)

    def test_explicit_libproot_so_path_uses_sibling_runtime_files(self):
        native_dir = self.native_library_dir(self.temp / "explicit SO directory with spaces")

        result = self.run_bench([native_dir / "libproot.so"])

        self.assert_gate_reached(result)

    def test_native_library_dir_invokes_only_safe_so_shell_stub_with_android_env(self):
        native_dir = self.native_library_dir(self.temp / "App nativeLibraryDir with spaces")
        self.fake_so_launcher(native_dir / "libproot.so")
        payload_script = (
            "#!/bin/sh\n"
            'if [ "${1-}" = --check ]; then\n'
            'echo "$@" > "$BENCH_GATE_MARKER"\n'
            "exit 0\nfi\n"
            'echo "$@" > ' + self.shell_quote(self.cove_payload) + "\n"
            "exit 88\n"
        )
        self.write_executable(self.work / "cove-linux", payload_script)
        (self.work / "rootfs" / "tmp").mkdir(parents=True)
        android_env = {
            "ANDROID_ROOT": "/system/root with spaces",
            "ANDROID_DATA": "/data/user/0/example",
            "ANDROID_STORAGE": "/storage/emulated/0",
            "ANDROID_ART_ROOT": "/apex/com.android.art",
            "ANDROID_I18N_ROOT": "/apex/com.android.i18n",
            "ANDROID_TZDATA_ROOT": "/apex/com.android.tzdata",
            "ANDROID_ASSETS": "/system/assets path",
            "ASEC_MOUNTPOINT": "/mnt/asec",
            "EXTERNAL_STORAGE": "/storage/emulated/0/Android/data",
        }
        result = self.run_bench(
            [native_dir],
            extra_env={**android_env, "PROOT_NO_SECCOMP": "must-not-leak", "PATH": "/bin:/usr/bin"},
        )

        self.assertEqual(result.returncode, 88, result.stderr)
        self.assertEqual(self.gate_marker.read_text(), "--check\n")
        self.assertIn("path-read-64/cove warmup failed (status 88)", result.stderr)
        self.assertIn("--root-id", self.cove_payload.read_text())
        invocation = self.work / "proot invocation.txt"
        self.assertTrue(invocation.is_file(), "SO-mode launcher stub was not invoked")
        recorded = invocation.read_text().splitlines()
        args = [line.split("=", 1)[1] for line in recorded if line.startswith("argv[")]
        self.assertEqual(
            args[:13],
            [
                "-r",
                str(self.work / "rootfs"),
                "-b",
                "/dev",
                "-b",
                "/proc",
                "-b",
                "/sys",
                "-b",
                "/system",
                "-0",
                "-w",
                "/work",
            ],
        )
        environment = {
            line.split("=", 1)[0]: line.split("=", 1)[1]
            for line in recorded
            if "=" in line and not line.startswith(("argv[", "argc="))
        }
        self.assertRegex(environment["PROOT_TMP_DIR"], r"/rootfs/tmp/\.bench\.[^/]+$")
        self.assertEqual(environment["PROOT_LOADER"], str(native_dir / "libproot-loader.so"))
        self.assertEqual(environment["PROOT_LOADER_32"], str(native_dir / "libproot-loader32.so"))
        self.assertEqual(
            environment["LD_LIBRARY_PATH"],
            f"{native_dir}:/system/lib64:/system/lib",
        )
        for name, value in android_env.items():
            with self.subTest(android_variable=name):
                self.assertEqual(environment[name], value)
        self.assertEqual(environment["PROOT_NO_SECCOMP"], "<unset>")

    def test_each_missing_native_library_component_fails_before_gate(self):
        components = (
            "libproot.so",
            "libproot-loader.so",
            "libproot-loader32.so",
            "libtalloc.so",
            "libandroid-shmem.so",
        )
        for missing in components:
            with self.subTest(missing=missing):
                self.gate_marker.unlink(missing_ok=True)
                native_dir = self.native_library_dir(
                    self.temp / ("missing " + missing), missing=(missing,)
                )
                result = self.run_bench([native_dir])
                expected_status = 126 if missing == "libproot.so" else 2
                self.assert_rejected_before_gate(result, expected_status)
                self.assertIn(missing, result.stderr)

    def test_more_than_one_argument_fails_before_gate(self):
        result = self.run_bench(["one", "two"])

        self.assert_rejected_before_gate(result, 2)
        self.assertIn("usage:", result.stderr)

    def test_empty_single_argument_fails_before_gate(self):
        result = self.run_bench([""])

        self.assert_rejected_before_gate(result, 2)
        self.assertIn("empty PRoot path", result.stderr)

    def test_nonexistent_explicit_path_fails_before_gate(self):
        result = self.run_bench([self.temp / "no such proot"])

        self.assert_rejected_before_gate(result, 126)


if __name__ == "__main__":
    unittest.main(verbosity=2)
