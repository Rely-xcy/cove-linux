#include "cove.h"
#include <sys/stat.h>
#include <sys/statfs.h>

#define C_STATX_UID 0x8U
#define C_STATX_GID 0x10U
struct c_statx_prefix {
    u32 mask, block_size;
    u64 attributes;
    u32 links, uid, gid;
};
_Static_assert(sizeof(struct stat) == 128 && __builtin_offsetof(struct stat, st_uid) == 24 &&
               __builtin_offsetof(struct stat, st_gid) == 28, "AArch64 stat owner ABI");
_Static_assert(__builtin_offsetof(struct c_statx_prefix, uid) == 20 &&
               __builtin_offsetof(struct c_statx_prefix, gid) == 24, "AArch64 statx owner ABI");

#define HEAP_SIZE (256UL * 1024 * 1024)
static u64 heap_base, heap_end, heap_mapped;
long c_signal_action(u64 *args);
long c_signal_mask(u64 *args, struct c_ucontext *uc);

long c_brk_init(void)
{
    long r = c_map(HEAP_SIZE, 0);
    if (c_is_error(r)) return r;
    heap_base = heap_end = heap_mapped = (u64)r;
    return 0;
}

static long guest_brk(u64 requested)
{
    if (!requested) return (long)heap_end;
    if (requested < heap_base || requested > heap_base + HEAP_SIZE) return (long)heap_end;
    u64 end = (requested + c_config.page_size - 1) & ~(c_config.page_size - 1);
    if (end > heap_mapped) {
        long r = c_sys3(C_NR_mprotect, heap_mapped, end - heap_mapped,
                       C_PROT_READ | C_PROT_WRITE);
        if (r < 0) return (long)heap_end;
    } else if (end < heap_mapped) {
        long r = c_sys6(C_NR_mmap, end, heap_mapped - end, 0,
                       C_MAP_PRIVATE | C_MAP_ANONYMOUS | C_MAP_FIXED, -1, 0);
        if (c_is_error(r)) return (long)heap_end;
    }
    heap_mapped = end;
    heap_end = requested;
    return (long)requested;
}

static long passthrough(long nr, const u64 *a)
{
    return c_sys6(nr, a[0], a[1], a[2], a[3], a[4], a[5]);
}

static long guest_cwd(u64 buffer, u64 size)
{
    if (!size) return -C_EINVAL;
    if (!buffer) return -C_EFAULT;
    char host[C_PATH_MAX], guest[C_PATH_MAX];
    long r;
    if (c_config.root_id) r = c_fd_guest(c_config.cwd_fd, guest);
    else {
        r = c_sys2(C_NR_getcwd, (long)host, sizeof(host));
        if (r >= 0) r = c_unpath(host, guest, sizeof(guest));
    }
    if (r < 0) return r;
    usize n = c_strlen(guest) + 1;
    if (n > size) return -C_ERANGE;
    memcpy((void *)buffer, guest, n);
    return (long)n;
}

static long empty_fd(int fd)
{
    if (fd != C_AT_FDCWD && (fd < 0 || c_private_fd(fd))) return -C_EBADF;
    long held = fd == C_AT_FDCWD ? c_pin_anchor(c_config.cwd_fd, 1) :
                c_sys3(C_NR_fcntl, fd, C_F_DUPFD_CLOEXEC, 3);
    if (held < 0) return held;
    if (c_config.anchored && !c_memfd((int)held)) {
        char guest[C_PATH_MAX];
        long r = c_fd_guest((int)held, guest);
        if (r < 0) { c_sys1(C_NR_close, held); return r; }
    }
    return held;
}

