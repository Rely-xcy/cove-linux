#include "elf_plan.h"
#include <sys/stat.h>

#define C_STACK_SIZE (8UL * 1024 * 1024)
#define C_ARG_BYTES (2UL * 1024 * 1024)

struct c_aux { u64 type, value; };
static u64 c_hwcap, c_hwcap2, c_vdso, c_clktck = 100;
static const char c_default_path[] = "/usr/local/sbin:/usr/local/bin:/usr/sbin:/usr/bin:/sbin:/bin";
static const char *c_prepare_stage = "guest path resolution";
static const char *c_prepare_subject = "guest command";
#define C_SCRIPTS 4
#define C_HASHBANG 256
#define C_GROUP_CHUNK 8192
struct c_scripts {
    char line[C_SCRIPTS][C_HASHBANG + 1], name[C_SCRIPTS][C_PATH_MAX];
    char *args[C_MAX_ARGS + 1];
};

static const char *c_env(char *const envp[], const char *key)
{
    usize n = c_strlen(key);
    for (usize i = 0; envp && envp[i]; ++i) {
        const char *p = envp[i];
        usize j = 0;
        while (j < n && p[j] && p[j] == key[j]) ++j;
        if (j == n && p[j] == '=') return p + j + 1;
    }
    return 0;
}

struct c_launch_images {
    struct c_elf_plan program, loader;
};

static long c_exec_file(const char *guest, struct c_elf_plan *plan)
{
    char host[C_PATH_MAX];
    struct c_location loc = {.fd = -1, .parent = -1};
    c_prepare_stage = "guest path resolution";
    long r;
    if (c_config.root_id) {
        r = c_lookup(C_AT_FDCWD, guest, 1, &loc);
        if (r >= 0) r = c_location_path(&loc, host);
        if (r >= 0 && !S_ISREG(loc.mode)) r = -C_EACCES;
    } else r = c_path(C_AT_FDCWD, guest, host, 1);
    if (r >= 0) {
        c_prepare_stage = "execute permission check";
        r = c_sys3(C_NR_faccessat, C_AT_FDCWD, (long)host, 1);
    }
    if (r >= 0) {
        c_prepare_stage = "ELF open/validation";
        r = plan ? c_elf_prepare(host, plan) : c_sys4(C_NR_openat, C_AT_FDCWD, (long)host,
                                                       C_O_RDONLY | C_O_CLOEXEC, 0);
    }
    c_put(&loc);
    return r;
}

static long c_prepare_loader(const char *interp, struct c_elf_plan *loader)
{
    c_prepare_subject = "guest ELF interpreter";
    long r = c_exec_file(interp, loader);
    if (r < 0) return r;
    c_prepare_stage = "nested interpreter validation";
    if (loader->image.interpreter[0]) {
        c_elf_release(loader);
        return -C_ENOEXEC;
    }
    return r;
}

static long c_prepare_pair(const char *guest, struct c_launch_images *images)
{
    images->loader.fd = -1;
    c_prepare_subject = "guest command";
    long r = c_exec_file(guest, &images->program);
    if (r < 0 || !images->program.image.interpreter[0]) return r;
    r = c_prepare_loader(images->program.image.interpreter, &images->loader);
    if (r < 0) c_elf_release(&images->program);
    return r;
}

static long c_find(const char *command, char *const envp[], int search_path, char *guest,
                   struct c_launch_images *images)
{
    if (!command || !*command) return -C_ENOENT;
    for (const char *p = command; search_path && *p; ++p)
        if (*p == '/') search_path = 0;
    if (!search_path) {
        long r = c_copy(guest, C_PATH_MAX, command);
        return r < 0 ? r : c_prepare_pair(guest, images);
    }
    const char *search = c_env(envp, "PATH");
    if (!search) search = c_default_path;
    long result = -C_ENOENT;
    usize cn = c_strlen(command);
    do {
        const char *end = search;
        while (*end && *end != ':') ++end;
        usize n = (usize)(end - search);
        if (n + (n != 0) + cn < C_PATH_MAX) {
            memcpy(guest, search, n);
            if (n) guest[n++] = '/';
            memcpy(guest + n, command, cn + 1);
            long r = c_prepare_pair(guest, images);
            if (r >= 0) return 0;
            if (r == -C_EACCES) result = r;
            else if (r != -C_ENOENT && r != -C_ENOTDIR) return r;
        }
        if (!*end) break;
        search = end + 1;
    } while (1);
    return result;
}

