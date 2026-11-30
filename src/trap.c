#include "cove.h"

struct c_bpf { u16 code; u8 jt, jf; u32 k; };
struct c_program { u16 len; struct c_bpf *filter; };
struct c_sigsys_info { int signo, error, code, pad; u64 address; int nr; u32 arch; };
_Static_assert(__builtin_offsetof(struct c_sigsys_info, nr) == 24, "AArch64 SIGSYS ABI");
#define C_TRAP_TAG 0x4356U
#define C_AUDIT_ARCH_AARCH64 0xc00000b7U
#define C_SIGSYS_MASK (1UL << (31 - 1))
#define C_UNBLOCKABLE_MASK ((1UL << (9 - 1)) | (1UL << (19 - 1)) | C_SIGSYS_MASK)
extern char c_syscall_begin[], c_syscall_end[];
static struct c_sigaction user_sigsys;
static _Atomic int saw_probe;

static void c_report_external_sigsys(const struct c_sigsys_info *info,
                                     const struct c_ucontext *uc)
{
    c_print("cove-linux: external SIGSYS code="); c_number(info ? info->code : -1);
    c_print(" errno="); c_number(info ? info->error : -1);
    if (info && info->code == 1) {
        c_print(" arch="); c_number((long)info->arch);
        c_print(" syscall="); c_number(info->nr);
        c_print(" call="); c_number((long)info->address);
    } else {
        c_print(" arch=n/a syscall=n/a call=n/a");
    }
    c_print(" pc="); c_number(uc ? (long)uc->machine.pc : -1);
    c_print(" arg0="); c_number(uc ? (long)uc->machine.regs[0] : -1);
    c_print(" arg1="); c_number(uc ? (long)uc->machine.regs[1] : -1);
    c_print(" x8="); c_number(uc ? (long)uc->machine.regs[8] : -1);
    c_print("\n");
}

static void handle_sigsys(int signal, const struct c_sigsys_info *info, void *context)
{
    struct c_ucontext *uc = context;
    if (!info || info->code != 1) {
        c_report_external_sigsys(info, uc);
        if (user_sigsys.handler == 1) return;
        if (user_sigsys.handler > 1) {
            if (user_sigsys.flags & 4)
                ((void (*)(int, const void *, void *))user_sigsys.handler)(signal, info, context);
            else ((void (*)(int))user_sigsys.handler)(signal);
            return;
        }
        c_exit(128 + signal);
    }
    if (info->error != C_TRAP_TAG || info->arch != C_AUDIT_ARCH_AARCH64) {
        c_report_external_sigsys(info, uc);
        c_fail("seccomp/SIGSYS from outside the engine filter", 0);
    }
    u64 args[6];
    for (int i = 0; i < 6; ++i) args[i] = uc->machine.regs[i];
    long nr = info->nr;
    if (nr == C_NR_getcwd && !args[0] && !args[1]) saw_probe = 1;
#ifdef COVE_TRACE
    c_print("sigsys nr="); c_number(nr);
    c_print(" x8="); c_number((long)uc->machine.regs[8]);
    c_print(" a0="); c_number((long)args[0]); c_print("\n");
#endif
    uc->machine.regs[0] = (u64)c_dispatch(nr, args, uc);
}

static long install_signals(void)
{
    struct c_sigaction action = {
        .handler = (u64)handle_sigsys,
        .flags = 4UL | 0x04000000UL,
        .restorer = (u64)c_sigreturn,
        .mask = 0
    };
    return c_sys4(C_NR_rt_sigaction, 31, (long)&action, 0, 8);
}

long c_signal_action(u64 *a)
{
    if (a[3] != 8) return -C_EINVAL;
    struct c_sigaction next;
    if (a[1]) memcpy(&next, (void *)a[1], sizeof(next));
    if ((int)a[0] != 31) {
        if (a[1]) next.mask &= ~C_SIGSYS_MASK;
        return c_sys4(C_NR_rt_sigaction, a[0], a[1] ? (long)&next : 0, a[2], a[3]);
    }
    if (a[2]) memcpy((void *)a[2], &user_sigsys, sizeof(user_sigsys));
    if (a[1]) user_sigsys = next;
    return 0;
}

long c_signal_mask(u64 *a, struct c_ucontext *uc)
{
    if (a[3] != sizeof(uc->mask)) return -C_EINVAL;
    /* rt_sigreturn restores this word, not the SIGSYS handler's live mask. */
    u64 old = uc->mask & ~C_UNBLOCKABLE_MASK;
    if (a[1]) {
        int how = (int)a[0];
        if (how < 0 || how > 2) return -C_EINVAL;
        u64 set;
        memcpy(&set, (const void *)a[1], sizeof(set));
        if (how == 0) set = old | set;
        else if (how == 1) set = old & ~set;
        uc->mask = set & ~C_UNBLOCKABLE_MASK;
    }
    if (a[2]) memcpy((void *)a[2], &old, sizeof(old));
    return 0;
}