static long guest_readlink(u64 *a)
{
    if (!a[1] || !a[2]) return -C_EFAULT;
    if (!a[3]) return -C_EINVAL;
    char guest[C_PATH_MAX], host[C_PATH_MAX], value[C_PATH_MAX];
    const char *p = (const char *)a[1];
    long r;
    if (c_config.root_id && !*p) {
        r = empty_fd((int)a[0]);
        if (r < 0) return r;
        struct c_location loc = {.fd = (int)r, .parent = -1};
        r = c_read_location(&loc, value);
        c_put(&loc);
    } else {
        r = c_guest_path((int)a[0], p, guest);
        if (r < 0) return r;
        if (c_config.root_id) {
            struct c_location loc;
            r = c_lookup((int)a[0], p, C_LOOK_READLINK, &loc);
            if (r < 0) return r;
            r = c_read_location(&loc, value);
            c_put(&loc);
        } else if (!c_strcmp(guest, "/proc/self/exe") || !c_strcmp(guest, "/proc/thread-self/exe")) {
            r = c_copy(value, sizeof(value), c_config.executable);
        } else if (!c_strcmp(guest, "/proc/self/cwd") || !c_strcmp(guest, "/proc/thread-self/cwd")) {
            r = guest_cwd((u64)value, sizeof(value));
            if (r >= 0) --r;
        } else {
            r = c_path((int)a[0], p, host, 0);
            if (r < 0) return r;
            r = c_sys4(C_NR_readlinkat, C_AT_FDCWD, (long)host, (long)value, sizeof(value) - 1);
            if (r >= 0) {
                value[r] = 0;
                if ((c_prefix(guest, "/proc/self/fd") || c_prefix(guest, "/proc/thread-self/fd")) &&
                    c_unpath(value, host, sizeof(host)) >= 0) r = c_copy(value, sizeof(value), host);
            }
        }
    }
    if (r < 0) return r;
    if ((u64)r > a[3]) r = (long)a[3];
    memcpy((void *)a[2], value, (usize)r);
    return r;
}

static long default_setid(long nr, u32 id)
{
    u32 ids[3];
    long r = c_sys3(nr == C_NR_setgid ? C_NR_getresgid : C_NR_getresuid,
                    (long)&ids[0], (long)&ids[1], (long)&ids[2]);
    if (r < 0) return r;
    return id == ids[0] || id == ids[2] ? 0 : -C_EPERM;
}

static long copy_ids(void *dst, const void *src, usize bytes)
{
    if (!bytes) return 0;
    if (!dst || !src) return -C_EFAULT;
    int fd[2];
    long r = c_sys2(C_NR_pipe2, (long)fd, C_O_CLOEXEC);
    if (r < 0) return r;
    /* Kernel copies report EFAULT instead of faulting the SIGSYS handler. */
    for (usize at = 0; at < bytes;) {
        usize n = bytes - at;
        if (n > 4096) n = 4096;
        do r = c_sys3(C_NR_write, fd[1], (long)src + at, n); while (r == -C_EINTR);
        if (r <= 0) { if (!r) r = -C_EIO; break; }
        n = (usize)r;
        do r = c_sys3(C_NR_read, fd[0], (long)dst + at, n); while (r == -C_EINTR);
        if (r != (long)n) { if (r >= 0) r = -C_EFAULT; break; }
        at += n;
    }
    c_sys1(C_NR_close, fd[0]); c_sys1(C_NR_close, fd[1]);
    return r < 0 ? r : 0;
}

static long identity(long nr, u64 *a, int group)
{
    u32 *real = group ? &c_config.guest_gid : &c_config.guest_uid;
    u32 *eff = group ? &c_config.guest_egid : &c_config.guest_euid;
    u32 *saved = group ? &c_config.guest_sgid : &c_config.guest_suid;
    u32 *fs = group ? &c_config.guest_fsgid : &c_config.guest_fsuid;
    u32 r = (u32)a[0], e = (u32)a[1], s = (u32)a[2], none = (u32)-1;
    int privileged = !c_config.guest_euid;
    if (nr != C_NR_getuid && nr != C_NR_geteuid && nr != C_NR_getresuid &&
        nr != C_NR_getgid && nr != C_NR_getegid && nr != C_NR_getresgid &&
        !(r == none && (nr == C_NR_setfsuid || nr == C_NR_setfsgid))) {
        long v = c_mutable_state();
        if (v < 0) return v;
    }
    switch (nr) {
    case C_NR_getuid: case C_NR_getgid: return *real;
    case C_NR_geteuid: case C_NR_getegid: return *eff;
    case C_NR_getresuid: case C_NR_getresgid: {
        long v = copy_ids((void *)a[0], real, sizeof(*real));
        if (v >= 0) v = copy_ids((void *)a[1], eff, sizeof(*eff));
        if (v >= 0) v = copy_ids((void *)a[2], saved, sizeof(*saved));
        return v;
    }
    case C_NR_setfsuid: case C_NR_setfsgid: {
        u32 old = *fs;
        if (r != none && (privileged || r == *real || r == *eff || r == *saved)) *fs = r;
        return old;
    }
    case C_NR_setuid: case C_NR_setgid:
        if (r == none) return -C_EINVAL;
        if (!privileged && r != *real && r != *saved) return -C_EPERM;
        if (privileged) *real = *saved = r;
        *fs = *eff = r;
        return 0;
    case C_NR_setreuid: case C_NR_setregid:
        if (!privileged && ((r != none && r != *real && r != *eff) ||
            (e != none && e != *real && e != *eff && e != *saved))) return -C_EPERM;
        s = (r != none || (e != none && e != *real)) ? (e == none ? *eff : e) : none;
        break;
    default:
        if (!privileged && ((r != none && r != *real && r != *eff && r != *saved) ||
            (e != none && e != *real && e != *eff && e != *saved) ||
            (s != none && s != *real && s != *eff && s != *saved))) return -C_EPERM;
    }
    if (r != none) *real = r;
    if (e != none) *eff = e;
    if (s != none) *saved = s;
    *fs = *eff;
    return 0;
}

