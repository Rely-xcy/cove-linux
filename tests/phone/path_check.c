#include "cove.h"
#include <sys/stat.h>

static int deny_symlink_readlink;
long __real_c_syscall(long nr, long a, long b, long c, long d, long e, long f);

static int proc_fd_path(const char *path)
{
    static const char prefix[] = "/proc/self/fd/";
    usize i;
    if (!path) return 0;
    for (i = 0; i < sizeof(prefix) - 1; ++i)
        if (path[i] != prefix[i]) return 0;
    return path[i] >= '0' && path[i] <= '9';
}

long __wrap_c_syscall(long nr, long a, long b, long c, long d, long e, long f)
{
    if (deny_symlink_readlink && nr == C_NR_readlinkat) {
        const char *path = (const char *)b;
        if (proc_fd_path(path) || (path && !c_strcmp(path, "/proc/self/exe")))
            return __real_c_syscall(nr, a, b, c, d, e, f);
        struct stat st;
        long flags = C_AT_SYMLINK_NOFOLLOW;
        if (!path || !*path) flags |= C_AT_EMPTY_PATH;
        long r = __real_c_syscall(C_NR_newfstatat, a, (long)path,
                                  (long)&st, flags, 0, 0);
        if (r == 0 && S_ISLNK(st.st_mode)) return -C_EACCES;
        if (r < 0 && (!path || !*path)) return -C_EACCES;
    }
    return __real_c_syscall(nr, a, b, c, d, e, f);
}

static void newline(void)
{
    char value = 10;
    c_sys3(C_NR_write, 2, (long)&value, 1);
}

static void text(const char *s)
{
    usize n = c_strlen(s);
    while (n) {
        long r = c_sys3(C_NR_write, 2, (long)s, n);
        if (r <= 0) return;
        s += r;
        n -= (usize)r;
    }
}

static void value(long r)
{
    text(r < 0 ? " errno=" : " ok");
    if (r < 0) c_number(-r);
}

static void report_link(const char *label, long dirfd, const char *path)
{
    char target[C_PATH_MAX];
    long n = c_sys4(C_NR_readlinkat, dirfd, (long)path, (long)target, C_PATH_MAX - 1);
    text("readlinkat "); text(label); value(n);
    if (n >= 0) { target[n] = 0; text(" target="); text(target); }
    newline();
}

static void inspect_readlink_variants(const char *guest, const char *host)
{
    char parent[C_PATH_MAX], component[C_PATH_MAX];
    usize length = c_strlen(host), split = length;
    while (split && host[split - 1] != '/') --split;
    if (!split || split >= length) { text("cannot derive link parent"); newline(); return; }
    usize parent_length = split == 1 ? 1 : split - 1;
    memcpy(parent, host, parent_length);
    parent[parent_length] = 0;
    memcpy(component, host + split, length - split + 1);
    report_link(guest, C_AT_FDCWD, host);
    long dirfd = c_sys4(C_NR_openat, C_AT_FDCWD, (long)parent,
                        C_O_PATH | C_O_DIRECTORY | C_O_CLOEXEC, 0);
    text("open parent dirfd"); value(dirfd); newline();
    if (dirfd >= 0) {
        report_link("parent-fd relative", dirfd, component);
        c_sys1(C_NR_close, dirfd);
    }
    long linkfd = c_sys4(C_NR_openat, C_AT_FDCWD, (long)host,
                         C_O_PATH | C_O_NOFOLLOW | C_O_CLOEXEC, 0);
    text("open symlink O_PATH|O_NOFOLLOW"); value(linkfd); newline();
    if (linkfd >= 0) {
        report_link("symlink-fd AT_EMPTY_PATH", linkfd, "");
        c_sys1(C_NR_close, linkfd);
    }
}

static int inspect_link(const char *label, const char *host)
{
    struct stat st;
    long r = c_sys4(C_NR_newfstatat, C_AT_FDCWD, (long)host, (long)&st,
                    C_AT_SYMLINK_NOFOLLOW);
    if (r < 0) { text("symlink check "); text(label); value(r); newline(); return 0; }
    if (!S_ISLNK(st.st_mode)) return 0;
    char guest_path[C_PATH_MAX];
    int rendered = c_unpath(host, guest_path, sizeof(guest_path)) < 0 ? 0 : 1;
    if (rendered) report_link(label, C_AT_FDCWD, host);
    inspect_readlink_variants(label, host);
    return 1;
}