static long c_push_string(u64 *sp, u64 bottom, const char *s)
{
    usize n = 0;
    while (n <= C_ARG_BYTES && s[n]) ++n;
    if (n > C_ARG_BYTES || *sp < bottom + n + 1) return -C_E2BIG;
    *sp -= n + 1;
    memcpy((void *)*sp, s, n + 1);
    return (long)*sp;
}

static long c_build_stack(struct c_image *program, struct c_image *loader,
                          char *const argv[], char *const envp[])
{
    usize argc = 0, envc = 0;
    while (argv && argv[argc]) if (++argc > C_MAX_ARGS) return -C_E2BIG;
    while (envp && envp[envc]) if (++envc > C_MAX_ARGS) return -C_E2BIG;
    long base = c_map(C_STACK_SIZE, 0);
    if (c_is_error(base)) return base;
    u64 bottom = (u64)base + c_config.page_size;
    long r = c_sys3(C_NR_mprotect, bottom, C_STACK_SIZE - c_config.page_size,
                   C_PROT_READ | C_PROT_WRITE);
    if (r < 0) { c_sys2(C_NR_munmap, base, C_STACK_SIZE); return r; }
    u64 sp = (u64)base + C_STACK_SIZE;
    u64 argptr[C_MAX_ARGS + 1], envptr[C_MAX_ARGS + 1];
    for (usize i = 0; i < argc; ++i) {
        r = c_push_string(&sp, bottom, argv[i]);
        if (r < 0) goto fail;
        argptr[i] = (u64)r;
    }
    for (usize i = 0; i < envc; ++i) {
        r = c_push_string(&sp, bottom, envp[i]);
        if (r < 0) goto fail;
        envptr[i] = (u64)r;
    }
    r = c_push_string(&sp, bottom, c_config.executable);
    if (r < 0) goto fail;
    u64 execfn = (u64)r;
    r = c_push_string(&sp, bottom, "aarch64");
    if (r < 0) goto fail;
    u64 platform = (u64)r;
    sp = (sp - 16) & ~15UL;
    r = c_sys3(C_NR_getrandom, sp, 16, 0);
    if (r != 16) { if (r >= 0) r = -C_EIO; goto fail; }
    struct c_aux aux[] = {
        {3, program->phdr}, {4, program->phent}, {5, program->phnum},
        {6, c_config.page_size}, {7, loader ? loader->base : 0}, {8, 0}, {9, program->entry},
        {11, c_config.root_id ? c_config.guest_uid : (u64)c_sys0(C_NR_getuid)},
        {12, c_config.root_id ? c_config.guest_euid : (u64)c_sys0(C_NR_geteuid)},
        {13, c_config.root_id ? c_config.guest_gid : (u64)c_sys0(C_NR_getgid)},
        {14, c_config.root_id ? c_config.guest_egid : (u64)c_sys0(C_NR_getegid)},
        {15, platform}, {16, c_hwcap}, {17, c_clktck}, {23, 0},
        {25, sp}, {26, c_hwcap2}, {31, execfn}, {33, c_vdso}, {0, 0}
    };
    usize bytes = (argc + envc + 3) * sizeof(u64) + sizeof(aux);
    sp = (sp - bytes) & ~15UL;
    if (sp < bottom || (u64)base + C_STACK_SIZE - sp > C_ARG_BYTES) {
        r = -C_E2BIG;
        goto fail;
    }
    u64 *out = (u64 *)sp;
    *out++ = argc;
    for (usize i = 0; i < argc; ++i) *out++ = argptr[i];
    *out++ = 0;
    for (usize i = 0; i < envc; ++i) *out++ = envptr[i];
    *out++ = 0;
    memcpy(out, aux, sizeof(aux));
    return (long)sp;
fail:
    c_sys2(C_NR_munmap, base, C_STACK_SIZE);
    return r;
}