static long groups(long nr, u64 *a)
{
    int size = (int)a[0];
    u32 *list = (u32 *)a[1];
    if (nr == C_NR_getgroups) {
        if (size < 0 || (size && size < c_config.group_count)) return -C_EINVAL;
        if (size && c_config.group_count) {
            long r = copy_ids(list, c_groups, (usize)c_config.group_count * sizeof(u32));
            if (r < 0) return r;
        }
        return c_config.group_count;
    }
    if (c_config.guest_euid) return -C_EPERM;
    if (size < 0 || size > C_MAX_GROUPS) return -C_EINVAL;
    if (size && !list) return -C_EFAULT;
    long r = c_mutable_state();
    if (r < 0) return r;
    if (!size) { c_config.group_count = 0; return 0; }
    usize bytes = (usize)size * sizeof(u32);
    long mem = c_map(bytes, C_PROT_READ | C_PROT_WRITE);
    if (c_is_error(mem)) return mem;
    u32 *copy = (u32 *)mem;
    r = copy_ids(copy, list, bytes);
    if (r >= 0) for (int i = 0; i < size; ++i) if (copy[i] == (u32)-1) { r = -C_EINVAL; break; }
    if (r >= 0) { memcpy(c_groups, copy, bytes); c_config.group_count = size; }
    c_sys2(C_NR_munmap, mem, bytes);
    return r;
}

static void guest_stat(long nr, void *buffer)
{
    if (nr == C_NR_statx) {
        struct c_statx_prefix *st = buffer;
        if ((st->mask & C_STATX_UID) && st->uid == c_config.host_uid) st->uid = c_config.guest_uid;
        if ((st->mask & C_STATX_GID) && st->gid == c_config.host_gid) st->gid = c_config.guest_gid;
    } else {
        struct stat *st = buffer;
        if (st->st_uid == c_config.host_uid) st->st_uid = c_config.guest_uid;
        if (st->st_gid == c_config.host_gid) st->st_gid = c_config.guest_gid;
    }
}

