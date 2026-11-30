import hashlib
from pathlib import Path
import tempfile
from urllib.request import urlopen


ROOTFS = "alpine-minirootfs-3.24.4-aarch64.tar.gz"
ROOTFS_URL = "https://dl-cdn.alpinelinux.org/alpine/v3.24/releases/aarch64/" + ROOTFS
ROOTFS_SIZE = 4029843
ROOTFS_SHA256 = "4b14c18f7e90a063b61462ea1462a5732c154bf6adad594974fe6487cd98a8de"


def verified_rootfs(cache):
    path = cache / ROOTFS
    if path.is_symlink() or (path.exists() and not path.is_file()):
        raise ValueError("unexpected Alpine rootfs cache entry: " + str(path))
    if path.is_file():
        with path.open("rb") as stream:
            data = stream.read(ROOTFS_SIZE + 1)
    else:
        print("Fetching official Alpine Linux 3.24.4 aarch64 minirootfs", flush=True)
        with urlopen(ROOTFS_URL, timeout=30) as stream:
            if not stream.geturl().startswith("https://"):
                raise ValueError("non-HTTPS redirect for Alpine minirootfs")
            data = stream.read(ROOTFS_SIZE + 1)
    if len(data) != ROOTFS_SIZE or hashlib.sha256(data).hexdigest() != ROOTFS_SHA256:
        raise ValueError("size or SHA-256 mismatch for Alpine minirootfs")
    if not path.is_file():
        with tempfile.TemporaryDirectory(dir=cache) as temporary:
            staged = Path(temporary) / ROOTFS
            staged.write_bytes(data)
            staged.replace(path)
    return data


def kit_files(out, binary):
    project = Path(__file__).resolve().parent
    cache = out / "alpine-inputs"
    if cache.is_symlink():
        raise ValueError("refusing symlinked Alpine kit cache")
    cache.mkdir(exist_ok=True)
    rootfs = verified_rootfs(cache)
    readme = f"""Cove Linux + Alpine Linux ARM64 apk test kit

This kit does not bundle Alpine files. setup.sh downloads the official Alpine
3.24.4 aarch64 minirootfs over HTTPS, checks its published SHA-256, and
extracts it into ./alpine-rootfs. The rootfs is private to this test directory.

Use Termux on Android ARM64, and extract this kit into Termux's app-private
$HOME (not /sdcard or shared Download; those filesystems may not preserve
symlinks and executable bits). From the kit directory run:

  sh setup.sh
  sh apk-smoke.sh

apk-smoke.sh installs jq and its dependencies from Alpine's signed v3.24
repositories with normal TLS certificate checks, package ownership handling,
package scripts, and commit hooks enabled. It refuses a rootfs that already
has jq, so use a fresh extraction for each run. It adds a temporary, local
acceptance hook under /etc/apk/commit_hooks.d, verifies that apk ran both its
pre-commit and post-commit stages during the install, then removes the hook.
The stage log remains in the guest rootfs at /var/lib/cove-apk-commit-hook.log.
This proves the apk-tools commit-hook path ran; it does not claim that jq's
package itself has a maintainer script. After installation the script checks
apk's installed-package database and runs the installed jq ELF through Cove;
the expected output is: cove:6

DNS is read from Android net.dns properties, or Termux's
$PREFIX/etc/resolv.conf. To choose a readable resolver file explicitly, pass
its path (including spaces if needed):

  sh apk-smoke.sh "$PREFIX/etc/resolv.conf"

Extract the kit under Termux's app-private $HOME, not shared storage such as
/sdcard or Download, so executable bits and symbolic links are preserved.
setup.sh verifies the pinned official HTTPS archive's byte count and SHA-256,
extracts it without adopting the archive's owner IDs, and refuses to replace
an existing rootfs. APK changes only this private guest rootfs; the script
does not change Android system files, Android permissions, or bind all of
/dev. It does not use --no-chown, --no-scripts, --no-check-certificate,
--allow-untrusted, or --force-no-chroot.

This checks a normal dynamic Alpine userland program, signed HTTPS package
installation, guest root identity, and apk commit-hook execution on this
device. It is not a full distribution, init, service manager, kernel,
container, or complete package-script compatibility test. In particular,
`--root-id` is a user-space guest identity emulator, not Android root. It
emulates CAP_DAC_OVERRIDE for inodes this app already owns: guest UID 0 can
read a mode 000 file or search a mode 000 directory, and the original host
mode is restored before the guest resumes, so nothing is left widened. Paths
the app cannot chmod (foreign owners, read-only mounts, SELinux denials) keep
failing closed, and this smoke test still does not establish full PRoot `-0`
equivalence or any kind of security sandbox.
The minirootfs archive SHA-256 is:
{ROOTFS_SHA256}  {ROOTFS_URL}
"""
    return [
        ("/cove-linux", binary.read_bytes(), 0o755),
        ("/setup.sh", (project / "tests/phone/alpine_setup.sh").read_bytes(), 0o644),
        ("/apk-smoke.sh", (project / "tests/phone/apk_smoke.sh").read_bytes(), 0o644),
        ("/README.txt", readme.encode(), 0o644),
        ("/alpine-rootfs.sha256", f"{ROOTFS_SHA256}  {ROOTFS}\n".encode(), 0o644),
        ("/alpine-rootfs.url", f"{ROOTFS_URL}\n".encode(), 0o644),
        ("/alpine-rootfs.size", f"{ROOTFS_SIZE}\n".encode(), 0o644),
    ]