static int inspect(const char *path, int executable)
{
    char host[C_PATH_MAX];
    text("path "); text(path); text(" resolve");
    long r = c_path(C_AT_FDCWD, path, host, 1);
    value(r);
    if (r < 0) {
        newline();
        long raw = c_path(C_AT_FDCWD, path, host, 0);
        text("fallback nofollow"); value(raw);
        newline();
        if (raw >= 0) {
            text("nofollow host="); text(host); newline();
            inspect_link(path, host);
        }
        return 1;
    }
    text(" host="); text(host);
    long access = c_sys3(C_NR_faccessat, C_AT_FDCWD, (long)host, executable ? 1 : 0);
    text(" access"); value(access);
    newline();

    r = c_path(C_AT_FDCWD, path, host, 0);
    if (r < 0) {
        text("path "); text(path); text(" nofollow"); value(r); newline();
        return access < 0;
    }
    inspect_link(path, host);
    return access < 0;
}

static int inspect_elf(const char *path)
{
    char host[C_PATH_MAX];
    struct c_image image;
    long r = c_path(C_AT_FDCWD, path, host, 1);
    if (r >= 0) r = c_elf_probe(host, &image);
    text("elf "); text(path); text(" header"); value(r);
    if (r >= 0) { text(" interpreter="); text(image.interpreter[0] ? image.interpreter : "static"); }
    newline();
    return r < 0;
}

void c_start(u64 *stack)
{
    usize argc = stack[0];
    if (argc < 2 || argc > 4) c_fail("usage: path-check ROOTFS [GUEST_CWD] [--deny-symlink-readlink]", -C_EINVAL);
    char **argv = (char **)(stack + 1);
    char **envp = argv + argc + 1;
    char **end = envp;
    while (*end) ++end;
    for (struct c_aux { u64 type, value; } *aux = (void *)(end + 1); aux->type; ++aux)
        if (aux->type == 6) c_config.page_size = aux->value;

    long r = c_init_root(argv[1]);
    text("root init"); value(r); newline();
    if (r < 0) c_exit(1);
    deny_symlink_readlink = 1;
    text("symlink readlink policy: simulated Android EACCES"); newline();
    const char *guest_cwd = argc == 3 ? argv[2] : 0;
    r = c_add_bind("/dev/null:/dev/null");
    text("bind host /dev/null"); value(r); newline();
    if (r < 0) c_exit(1);

    int errors = 0;
    errors |= inspect("/", 0);
    errors |= inspect("/bin", 0);
    errors |= inspect("/bin/busybox", 1);
    errors |= inspect("/bin/sh", 1);
    errors |= inspect("/lib", 0);
    errors |= inspect("/lib/ld-musl-aarch64.so.1", 1);
    errors |= inspect("/lib/libc.musl-aarch64.so.1", 0);
    errors |= inspect("/dev", 0);
    errors |= inspect("/dev/null", 0);
    char null_host[C_PATH_MAX];
    struct stat null_stat;
    r = c_path(C_AT_FDCWD, "/dev/null", null_host, 1);
    if (r >= 0) r = c_sys4(C_NR_newfstatat, C_AT_FDCWD, (long)null_host, (long)&null_stat, 0);
    text("bound /dev/null character-device check");
    if (r >= 0) text(S_ISCHR(null_stat.st_mode) ? " ok" : " errno=22");
    else value(r);
    newline();
    if (r < 0 || !S_ISCHR(null_stat.st_mode)) errors = 1;
    errors |= inspect("/data", 0);
    errors |= inspect("/data/message", 0);
    errors |= inspect("/data/shell_case.sh", 0);
    errors |= inspect("/work", 0);
    if (guest_cwd) errors |= inspect(guest_cwd, 0);
    errors |= inspect_elf("/bin/busybox");
    errors |= inspect_elf("/lib/ld-musl-aarch64.so.1");
    c_exit(errors ? 1 : 0);
}

void probe_main(u64 *stack)
{
    c_start(stack);
}