static long owner(int fd, u32 uid, u32 gid, int by_fd)
{
    struct stat st;
    long r;
    if (by_fd) {
        r = c_sys3(C_NR_fcntl, fd, C_F_GETFL, 0);
        if (r < 0) return r;
        if (r & C_O_PATH) return -C_EBADF;
    }
    r = c_sys2(C_NR_fstat, fd, (long)&st);
    if (r < 0) return r;
    u32 old_u = st.st_uid == c_config.host_uid ? c_config.guest_uid : st.st_uid;
    u32 old_g = st.st_gid == c_config.host_gid ? c_config.guest_gid : st.st_gid;
    if (c_config.guest_euid) {
        if (c_config.guest_fsuid != old_u || (uid != (u32)-1 && uid != old_u)) return -C_EPERM;
        if (gid != (u32)-1 && gid != old_g && gid != c_config.guest_fsgid) {
            int i = 0;
            while (i < c_config.group_count && c_groups[i] != gid) ++i;
            if (i == c_config.group_count) return -C_EPERM;
        }
    }
    /* Guest IDs without a host mapping must never reach the Android kernel. */
    if ((uid != (u32)-1 && uid != c_config.guest_uid) ||
        (gid != (u32)-1 && gid != c_config.guest_gid)) {
        struct statfs fs;
        r = c_sys2(C_NR_fstatfs, fd, (long)&fs);
        return r < 0 ? r : fs.f_flags & ST_RDONLY ? -C_EROFS : 0;
    }
    u32 hu = uid == (u32)-1 ? uid : c_config.host_uid;
    u32 hg = gid == (u32)-1 ? gid : c_config.host_gid;
    if (by_fd) r = c_sys3(C_NR_fchown, fd, hu, hg);
    else r = c_sys5(C_NR_fchownat, fd, (long)"", hu, hg, C_AT_EMPTY_PATH | C_AT_SYMLINK_NOFOLLOW);
    return r == -C_EPERM && !c_config.guest_euid ? 0 : r;
}

static long stat_at(long nr, int fd, u64 *a)
{
    long r;
    if (nr == C_NR_statx)
        r = c_sys5(nr, fd, (long)"", a[2] | C_AT_EMPTY_PATH, a[3], a[4]);
    else r = c_sys4(nr, fd, (long)"", a[2], a[3] | C_AT_EMPTY_PATH);
    if (r >= 0) guest_stat(nr, (void *)a[nr == C_NR_statx ? 4 : 2]);
    return r;
}

static unsigned open_need(long flags)
{
    if (flags & C_O_PATH) return 0;
    unsigned need;
    switch (flags & 3) {
    case C_O_WRONLY: need = C_ELEV_WRITE; break;
    case C_O_RDWR: need = C_ELEV_READ | C_ELEV_WRITE; break;
    default: need = C_ELEV_READ; break;
    }
    if (flags & C_O_TRUNC) need |= C_ELEV_WRITE;
    return need;
}

static unsigned access_need(long mode)
{
    switch (mode & 7) {
    case 1: return C_ELEV_SEARCH;
    case 2: return C_ELEV_WRITE;
    case 3: return C_ELEV_SEARCH | C_ELEV_WRITE;
    case 4: return C_ELEV_READ;
    case 5: return C_ELEV_READ | C_ELEV_SEARCH;
    case 6: return C_ELEV_READ | C_ELEV_WRITE;
    case 7: return C_ELEV_READ | C_ELEV_WRITE | C_ELEV_SEARCH;
    default: return 0;
    }
}

