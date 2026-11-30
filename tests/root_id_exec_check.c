#include "cove.h"

void probe_main(u64 *stack)
{
    usize argc = stack[0];
    char **argv = (char **)(stack + 1);
    if (argc > 1 && !c_strcmp(argv[1], "after")) {
        if (c_sys0(C_NR_getuid) != 1234 || c_sys0(C_NR_geteuid) != 1234)
            c_exit(43);
        long fd = c_sys4(C_NR_openat, C_AT_FDCWD, (long)"/probe", C_O_RDONLY, 0);
        if (fd < 0) c_exit(46);
        char byte = 0;
        long n = c_sys3(C_NR_read, fd, (long)&byte, 1);
        c_sys1(C_NR_close, fd);
        if (n != 1 || byte != 'P') c_exit(47);
        char *script_argv[] = {"/bin/sh", "/pkg-script", 0};
        char *script_env[] = {"PATH=/bin", 0};
        c_sys3(C_NR_execve, (long)script_argv[0], (long)script_argv, (long)script_env);
        c_exit(48);
    }
    long result = c_sys3(C_NR_chroot, (long)"/tmp", 0, 0);
    if (result < 0) c_exit(45);
    result = c_sys1(C_NR_setuid, 1234);
    if (result < 0 || c_sys0(C_NR_getuid) != 1234 || c_sys0(C_NR_geteuid) != 1234)
        c_exit(41);
    char *args[] = {"/root_id_exec_check", "after", 0};
    char *env[] = {"PATH=/bin", "LC_ALL=C", 0};
    c_sys3(C_NR_execve, (long)args[0], (long)args, (long)env);
    c_exit(42);
}
