#!/usr/bin/env python3
import argparse
import gzip
import io
import os
from pathlib import Path
import shlex
import subprocess
import sys
import tarfile
import tempfile


PROJECT = Path(__file__).resolve().parent
SOURCES = ("start.S", "runtime.c", "path.c", "elf.c", "main.c", "trap.c", "dispatch.c", "supervise.c")
CFLAGS = (
    "-std=c11", "-g", "-Wall", "-Wextra", "-Werror", "-ffreestanding",
    "-fno-builtin", "-fno-stack-protector", "-fno-unwind-tables",
    "-fno-asynchronous-unwind-tables", "-fno-pie", "-mgeneral-regs-only",
)
ASFLAGS = ("-g", "-fno-pie", "-mgeneral-regs-only")
LDFLAGS = (
    "-nostdlib", "-static", "-no-pie", "-Wl,-e,_start",
    "-Wl,-z,noexecstack",
)
SMOKE_SH = b"""set -eu
case $0 in */*) CDPATH= cd -P "${0%/*}/." ;; esac
./cove-linux --check
./cove-linux --root rootfs -- /bin/probe marker
actual=$(COVE_TEST_VALUE='exec environment' ./cove-linux --root rootfs --cwd /work -- /bin/probe exec && printf .)
[ "$actual" = 'argc=4
argv[0]=custom argv zero
argv[1]=state-cwd
argv[2]=argument with spaces
argv[3]=
env=exec environment
cwd=/work
.' ] || { echo 'smoke: unexpected exec output' >&2; exit 1; }
echo PASS
"""


def run(command, env, timeout=120):
    print("+ " + shlex.join([str(part) for part in command]), flush=True)
    subprocess.run(command, cwd=PROJECT, env=env, check=True, timeout=timeout)


def kit_helper(cc, work, env, source, name, extra_sources=(), ldflags=()):
    objects = []
    program = work / name
    for index, c_source in enumerate((source, *extra_sources)):
        obj = work / f"{name}-{index}.o"
        run([cc, *CFLAGS, "-O2", "-I", "src", "-c", c_source, "-o", obj], env)
        objects.append(obj)
    start = work / f"{name}-start.o"
    run([cc, *ASFLAGS, "tests/probe_start.S", "-c", "-o", start], env)
    run([cc, *objects, start, *LDFLAGS, *ldflags, "-s", "-o", program], env)
    return program.read_bytes()


def write_kit(work, kind, directories, files, links=()):
    archive = work / f"cove-linux-arm64-{kind}.tar.gz"
    prefix = "cove-linux-" + kind
    with gzip.GzipFile(archive, "wb", mtime=0) as stream, \
            tarfile.open(fileobj=stream, mode="w", format=tarfile.USTAR_FORMAT) as kit:
        for suffix in directories:
            info = tarfile.TarInfo(prefix + suffix)
            info.type, info.mode = tarfile.DIRTYPE, 0o755
            kit.addfile(info)
        for suffix, data, mode in files:
            info = tarfile.TarInfo(prefix + suffix)
            info.size, info.mode = len(data), mode
            kit.addfile(info, io.BytesIO(data))
        for suffix, target in links:
            info = tarfile.TarInfo(prefix + suffix)
            info.type, info.mode, info.linkname = tarfile.SYMTYPE, 0o777, target
            kit.addfile(info)
    return archive


def smoke_kit(cc, binary, env):
    probe = kit_helper(cc, binary.parent, env, "tests/probe.c", "probe")
    return write_kit(binary.parent, "smoke", ("", "/rootfs", "/rootfs/bin", "/rootfs/data", "/rootfs/work"), (
        ("/cove-linux", binary.read_bytes(), 0o755),
        ("/rootfs/bin/probe", probe, 0o755),
        ("/rootfs/data/cove-linux-smoke-marker.txt", b"cove-linux smoke marker\n", 0o644),
        ("/smoke.sh", SMOKE_SH, 0o644),
    ))


def check_text_fixture(path, data):
    """Reject a fixture written as a literal backslash-n: a kit payload that
    looks right in a diff still makes every guest `read` hit EOF without a
    trailing newline, which is invisible until it fails on a device."""
    if b"\\n" in data or not data.endswith(b"\n"):
        raise ValueError(f"{path}: expected a payload ending with one real newline, got {data!r}")