static long anchored_one(long nr, u64 *a, int index, int follow)
{
    int d = index && nr != C_NR_inotify_add_watch ? (int)a[0] : C_AT_FDCWD;
    const char *p = (const char *)a[index];
    if (nr == C_NR_fchownat && (a[4] & ~(u64)(C_AT_EMPTY_PATH | C_AT_SYMLINK_NOFOLLOW))) return -C_EINVAL;
    if (nr == C_NR_utimensat && !p) {
        long fd = empty_fd(d);
        if (fd < 0) return fd;
        long r = c_sys4(nr, fd, 0, a[2], a[3]);
        c_sys1(C_NR_close, fd); return r;
    }
    if (p && !*p && index) {
        u64 flags = nr == C_NR_statx ? a[2] : nr == C_NR_fchownat ? a[4] : a[3];
        if ((flags & C_AT_EMPTY_PATH) && (nr == C_NR_statx || nr == C_NR_newfstatat ||
            nr == C_NR_fchownat || nr == C_NR_faccessat2 || nr == C_NR_utimensat || nr == C_NR_fchmodat2)) {
            long fd = empty_fd(d);
            if (fd < 0) return fd;
            long r;
            if (nr == C_NR_statx || nr == C_NR_newfstatat) r = stat_at(nr, (int)fd, a);
            else if (nr == C_NR_fchownat) r = owner((int)fd, (u32)a[2], (u32)a[3], 0);
            else r = c_sys4(nr, fd, (long)"", a[2], flags);
            c_sys1(C_NR_close, fd); return r;
        }
    }
    struct c_location loc;
    long r = c_lookup(d, p, follow, &loc);
    if (r < 0) return r;
    char host[40];
    r = c_location_path(&loc, host);
    switch (nr) {
    case C_NR_openat: {
        long flags = (long)a[2];
        if ((flags & (C_O_CREAT | C_O_EXCL)) == (C_O_CREAT | C_O_EXCL) && loc.fd >= 0) { r = -C_EEXIST; break; }
        if (loc.fd < 0) {
            if (loc.trailing || !(flags & C_O_CREAT)) { r = -C_ENOENT; break; }
            r = c_sys4(nr, loc.parent, (long)loc.name, flags | C_O_NOFOLLOW, a[3]);
        } else if (S_ISLNK(loc.mode)) {
            if ((flags & C_O_DIRECTORY) || !(flags & C_O_PATH)) r = flags & C_O_DIRECTORY ? -C_ENOTDIR : -C_ELOOP;
            else r = c_sys3(C_NR_fcntl, loc.fd, flags & C_O_CLOEXEC ? C_F_DUPFD_CLOEXEC : C_F_DUPFD, 0);
        } else {
            c_elev(loc.fd, open_need(flags));
            r = c_sys4(nr, C_AT_FDCWD, (long)host, flags & ~C_O_NOFOLLOW, a[3]);
        }
        break;
    }
    case C_NR_mkdirat: case C_NR_mknodat: case C_NR_unlinkat:
        if (loc.mount) r = nr == C_NR_unlinkat ? -C_EBUSY : -C_EEXIST;
        else if (loc.fd < 0 && loc.trailing && nr != C_NR_mkdirat) r = -C_ENOENT;
        else r = c_sys4(nr, loc.parent, (long)loc.name, a[2], a[3]);
        break;
    default:
        if (r < 0) break;
        switch (nr) {
        case C_NR_newfstatat: case C_NR_statx: r = stat_at(nr, loc.fd, a); break;
        case C_NR_fchownat: r = owner(loc.fd, (u32)a[2], (u32)a[3], 0); break;
        case C_NR_utimensat:
            if (S_ISLNK(loc.mode)) r = c_sys4(nr, loc.parent, (long)loc.name, a[2], a[3]);
            else r = c_sys4(nr, C_AT_FDCWD, (long)host, a[2], a[3] & ~C_AT_SYMLINK_NOFOLLOW);
            break;
        case C_NR_faccessat2:
            if (S_ISLNK(loc.mode)) r = c_sys4(nr, loc.parent, (long)loc.name, a[2], a[3]);
            else {
                c_elev(loc.fd, access_need((long)a[2]));
                r = c_sys4(nr, C_AT_FDCWD, (long)host, a[2], a[3] & ~C_AT_SYMLINK_NOFOLLOW);
            }
            break;
        case C_NR_fchmodat2:
            r = S_ISLNK(loc.mode) ? c_sys4(nr, loc.parent, (long)loc.name, a[2], a[3])
                                  : c_sys4(nr, C_AT_FDCWD, (long)host, a[2],
                                           a[3] & ~C_AT_SYMLINK_NOFOLLOW);
            break;
        case C_NR_faccessat: case C_NR_fchmodat:
            if (nr == C_NR_fchmodat) r = c_sys3(nr, C_AT_FDCWD, (long)host, a[2]);
            else {
                c_elev(loc.fd, access_need((long)a[2]));
                r = c_sys3(nr, C_AT_FDCWD, (long)host, a[2]);
            }
            break;
        case C_NR_truncate:
            c_elev(loc.fd, C_ELEV_WRITE);
            r = c_sys2(nr, (long)host, a[1]);
            break;
        case C_NR_statfs: r = c_sys2(C_NR_fstatfs, loc.fd, a[1]); break;
        case C_NR_inotify_add_watch:
            r = S_ISLNK(loc.mode) ? -C_ENOTSUP : c_sys3(nr, a[0], (long)host, a[2] & ~0x02000000UL); break;
        default: r = -C_ENOSYS;
        }
    }
    c_put(&loc);
    return r;
}

