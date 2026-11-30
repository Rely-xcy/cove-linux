#include "cove.h"

#define CLOCK_MONOTONIC 1
#define SIGCHLD 17

struct timespec64 { i64 sec, nsec; };

static void finish(int status) __attribute__((noreturn));
static void finish(int status)
{
    c_sys1(C_NR_exit_group, status);
    __builtin_unreachable();
}

static int write_all(int fd, const char *p, usize size)
{
    while (size) {
        long n = c_sys3(C_NR_write, fd, (long)p, (long)size);
        if (n == -C_EINTR) continue;
        if (n <= 0) return 0;
        p += n;
        size -= (usize)n;
    }
    return 1;
}

static void fail(const char *text, int status) __attribute__((noreturn));
static void fail(const char *text, int status)
{
    usize n = 0;
    while (text[n]) ++n;
    write_all(2, text, n);
    finish(status);
}

static void now(struct timespec64 *ts)
{
    if (c_sys2(C_NR_clock_gettime, CLOCK_MONOTONIC, (long)ts) < 0)
        fail("bench-time: clock_gettime(CLOCK_MONOTONIC) failed\n", 125);
}

void probe_main(u64 *stack)
{
    usize argc = stack[0];
    char **argv = (char **)(stack + 1);
    char **envp = argv + argc + 1;
    if (argc < 2) fail("usage: bench-time PROGRAM [ARG...]\n", 2);

    struct timespec64 start, end;
    now(&start);
    long pid = c_sys5(C_NR_clone, SIGCHLD, 0, 0, 0, 0);
    if (pid < 0) fail("bench-time: fork failed\n", 125);
    if (!pid) {
        if (c_sys3(C_NR_dup3, 2, 1, 0) < 0) fail("bench-time: redirect stdout failed\n", 125);
        long r = c_sys3(C_NR_execve, (long)argv[1], (long)(argv + 1), (long)envp);
        fail("bench-time: execve failed\n", r == -C_ENOENT ? 127 : 126);
    }

    int status = 0;
    long waited;
    do { waited = c_sys4(C_NR_wait4, pid, (long)&status, 0, 0); } while (waited == -C_EINTR);
    if (waited != pid) fail("bench-time: wait4 failed\n", 125);
    if (status & 127) fail("bench-time: command terminated by signal\n", 128 + (status & 127));
    if ((status >> 8) & 255) finish((status >> 8) & 255);
    now(&end);

    u64 ns = (u64)(end.sec - start.sec) * 1000000000 + end.nsec - start.nsec;
    u64 us = ns / 1000;
    char buf[32];
    usize pos = sizeof(buf);
    buf[--pos] = '\n';
    do { buf[--pos] = (char)('0' + us % 10); us /= 10; } while (us);
    if (!write_all(1, buf + pos, sizeof(buf) - pos)) fail("bench-time: cannot write result\n", 125);
    finish(0);
}
