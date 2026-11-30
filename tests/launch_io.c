#include "cove.h"

long __real_c_syscall(long, long, long, long, long, long, long);
void __real_c_require_backend(int);
void __real_c_enter(u64, u64) __attribute__((noreturn));
static unsigned opens, reads, sizes, permissions;

long __wrap_c_syscall(long nr, long a, long b, long c, long d, long e, long f)
{
    if (nr == C_NR_openat && c == (C_O_RDONLY | C_O_CLOEXEC)) ++opens;
    if (nr == C_NR_pread64) ++reads;
    if (nr == C_NR_lseek) ++sizes;
    if (nr == C_NR_faccessat) ++permissions;
    return __real_c_syscall(nr, a, b, c, d, e, f);
}

static void counts(const char *phase)
{
    c_print(phase); c_number(opens); c_print("/"); c_number(reads);
    c_print("/"); c_number(sizes); c_print("/"); c_number(permissions); c_print("\n");
}

void __wrap_c_require_backend(int inherited)
{
    counts("lookup I/O: ");
    __real_c_require_backend(inherited);
}

void __wrap_c_enter(u64 entry, u64 stack)
{
    counts("entry I/O: ");
    __real_c_enter(entry, stack);
}