static long one_path(long nr, u64 *a, int index, int follow)
{
    if (c_config.root_id) return anchored_one(nr, a, index, follow);
    char host[C_PATH_MAX];
    const char *path = (const char *)a[index];
    if ((nr == C_NR_utimensat && !path) || (index && path && !*path &&
        ((nr == C_NR_newfstatat && (a[3] & C_AT_EMPTY_PATH)) ||
         (nr == C_NR_statx && (a[2] & C_AT_EMPTY_PATH)) ||
         (nr == C_NR_fchownat && (a[4] & C_AT_EMPTY_PATH))))) return passthrough(nr, a);
    long r = c_path(index ? (int)a[0] : C_AT_FDCWD, path, host, follow > 0);
    if (r < 0) return r;
    u64 b[6]; memcpy(b, a, sizeof(b));
    if (index) b[0] = (u64)(long)C_AT_FDCWD;
    b[index] = (u64)host;
    return passthrough(nr, b);
}

static long two_paths(long nr, u64 *a)
{
    if (!c_config.root_id) {
        char old[C_PATH_MAX], next[C_PATH_MAX];
        long r = c_path((int)a[0], (const char *)a[1], old, nr == C_NR_linkat && (a[4] & 0x400));
        if (r >= 0) r = c_path((int)a[2], (const char *)a[3], next, 0);
        return r < 0 ? r : c_sys5(nr, C_AT_FDCWD, (long)old, C_AT_FDCWD, (long)next, a[4]);
    }
    struct c_location old = {.fd = -1, .parent = -1}, next;
    long r = c_lookup((int)a[2], (const char *)a[3], -1, &next);
    if (r < 0) return r;
    if (next.mount) r = -C_EBUSY;
    else if (next.fd < 0 && next.trailing) r = -C_ENOENT;
    else if (nr == C_NR_linkat && (a[4] & C_AT_EMPTY_PATH) && a[1] && !*(const char *)a[1]) {
        long fd = empty_fd((int)a[0]);
        r = fd < 0 ? fd : c_sys5(nr, fd, (long)"", next.parent, (long)next.name, a[4]);
        if (fd >= 0) c_sys1(C_NR_close, fd);
    } else {
        r = c_lookup((int)a[0], (const char *)a[1], nr == C_NR_linkat && (a[4] & 0x400) ? 1 : -1, &old);
        if (r >= 0) {
            if (old.fd < 0) r = -C_ENOENT;
            else if (nr == C_NR_linkat && (a[4] & 0x400)) {
                char proc[40]; c_proc_fd(old.fd, proc);
                r = c_sys5(nr, C_AT_FDCWD, (long)proc, next.parent, (long)next.name, a[4]);
            } else if (old.mount) r = -C_EBUSY;
            else r = c_sys5(nr, old.parent, (long)old.name, next.parent, (long)next.name, a[4]);
        }
    }
    c_put(&old); c_put(&next);
    return r;
}

static long guest_xattr(long nr, u64 *a)
{
    int nofollow = nr == C_NR_lsetxattr || nr == C_NR_lgetxattr ||
                   nr == C_NR_llistxattr || nr == C_NR_lremovexattr;
    struct c_location loc;
    long r = c_lookup(C_AT_FDCWD, (const char *)a[0], !nofollow, &loc);
    if (r < 0) return r;
    char host[40 + sizeof(loc.name)];
    r = c_location_path(&loc, host);
    if (r >= 0) {
        if (nofollow && S_ISLNK(loc.mode)) {
            c_proc_fd(loc.parent, host);
            usize n = c_strlen(host); host[n++] = '/'; memcpy(host + n, loc.name, c_strlen(loc.name) + 1);
        } else if (nofollow) --nr;
        r = c_sys5(nr, (long)host, a[1], a[2], a[3], a[4]);
    }
    c_put(&loc);
    return r;
}