static long c_parse_id(const char *text, u32 *value)
{
    if (!text || !*text || !value) return -C_EINVAL;
    u32 result = 0;
    for (usize i = 0; text[i]; ++i) {
        if (text[i] < '0' || text[i] > '9') return -C_EINVAL;
        u32 digit = (u32)(text[i] - '0');
        if (result > (0xffffffffU - digit) / 10) return -C_EINVAL;
        result = result * 10 + digit;
    }
    *value = result;
    return 0;
}

static char *c_format_id(char *buffer, u32 value)
{
    char digits[11];
    usize count = 0;
    do { digits[count++] = (char)('0' + value % 10); value /= 10; } while (value);
    for (usize i = 0; i < count; ++i) buffer[i] = digits[count - i - 1];
    buffer[count] = 0;
    return buffer;
}

static int c_blank(char c) { return c == ' ' || c == '\t'; }

static long c_script_line(const char *path, char *line, char **interpreter, char **optional)
{
    long fd = c_exec_file(path, 0);
    if (fd < 0) return fd;
    usize size = 0, end = 0;
    long r;
    do {
        r = c_sys4(C_NR_pread64, fd, (long)(line + size), C_HASHBANG - size, size);
        if (r == -C_EINTR) continue;
        if (r <= 0) break;
        size += (usize)r;
        while (end < size && line[end] && line[end] != '\n') ++end;
    } while (end == size && size < C_HASHBANG);
    c_sys1(C_NR_close, fd);
    if (r < 0) return r;
    if (end < 2 || line[0] != '#' || line[1] != '!' || end == C_HASHBANG ||
        (end < size && !line[end])) return -C_ENOEXEC;
    if (end && line[end - 1] == '\r') --end;
    while (end && c_blank(line[end - 1])) --end;
    usize i = 2;
    while (i < end && c_blank(line[i])) ++i;
    if (i >= end) return -C_ENOEXEC;
    *interpreter = line + i;
    while (i < end && !c_blank(line[i])) ++i;
    usize arg = i;
    while (arg < end && c_blank(line[arg])) ++arg;
    *optional = arg == end ? 0 : line + arg;
    line[i] = line[end] = 0;
    long n = c_proc_number(path);
    if (n >= 0 && c_config.root_id) {
        r = c_sys3(C_NR_fcntl, n, C_F_GETFD, 0);
        if (r < 0) return r;
        if (r & 1) return -C_ENOENT;
    }
    return 0;
}

static long c_select(const char *command, char *const envp[], int search, char *guest,
                     struct c_launch_images *images, struct c_scripts *scripts, char *const **argv)
{
    long r = c_find(command, envp, search, guest, images);
    for (int depth = 0; r == -C_ENOEXEC && !c_strcmp(c_prepare_subject, "guest command"); ++depth) {
        if (depth == C_SCRIPTS) return -C_ELOOP;
        char *interpreter, *optional;
        r = c_script_line(guest, scripts->line[depth], &interpreter, &optional);
        if (r < 0) return r;
        r = c_copy(scripts->name[depth], C_PATH_MAX, guest);
        if (r < 0) return r;
        usize argc = 0;
        while ((*argv)[argc]) if (++argc > C_MAX_ARGS) return -C_E2BIG;
        usize rest = argc ? argc - 1 : 0, added = optional ? 3 : 2;
        if (rest + added > C_MAX_ARGS) return -C_E2BIG;
        memmove(scripts->args + added, *argv + (argc != 0), (rest + 1) * sizeof(char *));
        scripts->args[0] = interpreter;
        if (optional) scripts->args[1] = optional;
        scripts->args[added - 1] = scripts->name[depth];
        *argv = scripts->args;
        r = c_find(interpreter, envp, 0, guest, images);
    }
    return r;
}

