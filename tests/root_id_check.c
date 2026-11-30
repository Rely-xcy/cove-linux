#include "cove.h"
#include <sys/stat.h>

static long chown_calls, setid_calls;
static long host_owner, host_group;

long __real_c_syscall(long nr, long a, long b, long c, long d, long e, long f);
long __wrap_c_syscall(long nr, long a, long b, long c, long d, long e, long f)
{
    if (nr == C_NR_setuid || nr == C_NR_setgid || nr == C_NR_setreuid ||
        nr == C_NR_setregid || nr == C_NR_setresuid || nr == C_NR_setresgid)
        ++setid_calls;
    if (nr == C_NR_fchownat) {
        ++chown_calls;
        host_owner = c;
        host_group = d;
    }
    return __real_c_syscall(nr, a, b, c, d, e, f);
}

long c_exec(const char *path, char *const argv[], char *const envp[])
{
    (void)path; (void)argv; (void)envp;
    c_fail("unexpected exec in root-id module test", 0);
}

long c_signal_action(u64 *args) { (void)args; return -C_ENOSYS; }
long c_signal_mask(u64 *args, struct c_ucontext *uc)
{
    (void)args; (void)uc; return -C_ENOSYS;
}

static void require(int condition, const char *message)
{
    if (!condition) c_fail(message, 0);
}

static int read_marker(const char *path, char expected)
{
    struct c_location loc = {.fd = -1, .parent = -1};
    long r = c_lookup(C_AT_FDCWD, path, 1, &loc);
    if (r < 0 || loc.fd < 0) { c_put(&loc); return 0; }
    char proc[40]; c_proc_fd(loc.fd, proc);
    long fd = c_sys4(C_NR_openat, C_AT_FDCWD, (long)proc, C_O_RDONLY, 0);
    c_put(&loc);
    if (fd < 0) return 0;
    char value = 0;
    r = c_sys3(C_NR_read, fd, (long)&value, 1);
    c_sys1(C_NR_close, fd);
    return r == 1 && value == expected;
}