static long guest_execat(u64 *a)
{
    const char *path = (const char *)a[1];
    if (!path) return -C_EFAULT;
    if (a[4] & ~(u64)(C_AT_EMPTY_PATH | C_AT_SYMLINK_NOFOLLOW)) return -C_EINVAL;
    char guest[C_PATH_MAX];
    long r;
    if (!*path) {
        if (!(a[4] & C_AT_EMPTY_PATH)) return -C_ENOENT;
        if (!c_config.root_id) return -C_ENOTSUP;
        int fd = (int)a[0];
        if (c_private_fd(fd)) return -C_EBADF;
        struct stat st;
        r = c_sys2(C_NR_fstat, fd, (long)&st);
        if (r < 0) return r;
        if (S_ISLNK(st.st_mode)) return -C_ELOOP;
        if (!S_ISREG(st.st_mode)) return -C_EACCES;
        r = c_memfd(fd) ? 0 : c_fd_guest(fd, guest);
        if (r >= 0) c_proc_fd(fd, guest);
    } else {
        r = c_guest_path((int)a[0], path, guest);
        if (r >= 0 && c_config.root_id && (a[4] & C_AT_SYMLINK_NOFOLLOW)) {
            struct c_location loc;
            r = c_lookup((int)a[0], path, 0, &loc);
            if (r >= 0 && S_ISLNK(loc.mode)) r = -C_ELOOP;
            c_put(&loc);
        }
    }
    return r < 0 ? r : c_exec(guest, (char *const *)a[2], (char *const *)a[3]);
}

static long protected_close_range(u64 *a)
{
    unsigned first = (unsigned)a[0], last = (unsigned)a[1], flags = (unsigned)a[2];
    if (first > last || (flags & ~6U)) return -C_EINVAL;
    if (flags & 2U) return -C_ENOTSUP;
    for (;;) {
        unsigned keep = ~0U;
        for (int j = -2; j < c_config.bind_count; ++j) {
            unsigned fd = (unsigned)(j == -2 ? c_config.root_fd : j == -1 ? c_config.cwd_fd : c_config.binds[j].fd);
            if (first <= fd && fd <= last && fd < keep) keep = fd;
        }
        if (keep == ~0U) return c_sys3(C_NR_close_range, first, last, flags);
        if (first < keep) {
            long r = c_sys3(C_NR_close_range, first, keep - 1, flags);
            if (r < 0) return r;
        }
        if (keep == last) return 0;
        first = keep + 1;
    }
}

