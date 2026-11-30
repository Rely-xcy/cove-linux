#!/usr/bin/env python3
"""Run with python3 -B tests/path_check.py on Linux AArch64; no launcher or tracer needed."""
import ctypes as ct
import errno
import os
from pathlib import Path
import stat
import statistics
import subprocess
import tempfile
import time


PROJECT = Path(__file__).resolve().parents[1]
FDCWD = -100
PATH_MAX = 4096
SHIM = r"""
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <stddef.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <unistd.h>
#include "cove.h"

_Static_assert(SYS_newfstatat == C_NR_newfstatat && AT_SYMLINK_NOFOLLOW == C_AT_SYMLINK_NOFOLLOW,
               "AArch64 syscall and flags");
_Static_assert(sizeof(struct stat) == 128 && offsetof(struct stat, st_mode) == 16 &&
               sizeof(((struct stat *)0)->st_mode) == 4, "AArch64 stat layout");

unsigned long calls[5];
int deny_symlink_readlink;
static int is_proc_fd(const char *path)
{
    const char prefix[] = "/proc/self/fd/";
    for (unsigned long i = 0; i < sizeof(prefix) - 1; ++i)
        if (path[i] != prefix[i]) return 0;
    return path[sizeof(prefix) - 1] >= '0' && path[sizeof(prefix) - 1] <= '9';
}
long set_link_readlink_denied(int denied) { deny_symlink_readlink = denied; return 0; }
long c_syscall(long nr, long a, long b, long c, long d, long e, long f)
{
    if (deny_symlink_readlink && nr == C_NR_readlinkat &&
        !is_proc_fd((const char *)b)) {
        struct stat st;
        long kind = syscall(C_NR_newfstatat, a, b, &st, C_AT_SYMLINK_NOFOLLOW);
        if (!kind && S_ISLNK(st.st_mode)) {
            char target[C_PATH_MAX];
            long size = syscall(C_NR_readlinkat, a, b, target, sizeof(target));
            if (size > 0 && target[0] != '/') return -EACCES;
        }
    }
    switch (nr) {
    case C_NR_newfstatat: ++calls[0]; break;
    case C_NR_readlinkat: ++calls[1]; break;
    case C_NR_openat: ++calls[2]; break;
    case C_NR_close: ++calls[3]; break;
    default: ++calls[4]; break;
    }
    long ret = syscall(nr, a, b, c, d, e, f);
    return ret == -1 ? -errno : ret;
}
long raw_kind(const char *path)
{
    struct stat st;
    long r = c_sys4(C_NR_newfstatat, C_AT_FDCWD, (long)path, (long)&st, C_AT_SYMLINK_NOFOLLOW);
    return r < 0 ? r : (long)(st.st_mode & S_IFMT);
}
long repeat_path(const char *path, int follow, int n)
{
    char host[C_PATH_MAX];
    for (int i = 0; i < n; ++i) {
        long r = c_path(C_AT_FDCWD, path, host, follow);
        if (r) return r;
    }
    return 0;
}
"""


def load(work):
    src = PROJECT / "src"
    lib = work / "path.so"
    subprocess.run(["cc", "-std=c11", "-Wall", "-Wextra", "-Werror", "-O2", "-fPIC",
                    "-ffreestanding", "-fno-builtin", "-mgeneral-regs-only", "-shared",
                    "-Wl,-Bsymbolic", "-I", src, src / "path.c", src / "runtime.c",
                    "-x", "c", "-", "-o", lib], input=SHIM, text=True, check=True,
                   env=dict(os.environ, TMPDIR=str(work)))
    api = ct.CDLL(str(lib))
    string = ct.c_char_p
    for name, args in (("c_init_root", [string]), ("c_add_bind", [string]),
                       ("c_path", [ct.c_int, string, string, ct.c_int]), ("raw_kind", [string]),
                       ("repeat_path", [string, ct.c_int, ct.c_int]),
                       ("set_link_readlink_denied", [ct.c_int])):
        fn = getattr(api, name)
        fn.argtypes, fn.restype = args, ct.c_long
    return api


def equal(label, actual, expected):
    if actual != expected:
        raise AssertionError(f"{label}: got {actual!r}, expected {expected!r}")


