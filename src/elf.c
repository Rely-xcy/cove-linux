#include "elf_plan.h"

#define C_ELF_EXEC 2
#define C_ELF_DYN 3
#define C_ELF_AARCH64 183
#define C_ELF_LOAD 1
#define C_ELF_INTERP 3
#define C_ELF_PHDR 6
#define C_ELF_GNU_STACK 0x6474e551U
#define C_ELF_X 1U
#define C_ELF_W 2U
#define C_ELF_R 4U
#define C_ELF_MAX_ALIGN (2UL * 1024 * 1024)
#define C_ELF_MAX_SPAN (2UL * 1024 * 1024 * 1024)
#define C_ELF_ADDR_MAX 0x7fffffffffffffffUL

struct c_elf_header {
    u8 ident[16];
    u16 type;
    u16 machine;
    u32 version;
    u64 entry;
    u64 phoff;
    u64 shoff;
    u32 flags;
    u16 ehsize;
    u16 phentsize;
    u16 phnum;
    u16 shentsize;
    u16 shnum;
    u16 shstrndx;
};

_Static_assert(sizeof(struct c_elf_header) == 64, "ELF64 header size");
_Static_assert(__builtin_offsetof(struct c_elf_header, phoff) == 32,
               "ELF64 program header offset");
_Static_assert(__builtin_offsetof(struct c_elf_header, phnum) == 56,
               "ELF64 program header count");
_Static_assert(sizeof(struct c_elf_phdr) == 56, "ELF64 program header size");
_Static_assert(__builtin_offsetof(struct c_elf_phdr, offset) == 8,
               "ELF64 segment offset");
_Static_assert(__builtin_offsetof(struct c_elf_phdr, align) == 48,
               "ELF64 segment alignment");

static u64 c_elf_round(u64 value, u64 page)
{
    return (value + page - 1) & ~(page - 1);
}

static int c_elf_prot(u32 flags)
{
    int prot = 0;
    if (flags & C_ELF_R) prot |= C_PROT_READ;
    if (flags & C_ELF_W) prot |= C_PROT_WRITE;
    if (flags & C_ELF_X) prot |= C_PROT_EXEC;
    return prot;
}

static long c_elf_read(long fd, void *buffer, u64 size, u64 offset)
{
    u8 *out = buffer;
    while (size) {
        long result = c_sys4(C_NR_pread64, fd, (long)out,
                             (long)size, (long)offset);
        if (result == -C_EINTR) continue;
        if (c_is_error(result)) return result;
        if (!result || (u64)result > size) return -C_ENOEXEC;
        out += (u64)result;
        size -= (u64)result;
        offset += (u64)result;
    }
    return 0;
}

static long c_elf_fixed(u64 address, u64 size, int prot, int flags,
                        long fd, u64 offset)
{
    long result = c_sys6(C_NR_mmap, (long)address, (long)size, prot,
                         flags | C_MAP_PRIVATE | C_MAP_FIXED,
                         fd, (long)offset);
    if (c_is_error(result)) return result;
    if ((u64)result != address) {
        c_sys2(C_NR_munmap, result, (long)size);
        return -C_ENOMEM;
    }
    return 0;
}

static long c_elf_segment(long fd, const struct c_elf_phdr *ph,
                          u64 bias, u64 page)
{
    u64 mask = page - 1;
    u64 start = ph->vaddr & ~mask;
    u64 end = c_elf_round(ph->vaddr + ph->memsz, page);
    u64 file_end = ph->vaddr + ph->filesz;
    u64 file_page = c_elf_round(file_end, page);
    int prot = c_elf_prot(ph->flags);
    long result;

    if (!ph->filesz)
        return c_elf_fixed(bias + start, end - start, prot,
                           C_MAP_ANONYMOUS, -1, 0);

    result = c_elf_fixed(bias + start, file_page - start, prot, 0, fd,
                         ph->offset & ~mask);
    if (result < 0) return result;

    if (ph->memsz > ph->filesz && file_end < file_page) {
        u64 last = bias + (file_end & ~mask);
        int temporary = (prot | C_PROT_WRITE) & ~C_PROT_EXEC;
        if (!(prot & C_PROT_WRITE)) {
            result = c_sys3(C_NR_mprotect, (long)last, (long)page,
                             temporary);
            if (result < 0) return result;
        }
        memset((void *)(bias + file_end), 0, file_page - file_end);
        if (!(prot & C_PROT_WRITE)) {
            result = c_sys3(C_NR_mprotect, (long)last, (long)page, prot);
            if (result < 0) return result;
        }
    }
    if (end > file_page)
        return c_elf_fixed(bias + file_page, end - file_page, prot,
                           C_MAP_ANONYMOUS, -1, 0);
    return 0;
}

