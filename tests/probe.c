#include "cove.h"

static usize length(const char *text)
{
    usize count = 0;
    while (text[count]) ++count;
    return count;
}

static int equal(const char *left, const char *right)
{
    while (*left && *left == *right) { ++left; ++right; }
    return *left == *right;
}

static void emit(const char *text)
{
    usize remaining = length(text);
    while (remaining) {
        long written = c_sys3(C_NR_write, 1, (long)text, (long)remaining);
        if (written == -C_EINTR) continue;
        if (written <= 0) break;
        text += written;
        remaining -= (usize)written;
    }
}

static void number(usize value)
{
    char buffer[32];
    usize index = sizeof(buffer) - 1;
    buffer[index] = 0;
    do {
        buffer[--index] = (char)('0' + value % 10);
        value /= 10;
    } while (value);
    emit(buffer + index);
}

static void finish(int status) __attribute__((noreturn));
static void finish(int status)
{
    c_sys1(C_NR_exit_group, status);
    for (;;) {}
}

static int check_marker(void)
{
    const char *expected = "cove-linux smoke marker\n";
    long fd = c_sys4(C_NR_openat, C_AT_FDCWD, (long)"/data/cove-linux-smoke-marker.txt", C_O_RDONLY, 0);
    if (fd < 0) return 1;
    char byte;
    long n;
    for (;;) {
        n = c_sys3(C_NR_read, fd, (long)&byte, 1);
        if (n == -C_EINTR) continue;
        if (n != 1 || !*expected || byte != *expected) break;
        ++expected;
    }
    c_sys1(C_NR_close, fd);
    return n != 0 || *expected != '\0';
}

void probe_main(u64 *stack)
{
    usize argc = stack[0];
    char **argv = (char **)(stack + 1);
    char **envp = argv + argc + 1;
    if (argc == 2 && equal(argv[1], "marker")) finish(check_marker());
    if (argc >= 2 && equal(argv[1], "exec")) {
        char *child[] = {"custom argv zero", "state-cwd", "argument with spaces", "", 0};
        long result = c_sys3(C_NR_execve, (long)"/bin/probe", (long)child, (long)envp);
        emit("unexpected exec return="); number((usize)-result); emit("\n");
        finish(1);
    }
    if (argc >= 2 && equal(argv[1], "missing")) {
        char *child[] = {"cove-test-missing", 0};
        long result = c_sys3(C_NR_execve, (long)"/bin/cove-test-missing", (long)child, (long)envp);
        emit("errno="); number((usize)-result); emit("\n");
        finish(result == -C_ENOENT ? 0 : 1);
    }
    if (argc < 2 || (!equal(argv[1], "state") && !equal(argv[1], "state-cwd"))) finish(2);
    emit("argc="); number(argc); emit("\n");
    for (usize index = 0; index < argc; ++index) {
        emit("argv["); number(index); emit("]="); emit(argv[index]); emit("\n");
    }
    for (char **entry = envp; *entry; ++entry) {
        const char *key = "COVE_TEST_VALUE=";
        const char *value = *entry;
        while (*key && *key == *value) { ++key; ++value; }
        if (!*key) { emit("env="); emit(value); emit("\n"); }
    }
    if (equal(argv[1], "state-cwd")) {
        char cwd[C_PATH_MAX];
        long result = c_sys2(C_NR_getcwd, (long)cwd, sizeof(cwd));
        if (c_is_error(result)) finish(3);
        emit("cwd="); emit(cwd); emit("\n");
    }
    finish(0);
}