def run(work):
    api = load(work)
    root, outer, inner, outside = (work / name for name in ("root", "outer", "inner", "outside"))
    deep = root / "a/b/c/d"
    deep.mkdir(parents=True)
    (root / "dev").mkdir()
    (deep / "leaf").touch()
    (root / "a/rel").symlink_to("b/c/d")
    (root / "jump").symlink_to("a/rel")
    (root / "abs").symlink_to("/a/b/c/d")
    (root / "dangling").symlink_to("a/absent")
    (root / "escape").symlink_to("../outside/mark")
    (root / "loop").symlink_to("loop")
    outer.mkdir()
    (outer / "deeper").mkdir()
    inner.mkdir()
    (inner / "mark").touch()
    outside.mkdir()
    (outside / "mark").touch()

    for path, kind in ((deep, stat.S_IFDIR), (deep / "leaf", stat.S_IFREG),
                       (root / "abs", stat.S_IFLNK)):
        equal("raw newfstatat " + path.name, api.raw_kind(os.fsencode(path)), kind)
    equal("init", api.c_init_root(os.fsencode(root)), 0)
    for host, guest in ((inner, "/mnt/deep"), (outer, "/mnt"), (Path("/dev/null"), "/dev/null")):
        equal("bind " + guest, api.c_add_bind(os.fsencode(host) + b":" + guest.encode()), 0)

    calls = (ct.c_ulong * 5).in_dll(api, "calls")
    host = ct.create_string_buffer(PATH_MAX)
    checks = 0

    def check(path, expected, follow=1, fd=FDCWD, report=None):
        nonlocal checks
        ct.memset(calls, 0, ct.sizeof(calls))
        host.value = b""
        r = api.c_path(fd, os.fsencode(path), host, follow)
        actual = r if r else os.fsdecode(host.value)
        equal(f"{path[:70]!r} (follow={follow}, fd={fd})", actual, expected)
        checks += 1
        if report:
            print(f"{report:19s} " + " ".join(f"{n:5}" for n in calls) + f" {sum(calls):5}")
        return tuple(calls)

    print("per c_path           stat  link  open close other total")
    plain = "/a/b/c/d/leaf"
    counts = check(plain, str(deep / "leaf"), report="plain follow")
    nofollow = check(plain, str(deep / "leaf"), 0, report="plain nofollow")
    check("/jump/leaf", str(deep / "leaf"), report="nested relative")
    check("/abs/leaf", str(deep / "leaf"), report="absolute")
    check("/jump/../d/leaf", str(deep / "leaf"))
    check("/abs/leaf", str(deep / "leaf"))
    check("/abs/..", str(deep.parent))
    check("/loop", -errno.ELOOP)
    api.set_link_readlink_denied(1)
    for path, expected in (
        ("/jump/leaf", str(deep / "leaf")),
        ("/jump/../d/leaf", str(deep / "leaf")),
        ("/dangling", -errno.ENOENT),
        ("/escape", -errno.EACCES),
        ("/loop", -errno.ELOOP),
    ):
        check(path, expected, report="EACCES link fallback")
    api.set_link_readlink_denied(0)
    check("/dev/null", "/dev/null", report="single file bind")
    check("/abs/..", str(deep.parent))
    check("/abs", str(root / "abs"), 0)
    check("/abs/", str(deep) + "/", 0)
    check("/dangling", str(root / "a/absent"))
    check("/dangling", str(root / "dangling"), 0)
    check("/loop", -errno.ELOOP, report="symlink loop")
    check("/missing", str(root / "missing"), report="missing final")
    check("/missing", str(root / "missing"), 0)
    check("/missing///", str(root / "missing") + "/", 0)
    check("/missing/child", -errno.ENOENT, report="missing ancestor")
    check("/missing/..", -errno.ENOENT)
    check(plain + "/child", -errno.ENOTDIR, report="regular ancestor")
    check(plain + "/..", -errno.ENOTDIR)
    check(plain + "/", -errno.ENOTDIR, 0)
    check("", -errno.ENOENT)
    check("/../../a//.", str(root / "a"))
    check("/mnt/deep/mark", str(inner / "mark"), report="longest bind")
    check("/mnt/deeper", str(outer / "deeper"))
    equal("bound character device", api.raw_kind(b"/dev/null"), stat.S_IFCHR)
    fd = os.open(inner, os.O_RDONLY | os.O_DIRECTORY)
    try:
        check("mark", str(inner / "mark"), fd=fd, report="relative bind dirfd")
    finally:
        os.close(fd)
    check("mark", -errno.EBADF, fd=-1)
    changing = root / "changing"
    changing.mkdir()
    check("/changing/child", str(changing / "child"), 0)
    changing.rmdir()
    changing.touch()
    check("/changing/child", -errno.ENOTDIR, 0)
    exact = "/" + "x" * (PATH_MAX - 2 - len(os.fsencode(root)))
    check(exact, str(root) + exact, 0)
    check(exact + "x", -errno.ENAMETOOLONG, 0)
    check("/" * PATH_MAX, -errno.ENAMETOOLONG)
    print(f"{checks} path checks passed; raw stat mode matched dir/file/link")

    for path in (plain, "/jump/leaf"):
        samples = []
        for _ in range(5):
            start = time.perf_counter_ns()
            equal("repeat", api.repeat_path(path.encode(), 1, 40), 0)
            samples.append((time.perf_counter_ns() - start) / 40_000)
        print(f"c_path {path}: median {statistics.median(samples):.1f} us/resolve (5 x 40)")
    equal("plain follow syscall mix", counts, (5, 0, 0, 0, 0))
    equal("plain nofollow syscall mix", nofollow, (4, 0, 0, 0, 0))


if __name__ == "__main__":
    out = PROJECT / "out"
    if out.resolve() != out:
        raise ValueError("out/ must be inside the project and not a symlink")
    out.mkdir(exist_ok=True)
    with tempfile.TemporaryDirectory(prefix="path-check-", dir=out) as tmp:
        run(Path(tmp))
