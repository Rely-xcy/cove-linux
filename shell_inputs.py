import hashlib
import io
from pathlib import Path
import tarfile
import tempfile
from urllib.request import urlopen


ROOTFS = "alpine-minirootfs-3.22.8-aarch64.tar.gz"
BUSYBOX = "busybox-1.37.0.tar.bz2"
MUSL = "musl-1.2.5.tar.gz"
APORTS = "https://gitlab.alpinelinux.org/alpine/aports/-/archive"
BB_COMMIT = "2e97d754a30d558f15524b8e422303c8a96832df"
MUSL_COMMIT = "ddaf59b84bc6983a37d6e24d2210c2c4791642bb"
INPUTS = (
    (ROOTFS, "https://dl-cdn.alpinelinux.org/alpine/v3.22/releases/aarch64/" + ROOTFS,
     3971704, "36091efacd083c1cf5a8c837272530bff4fc72db1fbfdef559f52de0d890bca4"),
    (BUSYBOX, "https://busybox.net/downloads/" + BUSYBOX,
     2565764, "3311dff32e746499f4df0d5df04d7eb396382d7e108bb9250e7b519b837043a4"),
    (MUSL, "https://musl.libc.org/releases/" + MUSL,
     1080786, "a9a118bbe84d8764da0ea0d28b3ab3fae8477fc7e4085d90102b8596fc7c75e4"),
    ("busybox-aports.tar.gz", f"{APORTS}/{BB_COMMIT}/aports-{BB_COMMIT}.tar.gz?path=main/busybox",
     73418, "f3969b717e36d97febb6f3694d0de12a94383fc45c150c5cb31b7a75df18e502"),
    ("musl-aports.tar.gz", f"{APORTS}/{MUSL_COMMIT}/aports-{MUSL_COMMIT}.tar.gz?path=main/musl",
     24369, "70fb6631b2b74de800f8802a08753ddcd54394640f88f7c07ea13c882d564a60"),
)


def verified_input(cache, name, url, size, digest):
    path = cache / name
    if path.is_symlink() or (path.exists() and not path.is_file()):
        raise ValueError(f"unexpected cache entry: {path}")
    cached = path.is_file()
    if cached:
        with path.open("rb") as stream:
            data = stream.read(size + 1)
    else:
        print("Fetching " + url, flush=True)
        with urlopen(url, timeout=30) as stream:
            if not stream.geturl().startswith("https://"):
                raise ValueError("non-HTTPS redirect for " + name)
            data = stream.read(size + 1)
    if len(data) != size or hashlib.sha256(data).hexdigest() != digest:
        raise ValueError("size or SHA-256 mismatch for " + str(path if cached else url))
    if not cached:
        with tempfile.TemporaryDirectory(dir=cache) as temporary:
            staged = Path(temporary) / name
            staged.write_bytes(data)
            staged.replace(path)
    return data


def member(archive, name):
    try:
        item = archive.getmember(name)
    except KeyError as error:
        raise ValueError("missing archive member: " + name) from error
    if not item.isreg() or item.size > 2 * 1024 * 1024:
        raise ValueError("unexpected archive member: " + name)
    with archive.extractfile(item) as stream:
        return stream.read()


def shell_files(out):
    cache = out / "shell-inputs"
    if cache.is_symlink():
        raise ValueError("refusing symlinked shell-kit cache")
    cache.mkdir(exist_ok=True)
    data = {row[0]: verified_input(cache, *row) for row in INPUTS}
    with tarfile.open(fileobj=io.BytesIO(data.pop(ROOTFS)), mode="r:gz") as root:
        busybox = member(root, "./bin/busybox")
        musl = member(root, "./lib/ld-musl-aarch64.so.1")
    files = [
        ("/rootfs/bin/busybox", busybox, 0o755),
        ("/rootfs/lib/ld-musl-aarch64.so.1", musl, 0o755),
    ]
    for source, inside, dest in ((BUSYBOX, "busybox-1.37.0/LICENSE", "BusyBox-LICENSE"),
                                 (MUSL, "musl-1.2.5/COPYRIGHT", "musl-COPYRIGHT")):
        with tarfile.open(fileobj=io.BytesIO(data[source]), mode="r:*") as upstream:
            files.append(("/sources/" + dest, member(upstream, inside), 0o644))
    files.extend(("/sources/" + name, content, 0o644) for name, content in data.items())
    notice = ("Unmodified Alpine Linux 3.22.8 (aarch64) runtime files:\n"
              "bin/busybox: busybox 1.37.0-r20 (GPL-2.0-only)\n"
              "lib/ld-musl-aarch64.so.1: musl 1.2.5-r13 (MIT and notices in musl-COPYRIGHT)\n"
              "Guest /bin/sh and libc.so names remain relative symlinks as in Alpine.\n"
              "The corresponding upstream sources, Alpine APKBUILDs, patches and configs are included here.\n"
              "Input SHA-256 and origin:\n")
    notice += "".join(f"{digest}  {url}\n" for _, url, _, digest in INPUTS)
    files.append(("/sources/NOTICE.txt", notice.encode(), 0o644))
    return files
