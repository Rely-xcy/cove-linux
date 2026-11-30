#define _GNU_SOURCE
#include <signal.h>
#include "cove.h"

extern void probe_restorer(void);

struct c_filter_instruction {
    u16 code;
    u8 jump_true;
    u8 jump_false;
    u32 value;
};

struct c_filter_program {
    u16 count;
    struct c_filter_instruction *instructions;
};

static void write_text(const char *text, usize size)
{
    while (size) {
        long result = c_sys3(C_NR_write, 1, (long)text, (long)size);
        if (result == -C_EINTR) continue;
        if (result <= 0) return;
        text += result;
        size -= (usize)result;
    }
}

static void write_number(u64 number)
{
    char digits[24];
    usize count = 0;
    do {
        digits[count++] = (char)('0' + number % 10);
        number /= 10;
    } while (number);
    while (count) write_text(&digits[--count], 1);
}

static void sigsys_handler(int signo, siginfo_t *info, void *opaque)
{
    ucontext_t *context = opaque;
    if (signo != SIGSYS || !info || info->si_code != 1 || info->si_errno != 123 ||
        info->si_syscall != C_NR_getpid || info->si_arch != 0xc00000b7U) {
        write_text("unexpected SIGSYS metadata\n", sizeof("unexpected SIGSYS metadata\n") - 1);
        c_sys1(C_NR_exit_group, 3);
    }
    context->uc_mcontext.regs[0] = 12345;
    write_text("SIGSYS handler reached\n", 23);
}

void probe_main(void)
{
    struct c_sigaction action = {
        .handler = (u64)sigsys_handler,
        .flags = 4 | 0x04000000,
        .restorer = (u64)probe_restorer,
        .mask = 0,
    };
    struct c_filter_instruction instructions[] = {
        {0x20, 0, 0, 0},
        {0x15, 0, 1, C_NR_getpid},
        {0x06, 0, 0, 0x00030000 | 123},
        {0x06, 0, 0, 0x7fff0000},
    };
    struct c_filter_program program = {4, instructions};

    long result = c_sys4(C_NR_rt_sigaction, 31, (long)&action, 0, 8);
    if (c_is_error(result)) {
        write_text("rt_sigaction errno=", 19);
        write_number((u64)-result);
        write_text("\n", 1);
        c_sys1(C_NR_exit_group, 1);
    }
    u64 sigsys = 1UL << (SIGSYS - 1);
    result = c_sys4(C_NR_rt_sigprocmask, SIG_UNBLOCK, (long)&sigsys, 0, 8);
    if (c_is_error(result)) {
        write_text("unblock SIGSYS errno=", sizeof("unblock SIGSYS errno=") - 1);
        write_number((u64)-result);
        write_text("\n", 1);
        c_sys1(C_NR_exit_group, 1);
    }
    result = c_sys5(C_NR_prctl, 38, 1, 0, 0, 0);
    if (c_is_error(result)) {
        write_text("no_new_privs errno=", 19);
        write_number((u64)-result);
        write_text("\n", 1);
        c_sys1(C_NR_exit_group, 1);
    }
    result = c_sys3(C_NR_seccomp, 1, 0, (long)&program);
    if (c_is_error(result)) {
        write_text("seccomp errno=", 14);
        write_number((u64)-result);
        write_text("\n", 1);
        c_sys1(C_NR_exit_group, 1);
    }
    result = c_sys0(C_NR_getpid);
    write_text("getpid result=", 14);
    if (result < 0) {
        write_text("-", 1);
        write_number((u64)-result);
    } else {
        write_number((u64)result);
    }
    write_text("\n", 1);
    c_sys1(C_NR_exit_group, result == 12345 ? 0 : 2);
    for (;;) {}
}
