#include "cove.h"
#include <sys/stat.h>

/* Guest fixtures created by tests/run.py inside the private rootfs. */
#define SEALED_GUEST "/sealed"
#define SEALED_DATA "cove-sealed-data\n"
#define LOCKED_GUEST "/locked"
#define LOCKED_FILE_GUEST "/locked/open"
#define LOCKED_DATA "cove-locked-data\n"
#define PLAIN_GUEST "/plain"
#define PLAIN_DATA "cove-plain-data\n"
#define UNPRIVILEGED_ID 65534

static int chmod_calls, fail_retry, fail_restore, calls;
long __real_c_syscall(long, long, long, long, long, long, long);
long __wrap_c_syscall(long nr, long a, long b, long c, long d, long e, long f)
{
    ++calls;
    if (nr == C_NR_fchmodat) {
        ++chmod_calls;
        if (c == 0 && fail_restore) { --fail_restore; return -C_EINTR; }
    }
    if (nr == C_NR_openat && fail_retry && !(c & C_O_PATH) && chmod_calls) {
        fail_retry = 0;
        return -C_EIO;
    }
    return __real_c_syscall(nr, a, b, c, d, e, f);
}

long c_exec(const char *path, char *const argv[], char *const envp[])
{
    (void)path; (void)argv; (void)envp;
    c_fail("unexpected exec in guest DAC module test", 0);
}

long c_signal_action(u64 *args) { (void)args; return -C_ENOSYS; }
long c_signal_mask(u64 *args, struct c_ucontext *uc)
{
    (void)args; (void)uc; return -C_ENOSYS;
}

/* A root host bypasses every DAC bit this module asserts, so the probe hands
   the fixture rootfs to an unprivileged uid and drops to it first; that is the
   identity the engine carries on Android, where guest root must be emulated.
   The rootfs directory itself is included, otherwise a host that enforces
   search permission would deny every relative lookup below it. */
static void become_unprivileged_host(void)
{
    static const char *const fixtures[] = {"sealed", "locked", "locked/open", "plain", "."};
    u32 ids[3];
    if (c_sys3(C_NR_getresuid, (long)&ids[0], (long)&ids[1], (long)&ids[2]) < 0)
        c_fail("read the actual host credentials", 0);
    if (ids[1]) return;
    for (unsigned i = 0; i < sizeof(fixtures) / sizeof(fixtures[0]); ++i)
        if (c_sys5(C_NR_fchownat, C_AT_FDCWD, (long)fixtures[i],
                   UNPRIVILEGED_ID, UNPRIVILEGED_ID, 0) < 0)
            c_fail("hand a DAC fixture to the unprivileged host identity", 0);
    if (c_sys3(C_NR_setresgid, UNPRIVILEGED_ID, UNPRIVILEGED_ID, UNPRIVILEGED_ID) < 0 ||
        c_sys3(C_NR_setresuid, UNPRIVILEGED_ID, UNPRIVILEGED_ID, UNPRIVILEGED_ID) < 0)
        c_fail("drop to the unprivileged host identity", 0);
}

static void require(int condition, const char *message)
{
    if (!condition) c_fail(message, 0);
}

static void host_path(char *out, const char *root, const char *guest)
{
    if (c_copy(out, C_PATH_MAX, root) < 0) c_fail("copy the private rootfs path", 0);
    usize length = c_strlen(out);
    if (c_copy(out + length, C_PATH_MAX - length, guest) < 0)
        c_fail("append a fixture path to the private rootfs", 0);
}

static long guest_open(const char *guest, long flags)
{
    u64 args[6] = {0};
    args[0] = C_AT_FDCWD; args[1] = (u64)guest; args[2] = (u64)flags;
    return c_dispatch(C_NR_openat, args, 0);
}

static void require_content(const char *guest, const char *expected, const char *message)
{
    char buffer[64];
    long fd = guest_open(guest, C_O_RDONLY);
    if (fd < 0) c_fail(message, fd);
    long r = c_sys3(C_NR_read, fd, (long)buffer, sizeof(buffer));
    c_sys1(C_NR_close, fd);
    if (r < 0) c_fail(message, r);
    usize length = c_strlen(expected);
    if ((usize)r != length || memcmp(buffer, expected, length)) c_fail(message, 0);
}

static void require_host_mode(const char *path, unsigned expected, const char *message)
{
    struct stat st;
    long r = c_sys4(C_NR_newfstatat, C_AT_FDCWD, (long)path, (long)&st, 0);
    if (r < 0) c_fail("stat the host inode behind a guest DAC fixture", r);
    unsigned mode = st.st_mode & 07777u;
    if (mode == expected) return;
    char digits[4];
    for (int i = 3; i >= 0; --i) { digits[i] = (char)('0' + (mode & 7u)); mode >>= 3; }
    c_print("host mode 0");
    c_sys3(C_NR_write, 2, (long)digits, sizeof(digits));
    c_print("\n");
    c_fail(message, 0);
}