def shell_kit(cc, binary, env):
    from shell_inputs import shell_files
    work = binary.parent
    phone = PROJECT / "tests" / "phone"
    files = shell_files(work.parent)
    files.extend((
        ("/cove-linux", binary.read_bytes(), 0o755),
        ("/path-check", kit_helper(cc, work, env, phone / "path_check.c", "path-check",
                                   ("src/runtime.c", "src/path.c", "src/elf.c"),
                                   ("-Wl,--wrap=c_syscall",)), 0o755),
        ("/bench-stat", kit_helper(cc, work, env, phone / "bench_stat.c", "bench-stat"), 0o755),
        ("/bench-time", kit_helper(cc, work, env, phone / "bench_time.c", "bench-time"), 0o755),
        ("/rootfs/work/bench-stat", kit_helper(cc, work, env, phone / "bench_stat.c", "guest-bench-stat"), 0o755),
        ("/run.sh", (phone / "run.sh").read_bytes(), 0o644),
        ("/bench.sh", (phone / "bench.sh").read_bytes(), 0o644),
        ("/rootfs/data/shell_case.sh", (phone / "shell_case.sh").read_bytes(), 0o644),
        ("/rootfs/data/message", b"cove-shell-data\n", 0o644),
        ("/rootfs/dev/null", b"", 0o644),
    ))
    for path, data, _mode in files:
        if path == "/rootfs/data/message":
            check_text_fixture(path, data)
    return write_kit(work, "shell", ("", "/rootfs", "/rootfs/bin", "/rootfs/data", "/rootfs/dev",
                                    "/rootfs/lib", "/rootfs/proc", "/rootfs/sys", "/rootfs/system",
                                    "/rootfs/tmp", "/rootfs/work", "/sources"), files,
                     (("/rootfs/bin/sh", "busybox"), ("/rootfs/lib/libc.musl-aarch64.so.1", "ld-musl-aarch64.so.1")))


def alpine_kit(cc, binary, env):
    from alpine_kit import kit_files
    work = binary.parent
    phone = PROJECT / "tests" / "phone"
    files = kit_files(work.parent, binary)
    files.extend((
        ("/alpine-dns.sh", (phone / "alpine_dns.sh").read_bytes(), 0o644),
        ("/dev-smoke.sh", (phone / "dev_smoke.sh").read_bytes(), 0o644),
    ))
    return write_kit(work, "alpine-apk", ("",), files)


def android_kit(work, binary, env):
    stage = work / "android"
    package = PROJECT / "tools" / "package_for_app.sh"
    run(["sh", package, stage], dict(env, COVE_BIN=str(binary)))
    lib = stage / "lib/arm64-v8a/libcove.so"
    if not os.access(lib, os.X_OK) or lib.read_bytes() != binary.read_bytes():
        raise ValueError("Android executable does not match this build")
    run([lib, "--help"], env)
    return write_kit(work, "android", ("", "/lib", "/lib/arm64-v8a", "/java", "/java/cove"), (
        ("/lib/arm64-v8a/libcove.so", lib.read_bytes(), 0o755),
        ("/java/cove/CoveLauncher.java", (PROJECT / "android/cove/CoveLauncher.java").read_bytes(), 0o644),
        ("/HANDOVER.md", (PROJECT / "HANDOVER.md").read_bytes(), 0o644),
    ))


def test_launcher(out, env):
    with tempfile.TemporaryDirectory(prefix="launcher test ", dir=out) as temp:
        run(["javac", "--release", "8", "-d", temp, "android/cove/CoveLauncher.java"], env)
        run(["javac", "-cp", temp, "-d", temp, "tests/LauncherTest.java"], env)
        run(["java", "-cp", temp, "LauncherTest", temp], dict(env, COVE_PARENT_ONLY="test"), timeout=30)


