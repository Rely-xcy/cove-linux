#include "cove.h"

void c_start(u64 *stack)
{
    char **argv = (char **)(stack + 1);
    if (stack[0] != 2) c_fail("expected shell script", 0);
    c_supervise();
    char *args[] = {"/bin/sh", "-c", argv[1], 0};
    char *env[] = {"PATH=/bin:/usr/bin", 0};
    c_fail("cannot start test shell", c_sys3(C_NR_execve, (long)args[0], (long)args, (long)env));
}
