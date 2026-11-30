#include "cove.h"

static long identity_calls;
long __real_c_syscall(long nr, long a, long b, long c, long d, long e, long f);
long __wrap_c_syscall(long nr, long a, long b, long c, long d, long e, long f)
{
    if (nr == C_NR_setgid || nr == C_NR_setuid) ++identity_calls;
    return __real_c_syscall(nr, a, b, c, d, e, f);
}

long c_exec(const char *path, char *const argv[], char *const envp[])
{
    (void)path; (void)argv; (void)envp;
    c_fail("unexpected exec in credential module test", 0);
}

long c_signal_action(u64 *args) { (void)args; return -C_ENOSYS; }
long c_signal_mask(u64 *args, struct c_ucontext *uc)
{
    (void)args; (void)uc; return -C_ENOSYS;
}

static void verify_setid(long set_nr, long query_nr, const char *name)
{
    u32 ids[3], after[3];
    u64 args[6] = {0};
    if (c_sys3(query_nr, (long)&ids[0], (long)&ids[1], (long)&ids[2]))
        c_fail("getresid must succeed", 0);
    args[0] = ids[0];
    if (c_dispatch(set_nr, args, 0)) c_fail(name, -C_EPERM);
    args[0] = ids[2];
    if (c_dispatch(set_nr, args, 0)) c_fail(name, -C_EPERM);
    u32 unrelated = 0;
    while (unrelated == ids[0] || unrelated == ids[1] || unrelated == ids[2]) ++unrelated;
    args[0] = unrelated;
    if (c_dispatch(set_nr, args, 0) != -C_EPERM)
        c_fail("unrelated identity change must fail EPERM", 0);
    if (c_sys3(query_nr, (long)&after[0], (long)&after[1], (long)&after[2]) ||
        memcmp(ids, after, sizeof(ids)))
        c_fail("identity emulator changed host credentials", 0);
}

void c_start(u64 *stack)
{
    (void)stack;
    verify_setid(C_NR_setgid, C_NR_getresgid, "setgid(real/saved gid) must succeed");
    verify_setid(C_NR_setuid, C_NR_getresuid, "setuid(real/saved uid) must succeed");
    if (identity_calls) c_fail("identity change reached Android kernel", 0);
    c_exit(0);
}