void c_start(u64 *stack)
{
    usize argc = stack[0];
    char **argv = (char **)(stack + 1);
    struct c_config config = {0};
    struct stat st;
    u32 id[3] = {123, 456, 789}, host_before[6], host_after[6];
    u32 groups[2] = {19, 27};
    u64 args[6] = {0};
    if (argc != 2) c_fail("rootfs argument required", -C_EINVAL);
    if (c_sys3(C_NR_getresuid, (long)&host_before[0], (long)&host_before[1], (long)&host_before[2]) ||
        c_sys3(C_NR_getresgid, (long)&host_before[3], (long)&host_before[4], (long)&host_before[5]))
        c_fail("read actual host credentials", 0);
    c_config = config;
    c_config.root_id = 1;
    c_config.host_uid = host_before[0]; c_config.host_euid = host_before[1]; c_config.host_suid = host_before[2];
    c_config.host_gid = host_before[3]; c_config.host_egid = host_before[4]; c_config.host_sgid = host_before[5];
    c_config.guest_uid = c_config.guest_euid = c_config.guest_suid = 0;
    c_config.guest_gid = c_config.guest_egid = c_config.guest_sgid = 0;
    c_config.guest_fsuid = c_config.guest_fsgid = 0;
    c_config.group_count = 1; c_groups[0] = 0;
    if (c_init_root(argv[1]) < 0) c_fail("initialize anchored rootfs", 0);

    require(c_dispatch(C_NR_getuid, args, 0) == 0, "guest getuid must report root");
    require(c_dispatch(C_NR_geteuid, args, 0) == 0, "guest geteuid must report root");
    require(c_dispatch(C_NR_getgid, args, 0) == 0, "guest getgid must report root");
    require(c_dispatch(C_NR_getegid, args, 0) == 0, "guest getegid must report root");
    args[0] = (u64)&id[0]; args[1] = (u64)&id[1]; args[2] = (u64)&id[2];
    require(c_dispatch(C_NR_getresuid, args, 0) == 0 && !id[0] && !id[1] && !id[2],
            "guest getresuid must report all zero IDs");
    id[0] = id[1] = id[2] = 123;
    require(c_dispatch(C_NR_getresgid, args, 0) == 0 && !id[0] && !id[1] && !id[2],
            "guest getresgid must report all zero IDs");
    args[0] = 2; args[1] = (u64)groups;
    require(c_dispatch(C_NR_setgroups, args, 0) == 0 && c_config.group_count == 2 &&
            c_groups[0] == 19 && c_groups[1] == 27, "guest root setgroups must be virtual");
    args[0] = 2; args[1] = (u64)id;
    require(c_dispatch(C_NR_getgroups, args, 0) == 2 && id[0] == 19 && id[1] == 27,
            "guest getgroups must return the virtual supplemental groups");

    char cwd_before[C_PATH_MAX], cwd_after[C_PATH_MAX];
    long cwd_length = c_sys2(C_NR_getcwd, (long)cwd_before, sizeof(cwd_before));
    require(cwd_length > 0, "capture actual host cwd before guest chroot");
    args[0] = (u64)"/tmp";
    require(c_dispatch(C_NR_chroot, args, 0) == 0 && c_config.root_chrooted &&
            !c_strcmp(c_config.chroot_guest, "/tmp"), "guest chroot must pin the requested root directory");
    cwd_length = c_sys2(C_NR_getcwd, (long)cwd_after, sizeof(cwd_after));
    require(cwd_length > 0 && !c_strcmp(cwd_before, cwd_after),
            "guest chroot must not change the host process cwd");
    require(read_marker("/probe", 'P'), "absolute paths must resolve inside the pinned chroot object");
    require(read_marker("/../probe", 'P'), ".. at guest root must not escape the chroot object");
    require(read_marker("/absolute-probe", 'P'), "absolute symlink targets must remain inside chroot");
    char old_root_path[C_PATH_MAX], renamed_root_path[C_PATH_MAX];
    if (c_copy(old_root_path, sizeof(old_root_path), c_config.root) < 0 ||
        c_copy(renamed_root_path, sizeof(renamed_root_path), c_config.root) < 0)
        c_fail("copy private rootfs path", 0);
    usize root_length = c_strlen(c_config.root);
    c_copy(old_root_path + root_length, sizeof(old_root_path) - root_length, "/tmp");
    c_copy(renamed_root_path + root_length, sizeof(renamed_root_path) - root_length, "/renamed");
    require(c_sys5(C_NR_renameat, C_AT_FDCWD, (long)old_root_path,
                   C_AT_FDCWD, (long)renamed_root_path, 0) == 0,
            "rename the private host directory after guest chroot");
    require(read_marker("/probe", 'P') && read_marker("/absolute-probe", 'P'),
            "the pinned jail and its symlinks must survive a host-side rename");

    int outside_fd = (int)c_sys4(C_NR_openat, C_AT_FDCWD, (long)"/etc", C_O_PATH | C_O_DIRECTORY, 0);
    if (outside_fd >= 0) {
        struct c_location loc;
        require(c_lookup(outside_fd, "passwd", 1, &loc) < 0,
                "a pre-jail host directory fd must not become a guest dirfd");
        c_sys1(C_NR_close, outside_fd);
    }

    args[0] = C_AT_FDCWD; args[1] = (u64)"/owner"; args[2] = 0; args[3] = 0; args[4] = 0;
    require(c_dispatch(C_NR_fchownat, args, 0) == 0 && chown_calls == 1,
            "guest root chown to guest root must map to the app owner and succeed");
    require(host_owner == (long)c_config.host_uid && host_group == (long)c_config.host_gid,
            "only app-owned identity may be passed to the Android kernel");
    args[2] = 1234; args[3] = 2345;
    args[4] = 0;
    require(c_dispatch(C_NR_fchownat, args, 0) == 0 && chown_calls == 1,
            "guest-only service-account ownership must be simulated without host chown");
    require(c_config.guest_euid == 0, "guest chown must not alter guest credentials");

    args[0] = C_AT_FDCWD; args[1] = (u64)"/owner"; args[2] = (u64)&st; args[3] = 0;
    require(c_dispatch(C_NR_newfstatat, args, 0) == 0 && st.st_uid == 0 && st.st_gid == 0,
            "app-owned file must appear root-owned while guest root is active");
    u8 statx[256] = {0};
    args[0] = C_AT_FDCWD; args[1] = (u64)"/owner"; args[2] = 0;
    args[3] = 0x18; args[4] = (u64)statx;
    require(c_dispatch(C_NR_statx, args, 0) == 0 &&
            !((u32 *)statx)[5] && !((u32 *)statx)[6],
            "statx must report guest owner IDs in the anchored jail");

    args[0] = 1234;
    require(c_dispatch(C_NR_setuid, args, 0) == 0 && c_dispatch(C_NR_getuid, args, 0) == 1234 &&
            c_dispatch(C_NR_geteuid, args, 0) == 1234, "guest setuid must update only virtual credentials");
    require(c_dispatch(C_NR_setuid, (u64[6]){0}, 0) == -C_EPERM,
            "a dropped guest uid must not regain guest root");
    args[0] = C_AT_FDCWD; args[1] = (u64)"/owner"; args[2] = (u64)&st; args[3] = 0;
    require(c_dispatch(C_NR_newfstatat, args, 0) == 0 && st.st_uid == 1234,
            "stat must reflect the active guest real uid after drop");
    args[2] = 0; args[3] = 0; args[4] = 0;
    require(c_dispatch(C_NR_fchownat, args, 0) == -C_EPERM && chown_calls == 1,
            "a dropped guest uid must not use root-only ownership changes");

    config = c_config; config.root_id = 0; c_config = config;
    args[0] = 1234;
    require(c_dispatch(C_NR_setuid, args, 0) != 0, "ordinary mode must not gain guest root");
    if (c_sys3(C_NR_getresuid, (long)&host_after[0], (long)&host_after[1], (long)&host_after[2]) ||
        c_sys3(C_NR_getresgid, (long)&host_after[3], (long)&host_after[4], (long)&host_after[5]) ||
        memcmp(host_before, host_after, sizeof(host_before)))
        c_fail("guest root mode changed actual host credentials", 0);
    require(!setid_calls, "virtual setid calls must never reach the Android kernel");
    c_exit(0);
}
