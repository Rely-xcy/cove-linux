#include "cove.h"

#define SIGCHLD 17
#define SIGTERM 15
#define SIGKILL 9
#define SIGBIT(n) (1UL << ((n) - 1))
#define PR_SET_CHILD_SUBREAPER 36
#define PR_SET_PDEATHSIG 1
#define C_NR_getppid 173
#define C_NR_nanosleep 101
#define WEXITED 4
#define WNOHANG 1
#define WNOWAIT 0x01000000
#define P_PID 1
#define ECHILD 10
#define EAGAIN 11

struct interval { long sec, ns; };

static long leader_exited(long pid)
{
    /* WNOWAIT keeps the leader PID reserved until the final group signal. */
    int info[32] = {0};
    long r;
    do r = c_sys5(C_NR_waitid, P_PID, pid, (long)info, WEXITED | WNOHANG | WNOWAIT, 0);
    while (r == -C_EINTR);
    return r < 0 ? r : info[0] != 0;
}

static void reap_group(long pid)
{
    struct interval pause = {0, 10000000};
    for (int tries = 0; tries < 100; ) {
        long r = c_sys4(C_NR_wait4, -pid, 0, WNOHANG, 0);
        if (r == -ECHILD) return;
        if (r > 0 || r == -C_EINTR) continue;
        if (r < 0) c_fail("cannot reap command group", r);
        c_sys2(C_NR_nanosleep, (long)&pause, 0);
        ++tries;
    }
    c_fail("command group cleanup timed out", 0);
}

/* The launcher has no guest state or syscall filter yet. Only the child
   continues into the normal loader, and guest exec never starts a new monitor. */
void c_supervise(void)
{
    u64 signals = SIGBIT(1) | SIGBIT(2) | SIGBIT(SIGTERM) | SIGBIT(SIGCHLD), old;
    struct c_sigaction action = {0}, previous;
    long parent = c_sys0(C_NR_getpid);
    if (c_sys4(C_NR_rt_sigprocmask, 0, (long)&signals, (long)&old, 8) < 0 ||
        c_sys4(C_NR_rt_sigaction, SIGCHLD, (long)&action, (long)&previous, 8) < 0 ||
        c_sys5(C_NR_prctl, PR_SET_CHILD_SUBREAPER, 1, 0, 0, 0) < 0)
        c_fail("cannot initialize command supervisor", 0);
    long pid = c_sys5(C_NR_clone, SIGCHLD, 0, 0, 0, 0);
    if (pid < 0) c_fail("cannot create command process", pid);
    if (!pid) {
        if (c_sys2(C_NR_setpgid, 0, 0) < 0 ||
            c_sys5(C_NR_prctl, PR_SET_PDEATHSIG, SIGKILL, 0, 0, 0) < 0 ||
            c_sys0(C_NR_getppid) != parent ||
            c_sys4(C_NR_rt_sigaction, SIGCHLD, (long)&previous, 0, 8) < 0 ||
            c_sys4(C_NR_rt_sigprocmask, 2, (long)&old, 0, 8) < 0)
            c_fail("cannot initialize command process", 0);
        return;
    }
    /* Both sides set the group to close the race with early cancellation. */
    long group = c_sys2(C_NR_setpgid, pid, pid);
    if (group < 0 && group != -C_EACCES && group != -3) {
        c_sys2(C_NR_kill, pid, SIGKILL);
        c_sys4(C_NR_wait4, pid, 0, 0, 0);
        c_fail("cannot isolate command process group", group);
    }
    int cancel = 0, status = 0;
    long done;
    while ((done = leader_exited(pid)) == 0) {
        long sig = c_sys4(C_NR_rt_sigtimedwait, (long)&signals, 0, 0, 8);
        if (sig == -C_EINTR || sig == SIGCHLD) continue;
        if (sig < 0) { done = sig; break; }
        cancel = (int)sig;
        c_sys2(C_NR_kill, -pid, sig);
        struct interval grace = {0, 300000000};
        long event = c_sys4(C_NR_rt_sigtimedwait, (long)&signals, 0, (long)&grace, 8);
        if (event < 0 && event != -EAGAIN && event != -C_EINTR) done = event;
        break;
    }
    long killed = c_sys2(C_NR_kill, -pid, SIGKILL);
    if (killed < 0 && killed != -3) c_fail("cannot terminate command group", killed);
    long r;
    do r = c_sys4(C_NR_wait4, pid, (long)&status, 0, 0); while (r == -C_EINTR);
    if (r != pid) c_fail("cannot reap command process", r);
    reap_group(pid);
    if (done < 0) c_fail("cannot monitor command", done);
    if (cancel) c_exit(128 + cancel);
    c_exit((status & 127) ? 128 + (status & 127) : (status >> 8) & 255);
}
