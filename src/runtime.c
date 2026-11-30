#include "cove.h"

struct c_config c_config;
u32 c_groups[C_MAX_GROUPS];

void *memcpy(void *dst, const void *src, usize n)
{
    u8 *d = dst;
    const u8 *s = src;
    for (usize i = 0; i < n; ++i) d[i] = s[i];
    return dst;
}

void *memset(void *dst, int value, usize n)
{
    u8 *d = dst;
    for (usize i = 0; i < n; ++i) d[i] = (u8)value;
    return dst;
}

void *memmove(void *dst, const void *src, usize n)
{
    u8 *d = dst;
    const u8 *s = src;
    if (d < s) return memcpy(dst, src, n);
    while (n) { --n; d[n] = s[n]; }
    return dst;
}

int memcmp(const void *a, const void *b, usize n)
{
    const u8 *x = a, *y = b;
    for (usize i = 0; i < n; ++i) if (x[i] != y[i]) return x[i] - y[i];
    return 0;
}

usize c_strlen(const char *s)
{
    usize n = 0;
    while (s[n]) ++n;
    return n;
}

int c_strcmp(const char *a, const char *b)
{
    while (*a && *a == *b) { ++a; ++b; }
    return (u8)*a - (u8)*b;
}

int c_prefix(const char *path, const char *prefix)
{
    usize n = 0;
    while (prefix[n]) {
        if (!path[n] || path[n] != prefix[n]) return 0;
        ++n;
    }
    if (n == 1 && prefix[0] == '/') return 1;
    return !path[n] || path[n] == '/';
}

long c_copy(char *dst, usize cap, const char *src)
{
    if (!dst || !src) return -C_EFAULT;
    for (usize i = 0; i < cap; ++i) {
        dst[i] = src[i];
        if (!src[i]) return (long)i;
    }
    return -C_ENAMETOOLONG;
}

void c_print(const char *s)
{
    usize n = c_strlen(s);
    while (n) {
        long r = c_sys3(C_NR_write, 2, (long)s, n);
        if (r == -C_EINTR) continue;
        if (r <= 0) break;
        s += r;
        n -= (usize)r;
    }
}

void c_number(long n)
{
    char buf[32];
    usize end = sizeof(buf), pos = end;
    u64 value = n < 0 ? 0UL - (u64)n : (u64)n;
    do { buf[--pos] = '0' + value % 10; value /= 10; } while (value);
    if (n < 0) buf[--pos] = '-';
    c_sys3(C_NR_write, 2, (long)(buf + pos), end - pos);
}

void c_exit(int status)
{
    c_sys1(C_NR_exit_group, status);
    __builtin_unreachable();
}

void c_fail(const char *s, long error)
{
    c_print("cove-linux: ");
    c_print(s);
    if (error) { c_print(" (errno "); c_number(error < 0 ? -error : error); c_print(")"); }
    c_print("\n");
    c_exit(125);
}

long c_map(usize size, int prot)
{
    return c_sys6(C_NR_mmap, 0, size, prot, C_MAP_PRIVATE | C_MAP_ANONYMOUS, -1, 0);
}

long c_mutable_state(void)
{
    static long address, owner;
    long pid = c_sys0(C_NR_getpid);
    if (pid == owner) return 0;
    usize page = c_config.page_size ? c_config.page_size : 4096;
    if (address) {
        /* A fork loses this mapping; a vfork/CLONE_VM child still shares its
           parent's globals. It may exec but must not mutate the parent's IDs or root. */
        long r = c_sys3(C_NR_madvise, address, page, 10);
        if (r != -C_ENOMEM) return r < 0 ? r : -C_ENOTSUP;
    }
    long p = c_map(page, 0);
    if (c_is_error(p)) return p;
    long r = c_sys3(C_NR_madvise, p, page, 10);
    if (r < 0) { c_sys2(C_NR_munmap, p, page); return r; }
    address = p; owner = pid;
    return 0;
}