static long dispatch_syscall(long nr, u64 *a, struct c_ucontext *uc)
{
    switch (nr) {
    case C_NR_setuid: case C_NR_setgid:
        if (!c_config.root_id) return default_setid(nr, (u32)a[0]);
        return identity(nr, a, nr == C_NR_setgid);
    case C_NR_getuid: case C_NR_geteuid: case C_NR_getresuid: case C_NR_setresuid: case C_NR_setreuid: case C_NR_setfsuid:
        return c_config.root_id ? identity(nr, a, 0) : passthrough(nr, a);
    case C_NR_getgid: case C_NR_getegid: case C_NR_getresgid: case C_NR_setresgid: case C_NR_setregid: case C_NR_setfsgid:
        return c_config.root_id ? identity(nr, a, 1) : passthrough(nr, a);
    case C_NR_getgroups: case C_NR_setgroups: return c_config.root_id ? groups(nr, a) : passthrough(nr, a);
    case C_NR_close: case C_NR_fcntl: case C_NR_dup: case C_NR_dup3:
        if (c_private_fd((int)a[0]) || (nr == C_NR_dup3 && c_private_fd((int)a[1]))) return -C_EBADF;
        return passthrough(nr, a);
    case C_NR_close_range: return c_config.root_id && c_config.anchored ? protected_close_range(a) : passthrough(nr, a);
    case C_NR_setxattr: case C_NR_lsetxattr: case C_NR_getxattr: case C_NR_lgetxattr:
    case C_NR_listxattr: case C_NR_llistxattr: case C_NR_removexattr: case C_NR_lremovexattr:
        return c_config.root_id ? guest_xattr(nr, a) : passthrough(nr, a);
    case C_NR_mount: case C_NR_umount2: case C_NR_pivot_root: case C_NR_setns: case C_NR_unshare:
    case C_NR_capset: case C_NR_open_by_handle_at: case C_NR_name_to_handle_at:
        return c_config.root_id ? -C_EPERM : passthrough(nr, a);
    case C_NR_fstat: {
        if (c_private_fd((int)a[0])) return -C_EBADF;
        long r = passthrough(nr, a);
        if (r >= 0 && c_config.root_id) guest_stat(nr, (void *)a[1]);
        return r;
    }
    case C_NR_fchown: {
        if (!c_config.root_id) return passthrough(nr, a);
        if ((int)a[0] < 0) return -C_EBADF;
        long fd = empty_fd((int)a[0]);
        if (fd < 0) return fd;
        long r = owner((int)fd, (u32)a[1], (u32)a[2], 1);
        c_sys1(C_NR_close, fd); return r;
    }
    case C_NR_chroot: return c_config.root_id && !c_config.guest_euid ? c_jail((const char *)a[0]) : -C_EPERM;
    case C_NR_chdir:
        return c_config.root_id ? c_set_cwd(C_AT_FDCWD, (const char *)a[0]) : one_path(nr, a, 0, 1);
    case C_NR_fchdir:
        return c_config.root_id ? ((int)a[0] < 0 ? -C_EBADF : c_set_cwd((int)a[0], ".")) : passthrough(nr, a);
    case C_NR_getcwd: return guest_cwd(a[0], a[1]);
    case C_NR_readlinkat: return guest_readlink(a);
    case C_NR_brk: return guest_brk(a[0]);
    case C_NR_rt_sigaction: return c_signal_action(a);
    case C_NR_rt_sigprocmask: return c_signal_mask(a, uc);
    case C_NR_openat:
        return one_path(nr, a, 1, !(a[2] & C_O_NOFOLLOW) &&
                        (a[2] & (C_O_CREAT | C_O_EXCL)) != (C_O_CREAT | C_O_EXCL));
    case C_NR_newfstatat: return one_path(nr, a, 1, !(a[3] & C_AT_SYMLINK_NOFOLLOW));
    case C_NR_statx: return one_path(nr, a, 1, !(a[2] & C_AT_SYMLINK_NOFOLLOW));
    case C_NR_fchownat: return one_path(nr, a, 1, !(a[4] & C_AT_SYMLINK_NOFOLLOW));
    case C_NR_utimensat: return one_path(nr, a, 1, !(a[3] & C_AT_SYMLINK_NOFOLLOW));
    case C_NR_mkdirat: case C_NR_mknodat: case C_NR_unlinkat: return one_path(nr, a, 1, -1);
    case C_NR_faccessat2: return one_path(nr, a, 1, !c_config.root_id || !(a[3] & C_AT_SYMLINK_NOFOLLOW));
    case C_NR_fchmodat2: return c_config.root_id ? one_path(nr, a, 1, !(a[3] & C_AT_SYMLINK_NOFOLLOW)) : passthrough(nr, a);
    case C_NR_faccessat: case C_NR_fchmodat: return one_path(nr, a, 1, 1);
    case C_NR_truncate: case C_NR_statfs: return one_path(nr, a, 0, 1);
    case C_NR_inotify_add_watch: return one_path(nr, a, 1, !(a[2] & 0x02000000));
    case C_NR_linkat: case C_NR_renameat: case C_NR_renameat2: return two_paths(nr, a);
    case C_NR_symlinkat: {
        if (c_config.root_id) {
            struct c_location loc;
            long r = c_lookup((int)a[1], (const char *)a[2], -1, &loc);
            if (r < 0) return r;
            if (loc.mount) r = -C_EEXIST;
            else if (loc.fd < 0 && loc.trailing) r = -C_ENOENT;
            else r = c_sys3(nr, a[0], loc.parent, (long)loc.name);
            c_put(&loc);
            return r;
        }
        char host[C_PATH_MAX];
        long r = c_path((int)a[1], (const char *)a[2], host, 0);
        return r < 0 ? r : c_sys3(nr, a[0], C_AT_FDCWD, (long)host);
    }
    case C_NR_execve: return c_exec((const char *)a[0], (char *const *)a[1], (char *const *)a[2]);
    case C_NR_clone3: case C_NR_openat2: return c_config.root_id ? -C_ENOSYS : passthrough(nr, a);
    case C_NR_execveat: return guest_execat(a);
    default: return -C_ENOSYS;
    }
}

long c_dispatch(long nr, u64 *a, struct c_ucontext *uc)
{
    int elevated = c_elev_mark();
    long r = dispatch_syscall(nr, a, uc);
    if (c_elev_restore(elevated) < 0) {
        if (r >= 0 && (nr == C_NR_openat || nr == C_NR_openat2)) c_sys1(C_NR_close, r);
        return -C_EIO;
    }
    return r;
}