void c_start(u64 *stack)
{
    usize argc = stack[0];
    char **argv = (char **)(stack + 1);
    struct c_config config;
    u32 host[6];
    u64 args[6] = {0};
    char path[C_PATH_MAX];
    const char *root = ".";
    if (argc != 2) c_fail("rootfs argument required", -C_EINVAL);
    if (c_sys1(C_NR_chdir, (long)argv[1]) < 0) c_fail("enter the private rootfs directory", 0);
    become_unprivileged_host();
    if (c_sys3(C_NR_getresuid, (long)&host[0], (long)&host[1], (long)&host[2]) ||
        c_sys3(C_NR_getresgid, (long)&host[3], (long)&host[4], (long)&host[5]))
        c_fail("read actual host credentials", 0);
    config = c_config;
    config.host_uid = host[0]; config.host_euid = host[1]; config.host_suid = host[2];
    config.host_gid = host[3]; config.host_egid = host[4]; config.host_sgid = host[5];
    config.guest_uid = host[0]; config.guest_euid = host[1]; config.guest_suid = host[2];
    config.guest_gid = host[3]; config.guest_egid = host[4]; config.guest_sgid = host[5];
    config.guest_fsuid = host[1]; config.guest_fsgid = host[4];
    config.root_id = 0;
    c_config = config;
    if (c_init_root(root) < 0) c_fail("initialize the plain rootfs anchor", 0);

    /* Without --root-id the guest keeps the actual host identity.  The probe
       already became unprivileged, so DAC really applies to this lookup. */
    require(c_dispatch(C_NR_getuid, args, 0) == (long)host[0],
            "guest getuid must report the actual host uid without guest root");
    {
        long fd = guest_open(SEALED_GUEST, C_O_RDONLY);
        if (fd >= 0) {
            c_sys1(C_NR_close, fd);
            c_fail("a mode 000 file must not open without guest root", 0);
        }
        if (fd != -C_EACCES)
            c_fail("a mode 000 file must fail with EACCES without guest root", fd);
    }
    require_content(PLAIN_GUEST, PLAIN_DATA, "an ordinary file must stay readable without guest root");

    config = c_config;
    config.root_id = 1;
    config.guest_uid = config.guest_euid = config.guest_suid = 0;
    config.guest_gid = config.guest_egid = config.guest_sgid = 0;
    config.guest_fsuid = config.guest_fsgid = 0;
    config.group_count = 1; c_groups[0] = 0;
    c_config = config;
    if (c_init_root(root) < 0) c_fail("initialize the guest root anchor", 0);
    require(c_dispatch(C_NR_getuid, args, 0) == 0, "guest getuid must report root");

    chmod_calls = calls = 0;
    for (int i = 0; i < 64; ++i)
        require_content(PLAIN_GUEST, PLAIN_DATA, "guest root reads an ordinary file");
    int total = calls;
    c_print("read64 calls="); c_number(total);
    c_print(" fchmodat="); c_number(chmod_calls); c_print("\n");
    require(!chmod_calls, "reading an ordinary file must not chmod it");
    long competing = c_sys4(C_NR_openat, c_config.root_fd, (long)".", C_O_DIRECTORY | C_O_CLOEXEC, 0);
    require(competing >= 0 && c_sys2(C_NR_flock, competing, C_LOCK_EX_NB) == 0, "hold guard concurrently");
    require(guest_open(SEALED_GUEST, C_O_RDONLY) == -C_EACCES, "busy DAC guard must fail closed");
    c_sys1(C_NR_close, competing);
    require(!chmod_calls, "no chmod without the DAC guard");
    host_path(path, c_config.root, "/sealed:/bound");
    require(c_add_bind(path) == 0, "bind DAC fixture");
    require(guest_open("/bound", C_O_RDONLY) == -C_EACCES && !chmod_calls, "do not relax a bind");
    u64 access[6] = {C_AT_FDCWD, (u64)SEALED_GUEST, 1};
    require(c_dispatch(C_NR_faccessat, access, 0) == -C_EACCES && !chmod_calls,
            "mode 000 must not become executable");
    fail_retry = 1;
    require(guest_open(SEALED_GUEST, C_O_RDONLY) == -C_EIO, "preserve the failed retry error");
    require_host_mode("sealed", 0, "failed open must restore mode");
    chmod_calls = 0;
    fail_restore = 1;
    require_content(SEALED_GUEST, SEALED_DATA, "guest root must read the content of a mode 000 file");
    require(!fail_restore && chmod_calls == 3, "retry an interrupted restore");
    host_path(path, c_config.root, SEALED_GUEST);
    require_host_mode(path, 0, "sealed file mode must return to 000 after guest root access");

    struct c_location loc;
    require(c_lookup(C_AT_FDCWD, LOCKED_FILE_GUEST, 1, &loc) == 0 && loc.fd >= 0,
            "lookup outside dispatch must traverse the directory");
    c_put(&loc);
    require_host_mode("locked", 0, "standalone lookup must restore directory mode");
    require(guest_open("/locked/nonexistent", C_O_RDONLY) == -C_ENOENT, "missing child remains missing");
    require_host_mode("locked", 0, "missing child lookup must restore directory mode");
    long created = guest_open("/locked/new", C_O_WRONLY | C_O_CREAT | C_O_EXCL);
    require(created >= 0, "create inside a locked directory");
    c_sys1(C_NR_close, created);
    require_host_mode("locked", 0, "create must restore parent mode");
    u64 remove[6] = {C_AT_FDCWD, (u64)"/locked/new"};
    require(c_dispatch(C_NR_unlinkat, remove, 0) == 0, "unlink inside a locked directory");
    require_host_mode("locked", 0, "unlink must restore parent mode");
    require_content(LOCKED_FILE_GUEST, LOCKED_DATA,
                    "guest root must read a file inside a mode 000 directory");
    host_path(path, c_config.root, LOCKED_GUEST);
    require_host_mode(path, 0, "locked directory mode must return to 000 after guest root access");

    args[0] = C_AT_FDCWD; args[1] = (u64)PLAIN_GUEST; args[2] = 0600; args[3] = 0;
    long r = c_dispatch(C_NR_fchmodat, args, 0);
    if (r < 0) c_fail("guest root chmod must succeed", r);
    host_path(path, c_config.root, PLAIN_GUEST);
    require_host_mode(path, 0600, "guest chmod must persist in the host inode mode");
    c_exit(0);
}