long c_elf_prepare(const char *host_path, struct c_elf_plan *plan)
{
    struct c_elf_header eh;
    u64 page = c_config.page_size;
    u64 file_size, ph_size, ph_end;
    u64 low = C_ELF_ADDR_MAX, high = 0, alignment;
    u64 ph_address = 0;
    long fd, result, error = -C_ENOEXEC;
    int count = 0, explicit_phdr = -1, entry_ok = 0, phdr_ok = 0;
    int interp_seen = 0;

    if (!plan) return -C_EFAULT;
    plan->fd = -1;
    struct c_image *image = &plan->image;
    struct c_elf_phdr *ph = plan->ph;
    u16 *loads = plan->loads;
    memset(image, 0, sizeof(*image));
    if (!host_path) return -C_EFAULT;
    if (page != 4096 && page != 16384 && page != 65536)
        return -C_EINVAL;
    alignment = page;

    fd = c_sys4(C_NR_openat, C_AT_FDCWD, (long)host_path,
                C_O_RDONLY | C_O_CLOEXEC, 0);
    if (c_is_error(fd)) return fd;
    result = c_sys3(C_NR_lseek, fd, 0, 2);
    if (c_is_error(result)) {
        error = result;
        goto fail;
    }
    file_size = (u64)result;
    if (file_size < sizeof(eh)) goto fail;
    result = c_elf_read(fd, &eh, sizeof(eh), 0);
    if (result < 0) {
        error = result;
        goto fail;
    }
    if (eh.ident[0] != 0x7f || eh.ident[1] != 'E' ||
        eh.ident[2] != 'L' || eh.ident[3] != 'F' ||
        eh.ident[4] != 2 || eh.ident[5] != 1 || eh.ident[6] != 1 ||
        eh.version != 1 || eh.machine != C_ELF_AARCH64 ||
        (eh.type != C_ELF_EXEC && eh.type != C_ELF_DYN) ||
        eh.ehsize != sizeof(eh) || eh.phentsize != sizeof(ph[0]) ||
        !eh.phnum || eh.phnum > C_ELF_MAX_PHDR ||
        eh.phoff < sizeof(eh) || (eh.phoff & 7))
        goto fail;
    ph_size = (u64)eh.phnum * sizeof(ph[0]);
    if (eh.phoff > file_size || ph_size > file_size - eh.phoff)
        goto fail;
    ph_end = eh.phoff + ph_size;
    result = c_elf_read(fd, ph, ph_size, eh.phoff);
    if (result < 0) {
        error = result;
        goto fail;
    }

    for (u16 i = 0; i < eh.phnum; ++i) {
        const struct c_elf_phdr *p = &ph[i];
        if (!p->type) continue;
        if (p->offset > file_size || p->filesz > file_size - p->offset ||
            p->vaddr > C_ELF_ADDR_MAX ||
            p->memsz > C_ELF_ADDR_MAX - p->vaddr)
            goto fail;
        if (p->type == C_ELF_GNU_STACK && (p->flags & C_ELF_X))
            goto fail;
        if (p->type == C_ELF_INTERP) {
            if (interp_seen || p->filesz < 2 ||
                p->filesz > sizeof(image->interpreter))
                goto fail;
            interp_seen = 1;
            result = c_elf_read(fd, image->interpreter, p->filesz, p->offset);
            if (result < 0) {
                error = result;
                goto fail;
            }
            if (image->interpreter[0] != '/' ||
                image->interpreter[p->filesz - 1])
                goto fail;
            for (u64 j = 0; j + 1 < p->filesz; ++j)
                if (!image->interpreter[j]) goto fail;
        }
        if (p->type == C_ELF_PHDR) {
            if (explicit_phdr >= 0 || p->offset != eh.phoff ||
                p->filesz < ph_size || p->memsz < p->filesz)
                goto fail;
            explicit_phdr = i;
        }
        if (p->type != C_ELF_LOAD) continue;
        if (p->filesz > p->memsz ||
            (p->flags & (C_ELF_W | C_ELF_X)) == (C_ELF_W | C_ELF_X) ||
            p->align > C_ELF_MAX_ALIGN ||
            (p->align > 1 && ((p->align & (p->align - 1)) ||
             (p->offset & (p->align - 1)) !=
             (p->vaddr & (p->align - 1)))) ||
            (p->offset & (page - 1)) != (p->vaddr & (page - 1)) ||
            p->vaddr + p->memsz > C_ELF_ADDR_MAX - (page - 1))
            goto fail;
        if (p->align > alignment) alignment = p->align;
        if (!p->memsz) continue;
        u64 start = p->vaddr & ~(page - 1);
        u64 end = c_elf_round(p->vaddr + p->memsz, page);
        if (start < low) low = start;
        if (end > high) high = end;
        if ((p->flags & C_ELF_X) && eh.entry >= p->vaddr &&
            eh.entry - p->vaddr < p->memsz)
            entry_ok = 1;
        int j = count;
        while (j && ph[loads[j - 1]].vaddr > p->vaddr) {
            loads[j] = loads[j - 1];
            --j;
        }
        loads[j] = i;
        ++count;
    }
    if (!count || !entry_ok || high <= low || high - low > C_ELF_MAX_SPAN)
        goto fail;

    for (int i = 0; i < count; ++i) {
        const struct c_elf_phdr *p = &ph[loads[i]];
        if ((p->flags & C_ELF_R) && eh.phoff >= p->offset &&
            ph_end - p->offset <= p->filesz) {
            u64 address = p->vaddr + eh.phoff - p->offset;
            if (explicit_phdr >= 0) {
                const struct c_elf_phdr *h = &ph[explicit_phdr];
                if (address == h->vaddr &&
                    h->filesz <= p->filesz - (eh.phoff - p->offset) &&
                    h->memsz <= p->memsz - (eh.phoff - p->offset)) {
                    ph_address = address;
                    phdr_ok = 1;
                }
            } else {
                if (phdr_ok && ph_address != address) goto fail;
                ph_address = address;
                phdr_ok = 1;
            }
        }
        if (!i) continue;
        const struct c_elf_phdr *a = &ph[loads[i - 1]];
        u64 a_end = a->vaddr + a->memsz;
        u64 shared = p->vaddr & ~(page - 1);
        if (a_end > p->vaddr) goto fail;
        if (c_elf_round(a_end, page) <= shared) continue;

        /* Shared pages must retain one file translation and cannot contain BSS. */
        if (a->filesz != a->memsz || !p->filesz ||
            (p->memsz > p->filesz && p->vaddr + p->filesz < shared + page) ||
            (a->offset & ~(page - 1)) +
                shared - (a->vaddr & ~(page - 1)) !=
                (p->offset & ~(page - 1)) ||
            ((a->flags | p->flags) & (C_ELF_W | C_ELF_X)) ==
                (C_ELF_W | C_ELF_X))
            goto fail;
        if (i > 1) {
            const struct c_elf_phdr *before = &ph[loads[i - 2]];
            if (c_elf_round(before->vaddr + before->memsz, page) > shared)
                goto fail;
        }
    }
    if (!phdr_ok) goto fail;

    image->entry = eh.entry;
    image->phdr = ph_address;
    image->phnum = eh.phnum;
    image->phent = eh.phentsize;
    image->brk_start = high;
    plan->type = eh.type;
    plan->count = count;
    plan->low = low;
    plan->alignment = alignment;
    plan->page = page;
    plan->fd = fd;
    return 0;

fail:
    c_sys1(C_NR_close, fd);
    memset(image, 0, sizeof(*image));
    return error;
}