static long install_filter(void)
{
    static const int trapped[] = {
        C_NR_setuid, C_NR_setgid, C_NR_getcwd, C_NR_inotify_add_watch, C_NR_mknodat, C_NR_mkdirat,
        C_NR_unlinkat, C_NR_symlinkat, C_NR_linkat, C_NR_renameat,
        C_NR_statfs, C_NR_truncate, C_NR_faccessat, C_NR_chdir, C_NR_chroot,
        C_NR_fchmodat, C_NR_fchownat, C_NR_openat, C_NR_readlinkat,
        C_NR_newfstatat, C_NR_utimensat, C_NR_rt_sigaction, C_NR_rt_sigprocmask,
        C_NR_brk, C_NR_execve, C_NR_renameat2, C_NR_execveat, C_NR_statx,
        C_NR_faccessat2
    };
    static const int root_traps[] = {
        C_NR_getuid, C_NR_geteuid, C_NR_getgid, C_NR_getegid,
        C_NR_getresuid, C_NR_getresgid, C_NR_setresuid, C_NR_setresgid,
        C_NR_setreuid, C_NR_setregid, C_NR_setfsuid, C_NR_setfsgid,
        C_NR_getgroups, C_NR_setgroups, C_NR_fstat, C_NR_fchown,
        C_NR_fchdir, C_NR_close, C_NR_close_range, C_NR_dup, C_NR_dup3,
        C_NR_fcntl, C_NR_fchmodat2, C_NR_setxattr, C_NR_lsetxattr, C_NR_getxattr,
        C_NR_lgetxattr, C_NR_listxattr, C_NR_llistxattr, C_NR_removexattr, C_NR_lremovexattr,
        C_NR_capset, C_NR_unshare, C_NR_mount, C_NR_umount2, C_NR_pivot_root, C_NR_setns,
        C_NR_name_to_handle_at, C_NR_open_by_handle_at, C_NR_clone3, C_NR_openat2
    };
    u64 begin = (u64)c_syscall_begin, end = (u64)c_syscall_end;
    if ((begin >> 32) != (end >> 32)) return -C_EINVAL;
    struct c_bpf filter[18 + 2 * (sizeof(trapped) + sizeof(root_traps)) / sizeof(int)];
    usize n = 0;
#define EMIT(c, t, f, v) do { filter[n++] = (struct c_bpf){c, t, f, (u32)(v)}; } while (0)
    EMIT(0x20, 0, 0, 4);
    EMIT(0x15, 1, 0, C_AUDIT_ARCH_AARCH64);
    EMIT(0x06, 0, 0, 0x80000000U);
    EMIT(0x20, 0, 0, 12);
    EMIT(0x15, 0, 4, begin >> 32);
    EMIT(0x20, 0, 0, 8);
    EMIT(0x35, 0, 2, (u32)begin);
    EMIT(0x35, 1, 0, (u32)end);
    EMIT(0x06, 0, 0, 0x7fff0000U);
    EMIT(0x20, 0, 0, 0);
    if (c_config.root_id) {
        /* Separate processes may not share a mutable descriptor table containing our anchors. */
        EMIT(0x15, 0, 6, C_NR_clone);
        EMIT(0x20, 0, 0, 16);
        EMIT(0x45, 2, 0, 0x10020000U);
        EMIT(0x45, 2, 0, 0x10000U);
        EMIT(0x45, 0, 1, 0x400U);
        EMIT(0x06, 0, 0, 0x00050000U | C_EPERM);
        EMIT(0x06, 0, 0, 0x7fff0000U);
    }
    for (usize i = 0; i < sizeof(trapped) / sizeof(trapped[0]); ++i) {
        EMIT(0x15, 0, 1, trapped[i]);
        EMIT(0x06, 0, 0, 0x00030000U | C_TRAP_TAG);
    }
    if (c_config.root_id) {
        for (usize i = 0; i < sizeof(root_traps) / sizeof(root_traps[0]); ++i) {
            EMIT(0x15, 0, 1, root_traps[i]);
            EMIT(0x06, 0, 0, 0x00030000U | C_TRAP_TAG);
        }
    }
    EMIT(0x06, 0, 0, 0x7fff0000U);
#undef EMIT
    struct c_program program = { (u16)n, filter };
    long r = c_sys5(C_NR_prctl, 38, 1, 0, 0, 0);
    if (r < 0) return r;
    return c_sys3(C_NR_seccomp, 1, 0, (long)&program);
}

void c_require_backend(int inherited)
{
    long r = install_signals();
    if (r < 0) c_fail("seccomp/SIGSYS: cannot install handler", r);
    u64 sigsys = 1UL << (31 - 1);
    r = c_sys4(C_NR_rt_sigprocmask, 1, (long)&sigsys, 0, 8);
    if (r < 0) c_fail("seccomp/SIGSYS: cannot unblock SIGSYS", r);
    if (!inherited) {
        r = install_filter();
        if (r < 0) c_fail("seccomp/SIGSYS: cannot install filter", r);
    }

    /* A kernel errno alone does not prove the handler ran and restored x0. */
    saw_probe = 0;
    r = c_probe_syscall();
    if (!saw_probe || r != -C_EINVAL)
        c_fail("seccomp/SIGSYS round-trip unavailable; guest not started",
               c_is_error(r) && r != -C_EINVAL ? r : -C_ENOTSUP);
}