static long c_group_state(const char *chunk)
{
    usize n = c_strlen(chunk);
    if (n % 8 || n / 8 > C_GROUP_CHUNK || n / 8 > (usize)(C_MAX_GROUPS - c_config.group_count)) return -C_EINVAL;
    for (usize i = 0; i < n;) {
        u32 id = 0;
        for (int k = 0; k < 8; ++k) {
            char c = chunk[i++];
            if (c >= '0' && c <= '9') id = (id << 4) | (u32)(c - '0');
            else if (c >= 'a' && c <= 'f') id = (id << 4) | (u32)(c - 'a' + 10);
            else return -C_EINVAL;
        }
        if (id == (u32)-1) return -C_EINVAL;
        c_groups[c_config.group_count++] = id;
    }
    return 0;
}

struct c_execution {
    struct c_scripts scripts;
    struct c_launch_images images;
    char guest[C_PATH_MAX];
};

long c_exec(const char *path, char *const argv[], char *const envp[])
{
    if (!path || !argv || !envp) return -C_EFAULT;
    long mem = c_map(sizeof(struct c_execution), C_PROT_READ | C_PROT_WRITE);
    if (c_is_error(mem)) return mem;
    struct c_execution *exe = (struct c_execution *)mem;
    long r = c_select(path, envp, 0, exe->guest, &exe->images, &exe->scripts, &argv);
    if (r < 0) goto done;
    usize argc = 0, envc = 0, strings = 0;
    while (argv[argc]) {
        if (++argc > C_MAX_ARGS) { r = -C_E2BIG; goto release; }
        usize n = c_strlen(argv[argc - 1]);
        if (n >= 131072 || strings > C_ARG_BYTES - n - 1) { r = -C_E2BIG; goto release; }
        strings += n + 1;
    }
    while (envp[envc]) {
        if (++envc > C_MAX_ARGS) { r = -C_E2BIG; goto release; }
        usize n = c_strlen(envp[envc - 1]);
        if (n >= 131072 || strings > C_ARG_BYTES - n - 1) { r = -C_E2BIG; goto release; }
        strings += n + 1;
    }
    usize chunks = ((usize)c_config.group_count + C_GROUP_CHUNK - 1) / C_GROUP_CHUNK;
    usize count = argc + 40 + (usize)c_config.bind_count * 3 + chunks * 2;
    usize bytes = count * sizeof(char *) + (usize)c_config.bind_count * C_PATH_MAX * 2 +
                  (12 + C_MAX_BINDS) * 16 + (usize)c_config.group_count * 8 + chunks;
    long block = c_map(bytes, C_PROT_READ | C_PROT_WRITE);
    if (c_is_error(block)) { r = block; goto release; }
    char **next = (char **)block;
    char *spec = (char *)(next + count);
    char *ids = spec + (usize)c_config.bind_count * C_PATH_MAX * 2;
    int fds[4 + C_MAX_BINDS], held = 0;
    char *fdstr = ids + 8 * 16;
    char *text = fdstr + (4 + C_MAX_BINDS) * 16;
    usize n = 0;
    next[n++] = c_config.self;
    next[n++] = "--resume";
    if (c_config.root_id) {
        next[n++] = "--root-id";
        const u32 state[] = {c_config.guest_uid, c_config.guest_euid, c_config.guest_suid,
                             c_config.guest_gid, c_config.guest_egid, c_config.guest_sgid,
                             c_config.guest_fsuid, c_config.guest_fsgid};
        for (usize i = 0; i < sizeof(state)/sizeof(state[0]); ++i) {
            next[n++] = "--root-id-state";
            next[n++] = c_format_id(ids + i * 16, state[i]);
        }
    }
    if (c_config.root_id) {
        for (int i = 0; i < c_config.group_count;) {
            static const char hex[] = "0123456789abcdef";
            next[n++] = "--groups"; next[n++] = text;
            for (int j = 0; j < C_GROUP_CHUNK && i < c_config.group_count; ++j, ++i)
                for (int shift = 28; shift >= 0; shift -= 4) *text++ = hex[(c_groups[i] >> shift) & 15];
            *text++ = 0;
        }
        if (c_config.root_chrooted) {
            next[n++] = "--root-chroot-path"; next[n++] = c_config.chroot_guest;
        }
    }
    for (int i = -4; i < (c_config.root_id ? c_config.bind_count : -2); ++i) {
        int source = i == -4 ? (int)exe->images.program.fd : i == -3 ? (int)exe->images.loader.fd :
                     i == -2 ? c_config.root_fd : i == -1 ? c_config.cwd_fd : c_config.binds[i].fd;
        if (source < 0) continue;
        r = i < -2 ? c_sys3(C_NR_fcntl, source, C_F_DUPFD, 3) : c_pin_anchor(source, 0);
        if (r < 0) goto cleanup;
        fds[held++] = (int)r;
        next[n++] = i == -4 ? "--program-fd" : i == -3 ? "--loader-fd" : i == -2 ? "--root-fd" :
                    i == -1 ? "--cwd-fd" : "--bind-fd";
        next[n++] = c_format_id(fdstr, (u32)r); fdstr += 16;
        if (i >= 0) next[n++] = c_config.binds[i].guest;
    }
    if (!c_config.root_id) { next[n++] = "--root"; next[n++] = c_config.root; }
    for (int i = 0; !c_config.root_id && i < c_config.bind_count; ++i) {
        usize hn = c_strlen(c_config.binds[i].host);
        usize gn = c_strlen(c_config.binds[i].guest);
        memcpy(spec, c_config.binds[i].host, hn);
        spec[hn] = ':';
        memcpy(spec + hn + 1, c_config.binds[i].guest, gn + 1);
        next[n++] = "--bind";
        next[n++] = spec;
        spec += C_PATH_MAX * 2;
    }
    next[n++] = "--exec";
    next[n++] = exe->guest;
    next[n++] = "--";
    if (!argc) next[n++] = (char *)path;
    else for (usize i = 0; i < argc; ++i) next[n++] = argv[i];
    next[n] = 0;
    u64 mask = 0;
    r = c_sys4(C_NR_rt_sigprocmask, 2, 0, (long)&mask, 8);
    if (r >= 0) {
        u64 restored = mask & ~(1UL << 30);
        r = c_sys4(C_NR_rt_sigprocmask, 2, (long)&restored, 0, 8);
        if (r >= 0) r = c_sys3(C_NR_execve, (long)"/proc/self/exe", (long)next, (long)envp);
        c_sys4(C_NR_rt_sigprocmask, 2, (long)&mask, 0, 8);
    }
cleanup:
    while (held) c_sys1(C_NR_close, fds[--held]);
    c_sys2(C_NR_munmap, block, bytes);
release:
    c_elf_release(&exe->images.program);
    c_elf_release(&exe->images.loader);
done:
    c_sys2(C_NR_munmap, mem, sizeof(*exe));
    return r;
}

