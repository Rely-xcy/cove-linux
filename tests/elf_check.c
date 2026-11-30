#include "elf_plan.h"

#define F_GETFD 1
#define FD_CLOEXEC 1

static struct { long opens, reads, seeks, closes, vm; } calls;

/* --wrap=c_syscall counts loader requests and forwards them to the real kernel. */
extern long __real_c_syscall(long, long, long, long, long, long, long) __attribute__((weak));
long __wrap_c_syscall(long n, long a, long b, long c, long d, long e, long f)
{
    switch (n) {
    case C_NR_openat: ++calls.opens; break;
    case C_NR_pread64: ++calls.reads; break;
    case C_NR_lseek: ++calls.seeks; break;
    case C_NR_close: ++calls.closes; break;
    case C_NR_mmap: case C_NR_mprotect: case C_NR_munmap: ++calls.vm; break;
    case C_NR_execve: case C_NR_execveat: c_fail("ELF checker must not execute a guest", 0);
    }
    return __real_c_syscall(n, a, b, c, d, e, f);
}

static void check_io(const char *stage, long passes, long reads, long closes, int mapped)
{
    if (__real_c_syscall && (calls.opens != passes || calls.seeks != passes ||
        calls.reads != reads || calls.closes != closes || !!calls.vm != mapped))
        c_fail(stage, 0);
}

static void print_io(const char *path, const char *stage)
{
    if (!__real_c_syscall) return;
    c_print(path); c_print(stage); c_print(" openat/pread64/lseek=");
    c_number(calls.opens); c_print("/"); c_number(calls.reads); c_print("/");
    c_number(calls.seeks); c_print("\n");
}

static void check_metadata(const struct c_image *i, const char *interpreter)
{
    if (i->base || i->map_start || i->map_size || !i->entry || !i->phnum ||
        i->phent != 56 || c_strcmp(i->interpreter, interpreter))
        c_fail("unexpected ELF metadata", 0);
}

static void check_mapping(const char *path, const struct c_image *info, struct c_image *live)
{
    u64 lo = live->map_start, hi = lo + live->map_size;
    if (!live->map_size || live->entry != live->base + info->entry ||
        live->phdr != live->base + info->phdr || live->phnum != info->phnum ||
        live->brk_start != live->base + info->brk_start ||
        live->phent != info->phent || live->entry < lo || live->entry >= hi ||
        live->phdr < lo || live->phdr >= hi || (hi - live->phdr) / live->phent < live->phnum ||
        c_strcmp(live->interpreter, info->interpreter))
        c_fail("mapped ELF does not match probe", 0);

    long fd = c_sys4(C_NR_openat, C_AT_FDCWD, (long)path, C_O_RDONLY | C_O_CLOEXEC, 0);
    if (fd < 0) c_fail("open reference ELF", fd);
    u64 offset;
    u8 phdr[56];
    if (c_sys4(C_NR_pread64, fd, (long)&offset, sizeof(offset), 32) != sizeof(offset) ||
        c_sys4(C_NR_pread64, fd, (long)phdr, sizeof(phdr), offset) != sizeof(phdr) ||
        memcmp((void *)live->phdr, phdr, sizeof(phdr)))
        c_fail("mapped program header differs from file", 0);
    c_sys1(C_NR_close, fd);

    c_elf_unload(live);
    if (live->map_size || live->entry || c_sys3(C_NR_mprotect, lo, c_config.page_size, 0) != -C_ENOMEM)
        c_fail("ELF still mapped after unload", 0);
}

static void check_consumed(struct c_elf_plan *plan, long fd, struct c_image *live)
{
    if (fd < 0 || plan->fd != -1 || c_sys3(C_NR_fcntl, fd, F_GETFD, 0) != -C_EBADF ||
        c_elf_map_prepared(plan, live) != -C_EBADF)
        c_fail("ELF plan retained or reused its fd", 0);
}

static void check_image(const char *path, const char *interpreter)
{
    struct c_image info, live;
    long reads = interpreter[0] ? 3 : 2;
    memset(&calls, 0, sizeof(calls));
    long r = c_elf_probe(path, &info);
    if (r < 0) c_fail("ELF probe", r);
    check_metadata(&info, interpreter);
    check_io("probe I/O", 1, reads, 1, 0);
    r = c_elf_load(path, &live);
    if (r < 0) c_fail("ELF load", r);
    check_io("probe+load I/O", 2, 2 * reads, 2, 1);
    print_io(path, " probe+load");
    check_mapping(path, &info, &live);

    struct c_elf_plan plan;
    memset(&calls, 0, sizeof(calls));
    r = c_elf_prepare(path, &plan);
    if (r < 0) c_fail("ELF prepare", r);
    check_metadata(&plan.image, interpreter);
    check_io("prepare I/O", 1, reads, 0, 0);
    long fd = plan.fd;
    if (c_sys3(C_NR_fcntl, fd, F_GETFD, 0) != FD_CLOEXEC) c_fail("invalid prepared ELF fd", 0);
    struct c_image *mapped = interpreter[0] ? &plan.image : &live;
    r = c_elf_map_prepared(&plan, mapped);
    if (r < 0) c_fail("ELF map prepared", r);
    check_io("prepare+map I/O", 1, reads, 1, 1);
    print_io(path, " prepare+map");
    check_consumed(&plan, fd, mapped);
    check_mapping(path, &info, mapped);
}

static void check_occupied(const char *path)
{
    struct c_image self;
    struct c_elf_plan plan;
    memset(&calls, 0, sizeof(calls));
    long r = c_elf_load(path, 0);
    if (r < 0) c_fail("validate in-use ET_EXEC", r);
    check_io("validation-only load I/O", 1, 2, 1, 0);
    r = c_elf_load(path, &self);
    if (r != -C_EEXIST || self.map_size) c_fail("load into occupied ET_EXEC range", r);

    memset(&calls, 0, sizeof(calls));
    r = c_elf_prepare(path, &plan);
    if (r < 0) c_fail("prepare in-use ET_EXEC", r);
    long fd = plan.fd;
    c_elf_release(&plan);
    c_elf_release(&plan);
    check_io("idempotent release I/O", 1, 2, 1, 0);
    check_consumed(&plan, fd, &self);
    r = c_elf_prepare(path, &plan);
    if (r < 0) c_fail("prepare released plan", r);
    fd = plan.fd;
    r = c_elf_map_prepared(&plan, &self);
    if (r != -C_EEXIST || self.map_size || self.entry) c_fail("map into occupied ET_EXEC range", r);
    check_consumed(&plan, fd, &self);
}

void c_start(u64 *sp)
{
    if (sp[0] != 4) c_fail("expected program, interpreter file and guest interpreter name", 0);
    char **argv = (char **)(sp + 1);
    u64 *p = sp + sp[0] + 2;
    while (*p) ++p;
    for (++p; p[0]; p += 2) if (p[0] == 6) c_config.page_size = p[1];

    check_image(argv[1], argv[3]);
    check_image(argv[2], "");
    check_occupied(argv[0]);
    c_exit(0);
}
