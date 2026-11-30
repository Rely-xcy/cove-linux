#include "cove.h"

#define BIT(n) (1UL << ((n) - 1))
#define CHILD BIT(17)
#define USR2 BIT(12)
#define RESERVED (BIT(9) | BIT(19) | BIT(31))

static const struct mask_case {
    const char *name;
    int how, size, has_set, old_offset;
    u64 before, input, after;
    long result;
} cases[] = {
    {"block",    0, 8, 1, 0, CHILD, USR2 | RESERVED, CHILD | USR2, 0},
    {"unblock",  1, 8, 1, 0, CHILD | USR2, CHILD, USR2, 0},
    {"set",      2, 8, 1, 1, CHILD, BIT(64) | RESERVED, BIT(64), 0},
    {"query",   -1, 8, 0, 0, CHILD, 0, CHILD, 0},
    {"bad how",  3, 8, 1, 0, CHILD, USR2, CHILD, -C_EINVAL},
    {"bad size", 2, 4, 1, 0, CHILD, USR2, CHILD, -C_EINVAL},
};
static volatile int step, deliveries, failed;

/* The real dispatcher links exec from the launcher's c_start translation unit. */
long c_exec(const char *path, char *const argv[], char *const envp[])
{
    (void)path; (void)argv; (void)envp;
    c_fail("unexpected exec in signal module test", 0);
}

static void expect(const char *what, long got, long want)
{
    if (got == want) return;
    c_print(cases[step].name); c_print(": "); c_print(what);
    c_print(" got="); c_number(got); c_print(" want="); c_number(want); c_print("\n");
    failed = 1;
}

static u64 kernel_mask(void)
{
    u64 mask;
    long r = c_sys4(C_NR_rt_sigprocmask, 0, 0, (long)&mask, sizeof(mask));
    if (r < 0) c_fail("query kernel signal mask", r);
    return mask;
}

static void on_usr1(int signal, void *info, void *context)
{
    (void)info;
    const struct mask_case *t = &cases[step];
    struct c_ucontext *uc = context;
    ++deliveries;
    expect("signal", signal, 10);
    expect("frame at entry", uc->mask, t->before);
    u64 live = kernel_mask();
    expect("handler mask", live, t->before | BIT(10) | BIT(13));

    u8 buf[sizeof(u64) + 2] = {0};
    u8 *out = buf + t->old_offset;
    u64 untouched, old;
    memcpy(buf, &t->input, sizeof(t->input));
    memcpy(&untouched, out, sizeof(untouched));
    out[sizeof(old)] = 0xa5;
    u64 a[] = {(u64)(long)t->how, t->has_set ? (u64)buf : 0, (u64)out, (u64)t->size, 0, 0};
    expect("syscall result", c_dispatch(C_NR_rt_sigprocmask, a, uc), t->result);
    memcpy(&old, out, sizeof(old));
    expect("old mask", old, t->result ? untouched : t->before);
    expect("output guard", out[sizeof(old)], 0xa5);
    expect("frame before return", uc->mask, t->after);
    expect("live mask before return", kernel_mask(), live);
}

void c_start(u64 *sp)
{
    (void)sp;
    struct c_sigaction action = {(u64)on_usr1, 4UL | 0x04000000UL, (u64)c_sigreturn, BIT(13) | BIT(31)};
    u64 a[] = {10, (u64)&action, 0, sizeof(u64), 0, 0};
    long r = c_dispatch(C_NR_rt_sigaction, a, 0);
    if (r < 0) c_fail("install SIGUSR1 handler", r);
    expect("action input unchanged", action.mask, BIT(13) | BIT(31));
    struct c_sigaction actual;
    r = c_sys4(C_NR_rt_sigaction, 10, 0, (long)&actual, sizeof(u64));
    if (r < 0) c_fail("query SIGUSR1 action", r);
    expect("installed action mask", actual.mask, BIT(13));

    long pid = c_sys0(C_NR_getpid), tid = c_sys0(C_NR_gettid);
    for (usize i = 0; i < sizeof(cases) / sizeof(*cases); ++i) {
        step = (int)i;
        r = c_sys4(C_NR_rt_sigprocmask, 2, (long)&cases[i].before, 0, sizeof(u64));
        if (r < 0) c_fail("set baseline signal mask", r);
        r = c_sys3(C_NR_tgkill, pid, tid, 10);
        if (r < 0) c_fail("deliver SIGUSR1", r);
        expect("delivery count", deliveries, (long)i + 1);
        expect("kernel mask after rt_sigreturn", kernel_mask(), cases[i].after);
    }
    c_exit(failed);
}