def main(argv=None):
    parser = argparse.ArgumentParser(description="Build the Linux AArch64 freestanding launcher.")
    parser.add_argument("--cc", default="cc", help="C compiler executable (default: cc)")
    parser.add_argument("--debug", action="store_true", help="Use -Og for the launcher; smoke kit binaries are always stripped")
    target = parser.add_mutually_exclusive_group()
    target.add_argument("--test", action="store_true", help="Run tests/run.py after a successful build")
    target.add_argument("--android-kit", action="store_true", help="Package the ARM64 executable and Java launcher sources")
    target.add_argument("--smoke-kit", action="store_true", help="Build the standalone native ARM64 smoke archive")
    target.add_argument("--shell-kit", action="store_true", help="Build the dynamic shell and benchmark kit; fetch pinned Alpine inputs if absent")
    target.add_argument("--alpine-kit", action="store_true", help="Build a separate Alpine 3.24.4 ARM64 apk install smoke kit")
    args = parser.parse_args(argv)

    missing = [str(Path("src") / name) for name in SOURCES if not (PROJECT / "src" / name).is_file()]
    if missing:
        print("build: missing source files: " + ", ".join(missing), file=sys.stderr)
        return 1

    try:
        out = (PROJECT / "out").resolve()
        if out == PROJECT or not out.is_relative_to(PROJECT):
            raise ValueError("refusing an output directory outside the project")
        out.mkdir(parents=True, exist_ok=True)
        env = dict(os.environ, TMPDIR=str(out))
        with tempfile.TemporaryDirectory(prefix="build-", dir=out) as temporary:
            work = Path(temporary)
            objects = []
            for name in SOURCES:
                source = PROJECT / "src" / name
                target = work / (source.stem + ".o")
                flags = list(ASFLAGS) if source.suffix == ".S" else [
                    *CFLAGS, "-Og" if args.debug else "-O2",
                ]
                run([args.cc, *flags, "-c", str(source), "-o", str(target)], env)
                objects.append(str(target))
            binary = work / "cove-linux"
            strip = ["-s"] if args.smoke_kit or args.shell_kit or args.alpine_kit or args.android_kit else []
            run([args.cc, *objects, *LDFLAGS, "-Wl,-Ttext-segment=0x6000000000", *strip, "-o", str(binary)], env)
            artifact = binary
            if args.android_kit:
                artifact = android_kit(work, binary, env)
            elif args.smoke_kit:
                artifact = smoke_kit(args.cc, binary, env)
            elif args.shell_kit:
                artifact = shell_kit(args.cc, binary, env)
            elif args.alpine_kit:
                artifact = alpine_kit(args.cc, binary, env)
            artifact.replace(out / artifact.name)
        print("Built " + str(out / artifact.name), flush=True)
        if args.test:
            test_launcher(out, env)
            run([sys.executable, "-I", "-B", "-S", "tests/test_dev_smoke.py", "-v"], env, timeout=60)
            run([sys.executable, "-B", "tests/test_native_args.py", str(out / "cove-linux")], env)
            run([sys.executable, "-B", str(PROJECT / "tests" / "run.py"), "--cc", args.cc], env, timeout=600)
            run([sys.executable, "-I", "-B", "-S", str(PROJECT / "tests" / "phone" / "test_bench_cli.py")], env, timeout=60)
            run([sys.executable, "-I", "-B", "-S", str(PROJECT / "tests" / "phone" / "test_apk_smoke_cli.py")], env, timeout=60)
            run([sys.executable, "-I", "-B", "-S", str(PROJECT / "tests" / "phone" / "test_root_id_cli.py")], env, timeout=60)
            run(["sh", str(PROJECT / "tools" / "cove-invocation.sh"), "--self-test"], env, timeout=60)
            run(["sh", str(PROJECT / "tools" / "cove-proot-args.sh"), "--self-test"], env, timeout=60)
            run(["sh", str(PROJECT / "tools" / "cove-env.sh"), "--self-test"], env, timeout=60)
            run(["sh", str(PROJECT / "tools" / "package_for_app.sh"), "--self-test"], env, timeout=60)
            run(["sh", str(PROJECT / "tools" / "cove-gate.sh"), "--self-test"], env, timeout=60)
    except subprocess.CalledProcessError as error:
        print("build: command failed with exit status " + str(error.returncode), file=sys.stderr)
        return error.returncode if error.returncode > 0 else 1
    except subprocess.TimeoutExpired as error:
        print("build: command timed out after " + str(error.timeout) + " seconds", file=sys.stderr)
        return 1
    except (OSError, ValueError, tarfile.TarError) as error:
        print("build: " + str(error), file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