void c_elf_release(struct c_elf_plan *plan)
{
    if (!plan) return;
    if (plan->fd >= 0) c_sys1(C_NR_close, plan->fd);
    plan->fd = -1;
}

long c_elf_map_prepared(struct c_elf_plan *plan, struct c_image *mapped)
{
    if (!plan) return -C_EFAULT;
    if (plan->fd < 0) return -C_EBADF;
    if (!mapped) {
        c_elf_release(plan);
        return -C_EFAULT;
    }
    const u64 page = plan->page, low = plan->low, alignment = plan->alignment;
    const u64 span = plan->image.brk_start - low;
    const struct c_elf_phdr *ph = plan->ph;
    const u16 *loads = plan->loads;
    u64 reserve_size = span, hint = 0, bias = 0, owned_start = 0, owned_size = 0;
    int flags = C_MAP_PRIVATE | C_MAP_ANONYMOUS;
    if (plan->type == C_ELF_DYN) reserve_size += alignment - page;
    if (plan->type == C_ELF_EXEC) {
        flags |= C_MAP_FIXED_NOREPLACE;
        hint = low;
    }
    long result = c_sys6(C_NR_mmap, (long)hint, (long)reserve_size,
                         0, flags, -1, 0);
    if (c_is_error(result)) goto fail;
    owned_start = (u64)result;
    owned_size = reserve_size;
    if (plan->type == C_ELF_EXEC && owned_start != low) {
        /* Linux 4.14 may ignore NOREPLACE and treat the address as a hint. */
        result = -C_EEXIST;
        goto fail;
    }
    if (owned_start > C_ELF_ADDR_MAX - reserve_size) {
        result = -C_ENOMEM;
        goto fail;
    }
    if (plan->type == C_ELF_DYN) {
        u64 prefix = (low - owned_start) & (alignment - 1);
        u64 start = owned_start + prefix;
        if (start < low) {
            result = -C_ENOMEM;
            goto fail;
        }
        bias = start - low;
        if (prefix) {
            result = c_sys2(C_NR_munmap, (long)owned_start, (long)prefix);
            if (result < 0) goto fail;
            owned_start = start;
            owned_size -= prefix;
        }
        if (owned_size > span) {
            result = c_sys2(C_NR_munmap, (long)(owned_start + span),
                             (long)(owned_size - span));
            if (result < 0) goto fail;
            owned_size = span;
        }
    }
    for (int i = 0; i < plan->count; ++i) {
        result = c_elf_segment(plan->fd, &ph[loads[i]], bias, page);
        if (result < 0) goto fail;
    }
    for (int i = 1; i < plan->count; ++i) {
        const struct c_elf_phdr *a = &ph[loads[i - 1]];
        const struct c_elf_phdr *p = &ph[loads[i]];
        u64 shared = p->vaddr & ~(page - 1);
        if (c_elf_round(a->vaddr + a->memsz, page) <= shared) continue;
        result = c_sys3(C_NR_mprotect, (long)(bias + shared), (long)page,
                        c_elf_prot(a->flags | p->flags));
        if (result < 0) goto fail;
    }

    if (mapped != &plan->image) *mapped = plan->image;
    mapped->entry += bias;
    mapped->phdr += bias;
    mapped->brk_start += bias;
    mapped->base = bias;
    mapped->map_start = owned_start;
    mapped->map_size = owned_size;
    c_elf_release(plan);
    return 0;

fail:
    if (owned_size)
        c_sys2(C_NR_munmap, (long)owned_start, (long)owned_size);
    c_elf_release(plan);
    memset(mapped, 0, sizeof(*mapped));
    return result;
}

static long c_elf_open(const char *host_path, struct c_image *image, int map_image)
{
    struct c_elf_plan plan;
    long r = c_elf_prepare(host_path, &plan);
    if (r == 0 && map_image) return c_elf_map_prepared(&plan, image);
    if (image) *image = plan.image;
    c_elf_release(&plan);
    return r;
}

long c_elf_probe(const char *host_path, struct c_image *image)
{
    return c_elf_open(host_path, image, 0);
}

long c_elf_load(const char *host_path, struct c_image *image)
{
    return c_elf_open(host_path, image, image != 0);
}

void c_elf_unload(struct c_image *image)
{
    if (!image) return;
    if (image->map_size)
        c_sys2(C_NR_munmap, (long)image->map_start, (long)image->map_size);
    memset(image, 0, sizeof(*image));
}