static int c_parse_fd(const char *text)
{
    u32 fd;
    if (c_parse_id(text, &fd) < 0 || fd > 0x7fffffffU) c_fail("invalid resume descriptor", -C_EINVAL);
    return (int)fd;
}

static void c_usage(void)
{
    c_print("Usage: cove-linux --check\n"
            "       cove-linux -r ROOTFS [-0] [-b HOST[:GUEST]]... [-w DIR] [--] COMMAND [ARGS...]\n"
            "       -r: --root or --rootfs; -b: --bind; -w: --cwd\n"
            "       --supervise: manage a non-interactive command and its process group\n"
            "Runs same-architecture AArch64 Linux programs without ptrace.\n"
            "-0, --root-id emulate Linux root credentials without changing Android credentials.\n"
            "This compatibility engine is not a security sandbox.\n");
}

void c_start(u64 *stack)
{
    usize argc = stack[0];
    char **argv = (char **)(stack + 1);
    char **envp = argv + argc + 1;
    char **end = envp;
    while (*end) ++end;
    struct c_aux *aux = (struct c_aux *)(end + 1);
    c_config.page_size = 4096;
    for (; aux->type; ++aux) {
        if (aux->type == 6) c_config.page_size = aux->value;
        if (aux->type == 16) c_hwcap = aux->value;
        if (aux->type == 17) c_clktck = aux->value;
        if (aux->type == 26) c_hwcap2 = aux->value;
        if (aux->type == 33) c_vdso = aux->value;
    }
    if ((c_config.page_size & (c_config.page_size - 1)) ||
        c_config.page_size < 4096 || c_config.page_size > 65536)
        c_fail("unsupported page size", 0);
    if (argc == 2 && (!c_strcmp(argv[1], "--help") || !c_strcmp(argv[1], "-h"))) {
        c_usage();
        c_exit(0);
    }
    if (argc == 2 && !c_strcmp(argv[1], "--check")) {
        c_require_backend(0);
        c_print("cove-linux: seccomp/SIGSYS round-trip OK\n");
        c_exit(0);
    }
    const char *root = 0, *cwd = "/", *execpath = 0, *chroot_path = 0;
    const char *binds[C_MAX_BINDS];
    int root_fd = -1, cwd_fd = -1, program_fd = -1, loader_fd = -1, bind_fds[C_MAX_BINDS];
    u32 root_id_state[8];
    int root_id_state_count = 0, supervise = 0;
    int bind_count = 0;
    usize first = argc;
    for (usize i = 1; i < argc; ++i) {
        const char *a = argv[i];
        if (!c_strcmp(a, "--")) { first = i + 1; break; }
        if (a[0] != '-') { first = i; break; }
        const char *value = 0;
        if (!c_strcmp(a, "-r") || !c_strcmp(a, "--root") || !c_strcmp(a, "--rootfs") ||
            !c_strcmp(a, "-w") || !c_strcmp(a, "--cwd") ||
            !c_strcmp(a, "-b") || !c_strcmp(a, "--bind")) {
            if (++i == argc) c_fail("option requires a value", -C_EINVAL);
            value = argv[i];
        } else if (a[0] == '-' && a[1] == '-') {
            usize k = 2;
            while (a[k] && a[k] != '=') ++k;
            if (a[k] == '=' && ((k == 8 && !memcmp(a, "--rootfs", k)) ||
                (k == 6 && (!memcmp(a, "--root", k) || !memcmp(a, "--bind", k))) ||
                (k == 5 && !memcmp(a, "--cwd", k)))) value = a + k + 1;
        }
        if (value) {
            char opt = a[1] == '-' ? a[2] : a[1];
            if (opt == 'r') {
                if (!*value) c_fail("invalid rootfs", -C_EINVAL);
                root = value;
            } else if (opt == 'b') {
                if (bind_count == C_MAX_BINDS) c_fail("too many binds", -C_E2BIG);
                bind_fds[bind_count] = -1; binds[bind_count++] = value;
            } else {
                if (*value != '/') c_fail("invalid working directory", -C_EINVAL);
                cwd = value;
            }
            continue;
        }
        if (!c_strcmp(a, "--supervise")) { supervise = 1; continue; }
        if (!c_strcmp(a, "--resume")) { c_config.inherited_filter = 1; continue; }
        if (!c_strcmp(a, "--root-id") || !c_strcmp(a, "-0")) { c_config.root_id = 1; continue; }
        if (!c_strcmp(a, "--root-chroot-path")) {
            if (i + 1 >= argc) c_fail("missing chroot state", -C_EINVAL);
            chroot_path = argv[++i];
            continue;
        }
        if (!c_strcmp(a, "--root-id-state")) {
            if (i + 1 >= argc || root_id_state_count >= 8 ||
                c_parse_id(argv[++i], &root_id_state[root_id_state_count]) < 0)
                c_fail("invalid root id state", -C_EINVAL);
            ++root_id_state_count;
            continue;
        }
        if (i + 1 >= argc) { c_usage(); c_fail("option requires a value", -C_EINVAL); }
        if (!c_strcmp(a, "--root-fd")) root_fd = c_parse_fd(argv[++i]);
        else if (!c_strcmp(a, "--cwd-fd")) cwd_fd = c_parse_fd(argv[++i]);
        else if (!c_strcmp(a, "--program-fd")) program_fd = c_parse_fd(argv[++i]);
        else if (!c_strcmp(a, "--loader-fd")) loader_fd = c_parse_fd(argv[++i]);
        else if (!c_strcmp(a, "--groups")) {
            if (c_group_state(argv[++i]) < 0) c_fail("invalid groups state", -C_EINVAL);
        } else if (!c_strcmp(a, "--bind-fd")) {
            if (i + 2 >= argc || bind_count == C_MAX_BINDS) c_fail("invalid resume bind", -C_EINVAL);
            bind_fds[bind_count] = c_parse_fd(argv[++i]); binds[bind_count++] = argv[++i];
        } else if (!c_strcmp(a, "--exec")) execpath = argv[++i];
        else { c_usage(); c_fail("unknown option", -C_EINVAL); }
    }
    if ((!root && root_fd < 0) || first >= argc) { c_usage(); c_fail("rootfs and command are required", -C_EINVAL); }
    int resume = c_config.inherited_filter, virtual = c_config.root_id;
    if (resume && program_fd < 0) c_fail("seccomp/SIGSYS resume requires inherited engine state", -C_EINVAL);
    if ((root_fd >= 0) != (resume && virtual) || (cwd_fd >= 0) != (root_fd >= 0) ||
        (root && root_fd >= 0) || (program_fd >= 0) != resume || (resume && !execpath) ||
        (loader_fd >= 0 && !resume) || ((root_id_state_count || c_config.group_count || chroot_path) && !(resume && virtual)))
        c_fail("invalid launcher resume state", -C_EINVAL);
    if (supervise) {
        if (resume) c_fail("cannot supervise an exec resume", -C_EINVAL);
        c_supervise();
    }
    u32 ids[3];
    long r = c_sys3(C_NR_getresuid, (long)&ids[0], (long)&ids[1], (long)&ids[2]);
    if (r < 0) c_fail("cannot read host uid state", r);
    c_config.host_uid = ids[0]; c_config.host_euid = ids[1]; c_config.host_suid = ids[2];
    r = c_sys3(C_NR_getresgid, (long)&ids[0], (long)&ids[1], (long)&ids[2]);
    if (r < 0) c_fail("cannot read host gid state", r);
    c_config.host_gid = ids[0]; c_config.host_egid = ids[1]; c_config.host_sgid = ids[2];
    c_config.guest_uid = c_config.root_id ? 0 : c_config.host_uid;
    c_config.guest_euid = c_config.root_id ? 0 : c_config.host_euid;
    c_config.guest_suid = c_config.root_id ? 0 : c_config.host_suid;
    c_config.guest_gid = c_config.root_id ? 0 : c_config.host_gid;
    c_config.guest_egid = c_config.root_id ? 0 : c_config.host_egid;
    c_config.guest_sgid = c_config.root_id ? 0 : c_config.host_sgid;
    if (root_id_state_count) {
        if (root_id_state_count != 8) c_fail("incomplete root id state", -C_EINVAL);
        c_config.guest_uid = root_id_state[0]; c_config.guest_euid = root_id_state[1];
        c_config.guest_suid = root_id_state[2]; c_config.guest_gid = root_id_state[3];
        c_config.guest_egid = root_id_state[4]; c_config.guest_sgid = root_id_state[5];
        c_config.guest_fsuid = root_id_state[6]; c_config.guest_fsgid = root_id_state[7];
    } else if (resume && virtual) c_fail("missing root id state", -C_EINVAL);
    else if (virtual) { c_groups[0] = 0; c_config.group_count = 1; }
    r = root_fd >= 0 ? c_resume_root(root_fd, cwd_fd) : c_init_root(root);
    if (r < 0) c_fail("cannot open rootfs", r);
    for (int i = 0; i < bind_count; ++i) {
        if ((bind_fds[i] >= 0) != (resume && virtual)) c_fail("invalid bind state", -C_EINVAL);
        r = bind_fds[i] >= 0 ? c_resume_bind(bind_fds[i], binds[i]) : c_add_bind(binds[i]);
        if (r < 0) c_fail("invalid bind", r);
    }
    if (chroot_path) {
        r = c_copy(c_config.chroot_guest, sizeof(c_config.chroot_guest), chroot_path);
        if (r < 0 || c_config.chroot_guest[0] != '/')
            c_fail("invalid chroot state", -C_EINVAL);
        c_config.root_chrooted = 1;
    }
    if (!resume && virtual) {
        r = c_set_cwd(C_AT_FDCWD, cwd);
        if (r < 0) c_fail("invalid working directory", r);
    } else if (!resume) {
        char host[C_PATH_MAX];
        r = c_path(C_AT_FDCWD, cwd, host, 1);
        if (r < 0) c_fail("invalid working directory", r);
        r = c_sys1(C_NR_chdir, (long)host);
        if (r < 0) c_fail("cannot enter working directory", r);
    }
    struct c_launch_images images;
    struct c_scripts scripts;
    char *const *guest_args = argv + first;
    if (resume) {
        char proc[40];
        r = c_copy(c_config.executable, sizeof(c_config.executable), execpath);
        if (r < 0) c_fail("invalid exec path", r);
        c_proc_fd(program_fd, proc);
        r = c_elf_prepare(proc, &images.program);
        c_sys1(C_NR_close, program_fd);
        images.loader.fd = -1;
        if (r >= 0 && (loader_fd >= 0) != !!images.program.image.interpreter[0]) r = -C_ENOEXEC;
        if (r >= 0 && loader_fd >= 0) {
            c_proc_fd(loader_fd, proc);
            r = c_elf_prepare(proc, &images.loader);
            c_sys1(C_NR_close, loader_fd);
            if (r >= 0 && images.loader.image.interpreter[0]) r = -C_ENOEXEC;
        }
    } else r = c_select(execpath ? execpath : argv[first], envp, !execpath, c_config.executable,
                        &images, &scripts, &guest_args);
    if (r < 0) {
        c_print("cove-linux: command preparation failed: ");
        c_print(c_prepare_subject);
        c_print(" / ");
        c_print(c_prepare_stage);
        c_print("\n");
        c_fail("cannot execute command", r);
    }
    if (virtual && c_fd_guest((int)images.program.fd, c_config.proc_exe) < 0) c_config.proc_exe[0] = 0;
    c_require_backend(c_config.inherited_filter);
    struct c_image *program = &images.program.image, *loader = 0;
    r = c_elf_map_prepared(&images.program, program);
    if (r < 0) {
        c_elf_release(&images.loader);
        c_fail("cannot load ELF executable", r);
    }
    if (images.loader.fd >= 0) {
        loader = &images.loader.image;
        r = c_elf_map_prepared(&images.loader, loader);
        if (r < 0) {
            c_elf_unload(program);
            c_fail("cannot load ELF interpreter", r);
        }
    }
    long guest_stack = c_build_stack(program, loader, guest_args, envp);
    if (guest_stack < 0) c_fail("cannot create guest stack", guest_stack);
    r = c_brk_init();
    if (r < 0) c_fail("cannot reserve guest heap", r);
    c_enter(loader ? loader->entry : program->entry, (u64)guest_stack);
}
