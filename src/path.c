#include "cove.h"
#include <sys/stat.h>
#include <sys/statfs.h>

_Static_assert(sizeof(struct stat) == 128 && __builtin_offsetof(struct stat, st_mode) == 16 &&
               sizeof(((struct stat *)0)->st_mode) == 4, "AArch64 newfstatat ABI");

static long path_length(const char *path)
{
    usize n;

    if (!path)
        return -C_EFAULT;
    for (n = 0; n < C_PATH_MAX; ++n) {
        if (!path[n])
            return (long)n;
    }
    return -C_ENAMETOOLONG;
}

static int path_prefix(const char *path, usize length,
                       const char *prefix, usize prefix_length)
{
    if (!prefix_length || prefix[0] != '/' || length < prefix_length)
        return 0;
    if (prefix_length == 1)
        return path[0] == '/';
    return !memcmp(path, prefix, prefix_length) &&
           (!path[prefix_length] || path[prefix_length] == '/');
}

static long path_join(const char *base, const char *tail, char *out, usize cap)
{
    long a = path_length(base);
    long b = path_length(tail);
    usize skip, separator, length;

    if (!out)
        return -C_EFAULT;
    if (a < 0)
        return a;
    if (b < 0)
        return b;
    skip = a == 1 && base[0] == '/' && tail[0] == '/';
    separator = b && tail[0] != '/' && !(a == 1 && base[0] == '/');
    length = (usize)a + separator + (usize)b - skip;
    if (length >= C_PATH_MAX || length >= cap)
        return -C_ENAMETOOLONG;
    memmove(out + a + separator, tail + skip, (usize)b - skip + 1);
    if (separator)
        out[a] = '/';
    memmove(out, base, (usize)a);
    return 0;
}

static void path_parent(char *path, usize *length)
{
    while (*length > 1 && path[*length - 1] != '/')
        --*length;
    if (*length > 1)
        --*length;
    path[*length] = 0;
}

static long path_component(char *path, usize *length,
                           const char *component, usize size)
{
    usize separator = *length > 1;

    if (*length + separator + size >= C_PATH_MAX)
        return -C_ENAMETOOLONG;
    if (separator)
        path[(*length)++] = '/';
    memcpy(path + *length, component, size);
    *length += size;
    path[*length] = 0;
    return 0;
}

static long path_normalize_guest(const char *path, char *out)
{
    long n = path_length(path);
    usize at = 0, length = 1;

    if (n < 0)
        return n;
    if (path[0] != '/')
        return -C_EINVAL;
    out[0] = '/';
    out[1] = 0;
    while (at < (usize)n) {
        usize start, size;
        long result;

        while (path[at] == '/')
            ++at;
        start = at;
        while (path[at] && path[at] != '/')
            ++at;
        size = at - start;
        if (!size || (size == 1 && path[start] == '.'))
            continue;
        if (size == 2 && path[start] == '.' && path[start + 1] == '.') {
            path_parent(out, &length);
            continue;
        }
        result = path_component(out, &length, path + start, size);
        if (result < 0)
            return result;
    }
    return 0;
}

static long path_readlink(const char *path, char *out)
{
    long n = c_sys4(C_NR_readlinkat, C_AT_FDCWD, (long)path,
                    (long)out, C_PATH_MAX);

    if (n < 0)
        return n;
    if (n >= C_PATH_MAX)
        return -C_ENAMETOOLONG;
    out[n] = 0;
    return n;
}

void c_proc_fd(int fd, char *proc)
{
    memcpy(proc, "/proc/self/fd/", sizeof("/proc/self/fd/") - 1);
    char digits[20];
    usize length = sizeof("/proc/self/fd/") - 1;
    usize count = 0;
    do {
        digits[count++] = (char)('0' + fd % 10);
        fd /= 10;
    } while (fd);
    while (count)
        proc[length++] = digits[--count];
    proc[length] = 0;
}

static long path_fd(int fd, char *out)
{
    char proc[40];
    if (fd < 0) return -C_EBADF;
    c_proc_fd(fd, proc);
    long result = path_readlink(proc, out);
    if (result < 0)
        return result;
    return out[0] == '/' ? 0 : -C_EACCES;
}

static long path_object(int dirfd, const char *path, int directory, char *out)
{
    long n = path_length(path);
    long fd, result;

    if (n < 0)
        return n;
    long flags = C_O_PATH | C_O_CLOEXEC;
    if (directory) flags |= C_O_DIRECTORY;
    fd = c_sys4(C_NR_openat, dirfd, (long)path, flags, 0);
    if (fd < 0)
        return fd;
    result = path_fd(fd, out);
    c_sys1(C_NR_close, fd);
    return result;
}

static long path_directory(int dirfd, const char *path, char *out)
{
    return path_object(dirfd, path, 1, out);
}

long c_init_root(const char *root)
{
    char real_root[C_PATH_MAX];
    char self[C_PATH_MAX];
    long result = path_readlink("/proc/self/exe", self);
    if (result < 0)
        return result;
    if (self[0] != '/')
        return -C_EACCES;
    memcpy(c_config.self, self, (usize)result + 1);
    if (c_config.root_id) {
        long fd = c_sys4(C_NR_openat, C_AT_FDCWD, (long)root,
                         C_O_PATH | C_O_DIRECTORY | C_O_CLOEXEC, 0);
        if (fd < 0) return fd;
        long cwd = c_sys3(C_NR_fcntl, fd, C_F_DUPFD_CLOEXEC, 3);
        if (cwd >= 0) {
            result = c_resume_root((int)fd, (int)cwd);
            if (result >= 0) return 0;
            c_sys1(C_NR_close, cwd);
        } else result = cwd;
        c_sys1(C_NR_close, fd);
        return result;
    }
    result = path_directory(C_AT_FDCWD, root, real_root);
    if (result >= 0) memcpy(c_config.root, real_root, c_strlen(real_root) + 1);
    return result;
}

long c_add_bind(const char *spec)
{
    char host[C_PATH_MAX];
    char guest[C_PATH_MAX];
    usize split = 0;
    long result;
    int index = c_config.bind_count;

    if (!spec)
        return -C_EFAULT;
    if (index < 0)
        return -C_EINVAL;
    if (index >= C_MAX_BINDS)
        return -C_ENOSPC;
    while (split < C_PATH_MAX && spec[split] && spec[split] != ':')
        ++split;
    if (split == C_PATH_MAX)
        return -C_ENAMETOOLONG;
    if (spec[0] != '/') return -C_EINVAL;
    memcpy(host, spec, split);
    host[split] = 0;
    const char *target = spec[split] && spec[split + 1] ? spec + split + 1 : host;
    for (const char *p = target; *p; ++p)
        if (*p == ':') return -C_EINVAL;
    result = path_normalize_guest(target, guest);
    if (result < 0) return result;
    if (c_config.root_id) {
        long fd = c_sys4(C_NR_openat, C_AT_FDCWD, (long)host, C_O_PATH | C_O_CLOEXEC, 0);
        if (fd < 0) return fd;
        result = c_resume_bind((int)fd, guest);
        if (result < 0) c_sys1(C_NR_close, fd);
        return result;
    }
    result = path_object(C_AT_FDCWD, host, 0, host);
    if (result < 0)
        return result;
    memcpy(c_config.binds[index].host, host, c_strlen(host) + 1);
    memcpy(c_config.binds[index].guest, guest, c_strlen(guest) + 1);
    c_config.bind_count = index + 1;
    return 0;
}

static long anchored_unpath(const char *host, char *guest, usize cap);

long c_unpath(const char *host, char *guest, usize cap)
{
    if (c_config.anchored) return anchored_unpath(host, guest, cap);
    const char *base = "/";
    long n = path_length(host);
    long root_length;
    usize best = 0;
    int found = 0, i;

    if (!guest)
        return -C_EFAULT;
    if (n < 0)
        return n;
    if (host[0] != '/')
        return -C_EACCES;
    if (c_config.bind_count < 0 || c_config.bind_count > C_MAX_BINDS)
        return -C_EINVAL;
    root_length = path_length(c_config.root);
    if (root_length < 0)
        return root_length;
    if (path_prefix(host, (usize)n, c_config.root, (usize)root_length)) {
        best = (usize)root_length;
        found = 1;
    }
    for (i = 0; i < c_config.bind_count; ++i) {
        long length = path_length(c_config.binds[i].host);

        if (length < 0)
            return length;
        if ((usize)length >= best &&
            path_prefix(host, (usize)n, c_config.binds[i].host, (usize)length)) {
            best = (usize)length;
            base = c_config.binds[i].guest;
            found = 1;
        }
    }
    if (!found)
        return -C_EACCES;
    return path_join(base, host + (best == 1 && n > 1 ? 0 : best), guest, cap);
}

long c_guest_path(int dirfd, const char *path, char *guest)
{
    char base[C_PATH_MAX];
    long n = path_length(path);
    long result;

    if (!guest)
        return -C_EFAULT;
    if (n < 0)
        return n;
    if (!n)
        return -C_ENOENT;
    if (path[0] == '/') {
        memmove(guest, path, (usize)n + 1);
        return 0;
    }
    if (c_config.anchored) {
        struct stat st;
        if (dirfd == C_AT_FDCWD) dirfd = c_config.cwd_fd;
        else if (c_private_fd(dirfd)) return -C_EBADF;
        result = c_sys2(C_NR_fstat, dirfd, (long)&st);
        if (result < 0) return result;
        if (!S_ISDIR(st.st_mode)) return -C_ENOTDIR;
        result = c_fd_guest(dirfd, base);
        if (result < 0) return result;
        return path_join(base, path, guest, C_PATH_MAX);
    }
    if (dirfd == C_AT_FDCWD) {
        result = c_sys2(C_NR_getcwd, (long)base, C_PATH_MAX);
        if (result < 0)
            return result;
        if (!result || result > C_PATH_MAX || base[result - 1])
            return -C_EIO;
    } else {
        result = path_directory(dirfd, ".", base);
        if (result < 0)
            return result;
    }
    result = c_unpath(base, base, sizeof(base));
    if (result < 0)
        return result;
    /* The suffix still needs symlink resolution before any '..' is removed. */
    return path_join(base, path, guest, C_PATH_MAX);
}

static long path_follow_link(const char *host, int require_directory,
                             char *guest_target)
{
    long flags = C_O_PATH | C_O_CLOEXEC;
    char host_target[C_PATH_MAX];

    if (require_directory)
        flags |= C_O_DIRECTORY;
    long fd = c_sys4(C_NR_openat, C_AT_FDCWD, (long)host, flags, 0);
    if (fd < 0)
        return fd;
    long result = path_fd(fd, host_target);
    c_sys1(C_NR_close, fd);
    if (result < 0)
        return result;
    return c_unpath(host_target, guest_target, C_PATH_MAX);
}

static long path_host(const char *guest, char *host)
{
    const char *base = c_config.root;
    usize best = 1;
    long n = path_length(guest);
    int i;

    if (n < 0)
        return n;
    if (c_config.root[0] != '/' || guest[0] != '/')
        return -C_EINVAL;
    if (c_config.bind_count < 0 || c_config.bind_count > C_MAX_BINDS)
        return -C_EINVAL;
    for (i = 0; i < c_config.bind_count; ++i) {
        long length = path_length(c_config.binds[i].guest);

        if (length < 0)
            return length;
        if ((usize)length >= best &&
            path_prefix(guest, (usize)n, c_config.binds[i].guest, (usize)length)) {
            best = (usize)length;
            base = c_config.binds[i].host;
        }
    }
    return path_join(base, guest + best, host, C_PATH_MAX);
}

static long path_trailing_slash(char *host)
{
    usize n = c_strlen(host);

    if (host[n - 1] != '/') {
        if (n + 1 >= C_PATH_MAX)
            return -C_ENAMETOOLONG;
        host[n++] = '/';
        host[n] = 0;
    }
    return 0;
}

long c_path(int dirfd, const char *path, char *host, int follow_final)
{
    char pending[C_PATH_MAX];
    char resolved[C_PATH_MAX];
    union {
        struct stat st;
        char target[C_PATH_MAX];
    } probe;
    usize at = 0, length = 1;
    int links = 0;
    long result;

    if (!host)
        return -C_EFAULT;
    if (c_config.root_id) {
        struct c_location loc;
        result = c_lookup(dirfd, path, follow_final, &loc);
        if (result < 0) return result;
        char parent[C_PATH_MAX];
        result = path_fd(loc.fd >= 0 ? loc.fd : loc.parent, parent);
        if (result >= 0) result = path_join(parent, loc.fd >= 0 ? "" : loc.name, host, C_PATH_MAX);
        c_put(&loc);
        return result;
    }
    result = c_guest_path(dirfd, path, pending);
    if (result < 0)
        return result;
    resolved[0] = '/';
    resolved[1] = 0;
    for (;;) {
        usize start, size, end;
        int more;

        while (pending[at] == '/')
            ++at;
        if (!pending[at])
            break;
        start = at;
        while (pending[at] && pending[at] != '/')
            ++at;
        end = at;
        size = end - start;
        if (size == 1 && pending[start] == '.')
            continue;
        if (size == 2 && pending[start] == '.' && pending[start + 1] == '.') {
            path_parent(resolved, &length);
            continue;
        }
        result = path_component(resolved, &length, pending + start, size);
        if (result < 0)
            return result;
        result = path_host(resolved, host);
        if (result < 0)
            return result;
        more = pending[end] != 0;
        if (!more && !follow_final)
            return 0;
        result = c_sys4(C_NR_newfstatat, C_AT_FDCWD, (long)host,
                        (long)&probe.st, C_AT_SYMLINK_NOFOLLOW);
        if (!result) {
            if (!S_ISLNK(probe.st.st_mode)) {
                if (more && !S_ISDIR(probe.st.st_mode))
                    return -C_ENOTDIR;
                continue;
            }
            result = path_readlink(host, probe.target);
            if (result == -C_EACCES) {
                result = path_follow_link(host, pending[end] != 0, probe.target);
                if (result < 0)
                    return result;
                result = path_length(probe.target);
                if (result < 0)
                    return result;
            }
        } else if (result != -C_ENOENT) {
            return result;
        }
        if (result >= 0) {
            usize tail = c_strlen(pending + end);

            if (++links > 40)
                return -C_ELOOP;
            if (!result)
                return -C_ENOENT;
            if ((usize)result + tail >= C_PATH_MAX)
                return -C_ENAMETOOLONG;
            /* Keep the unresolved suffix, including slashes, behind the target. */
            memmove(pending + result, pending + end, tail + 1);
            memcpy(pending, probe.target, (usize)result);
            if (probe.target[0] == '/') {
                length = 1;
                resolved[1] = 0;
            } else {
                path_parent(resolved, &length);
            }
            at = 0;
            continue;
        }
        if (result == -C_ENOENT) {
            usize next = end;

            while (pending[next] == '/')
                ++next;
            if (pending[next])
                return result;
            return more ? path_trailing_slash(host) : 0;
        }
        if (result != -C_EINVAL)
            return result;
        if (more) {
            /* The observed symlink stopped being a link before readlinkat. */
            long fd = c_sys4(C_NR_openat, C_AT_FDCWD, (long)host,
                             C_O_PATH | C_O_DIRECTORY | C_O_CLOEXEC | C_O_NOFOLLOW, 0);

            if (fd < 0)
                return fd;
            c_sys1(C_NR_close, fd);
        }
    }
    result = path_host(resolved, host);
    if (result < 0)
        return result;
    return at && pending[at - 1] == '/' ? path_trailing_slash(host) : 0;
}

static long pin(int fd)
{
    return c_sys3(C_NR_fcntl, fd, C_F_DUPFD_CLOEXEC, 3);
}

static int mount_at(const char *guest)
{
    for (int i = c_config.bind_count; i-- > 0;)
        if (!c_strcmp(guest, c_config.binds[i].guest)) return c_config.binds[i].fd;
    return !c_strcmp(guest, "/") ? c_config.root_fd : -1;
}

int c_private_fd(int fd)
{
    if (!c_config.root_id || !c_config.anchored || fd < 0) return 0;
    if (fd == c_config.root_fd || fd == c_config.cwd_fd) return 1;
    for (int i = 0; i < c_config.bind_count; ++i)
        if (c_config.binds[i].fd == fd) return 1;
    return 0;
}

static long node_of(int fd, struct c_node *node)
{
    struct stat st;
    long r = c_sys2(C_NR_fstat, fd, (long)&st);
    if (r >= 0) { node->dev = st.st_dev; node->ino = st.st_ino; }
    return r;
}

static long change_mode(int fd, unsigned mode)
{
    char proc[40];
    c_proc_fd(fd, proc);
    long r;
    do r = c_sys3(C_NR_fchmodat, C_AT_FDCWD, (long)proc, mode); while (r == -C_EINTR);
    return r;
}

/* A dup would share the same flock owner. Open the pinned root anew so
   concurrent retries cannot save each other's temporary mode. */
int c_mode_begin(struct c_mode_guard *g, int fd, const char *guest, unsigned need)
{
    if (!need || !c_config.root_id || !c_config.anchored || c_config.guest_euid ||
        c_config.guest_fsuid || fd < 0) return 0;
    for (int i = 0; i < c_config.bind_count; ++i)
        if (c_prefix(guest, c_config.binds[i].guest)) return 0;
    long lock = c_sys4(C_NR_openat, c_config.root_fd, (long)".", C_O_DIRECTORY | C_O_CLOEXEC, 0);
    if (lock < 0) return 0;
    struct stat st;
    if (c_sys2(C_NR_flock, lock, C_LOCK_EX_NB) < 0 ||
        c_sys2(C_NR_fstat, fd, (long)&st) < 0 || st.st_uid != c_config.host_euid ||
        st.st_dev != c_config.root_node.dev || (st.st_mode & 06000) ||
        (!S_ISDIR(st.st_mode) && (!S_ISREG(st.st_mode) || st.st_nlink != 1 ||
          ((need & C_ELEV_SEARCH) && !(st.st_mode & 0111))))) goto refused;
    g->fd = fd;
    g->lock = (int)lock;
    g->node = (struct c_node){st.st_dev, st.st_ino};
    g->saved = st.st_mode & 07777;
    g->temporary = g->saved | need;
    if (g->temporary == g->saved) goto refused;
    u64 blocked = ~0UL;
    if (c_sys4(C_NR_rt_sigprocmask, 0, (long)&blocked, (long)&g->signals, 8) < 0) goto refused;
    if (change_mode(fd, g->temporary) == 0) return 1;
    if (c_sys4(C_NR_rt_sigprocmask, 2, (long)&g->signals, 0, 8) < 0)
        c_fail("cannot restore DAC signal mask", -C_EIO);
refused:
    c_sys1(C_NR_close, lock);
    return 0;
}

long c_mode_end(struct c_mode_guard *g)
{
    struct stat st;
    long r = c_sys2(C_NR_fstat, g->fd, (long)&st);
    if (r < 0 || st.st_dev != g->node.dev || st.st_ino != g->node.ino ||
        (st.st_mode & 07777) != g->temporary || change_mode(g->fd, g->saved) < 0)
        r = -C_EIO;
    c_sys1(C_NR_close, g->lock);
    if (c_sys4(C_NR_rt_sigprocmask, 2, (long)&g->signals, 0, 8) < 0)
        c_fail("cannot restore DAC signal mask", -C_EIO);
    return r;
}

long c_pin_anchor(int fd, int cloexec)
{
    const struct c_node *expected = 0;
    if (fd == c_config.root_fd) expected = &c_config.root_node;
    else if (fd == c_config.cwd_fd) expected = &c_config.cwd_node;
    else for (int i = 0; i < c_config.bind_count; ++i)
        if (fd == c_config.binds[i].fd) { expected = &c_config.binds[i].node; break; }
    if (!expected) return -C_EBADF;
    long copy = c_sys3(C_NR_fcntl, fd, cloexec ? C_F_DUPFD_CLOEXEC : C_F_DUPFD, 3);
    if (copy < 0) return copy;
    struct c_node actual;
    long r = node_of((int)copy, &actual);
    if (r < 0 || actual.dev != expected->dev || actual.ino != expected->ino) {
        c_sys1(C_NR_close, copy);
        return r < 0 ? r : -C_EACCES;
    }
    return copy;
}

static long permanent(int fd)
{
    long r = c_sys3(C_NR_fcntl, fd, C_F_DUPFD_CLOEXEC, 128);
    return r == -C_EINVAL || r == -C_EMFILE ? pin(fd) : r;
}

static long anchor_check(int fd, int directory)
{
    struct stat st;
    long flags = c_sys3(C_NR_fcntl, fd, C_F_GETFL, 0);
    if (flags < 0) return flags;
    if (!(flags & C_O_PATH)) return -C_EINVAL;
    long r = c_sys2(C_NR_fstat, fd, (long)&st);
    if (r < 0) return r;
    if (directory && !S_ISDIR(st.st_mode)) return -C_ENOTDIR;
    if (S_ISLNK(st.st_mode)) return -C_ELOOP;
    return c_sys3(C_NR_fcntl, fd, C_F_SETFD, 1);
}

long c_resume_root(int root, int cwd)
{
    if (root == cwd) return -C_EINVAL;
    long r = c_mutable_state();
    if (r >= 0) r = anchor_check(root, 1);
    if (r >= 0) r = anchor_check(cwd, 1);
    if (r >= 0) r = path_fd(root, c_config.root);
    if (r >= 0) r = path_readlink("/proc/self/exe", c_config.self);
    if (r < 0) return r;
    long a = permanent(root);
    if (a < 0) return a;
    long b = permanent(cwd);
    if (b < 0) { c_sys1(C_NR_close, a); return b; }
    r = node_of((int)a, &c_config.root_node);
    if (r >= 0) r = node_of((int)b, &c_config.cwd_node);
    if (r < 0) { c_sys1(C_NR_close, a); c_sys1(C_NR_close, b); return r; }
    c_sys1(C_NR_close, root); c_sys1(C_NR_close, cwd);
    c_config.root_fd = (int)a;
    c_config.cwd_fd = (int)b;
    c_config.anchored = 1;
    return 0;
}

long c_resume_bind(int fd, const char *guest)
{
    if (!c_config.anchored || c_private_fd(fd)) return -C_EINVAL;
    if (c_config.bind_count >= C_MAX_BINDS) return -C_ENOSPC;
    struct c_bind *b = &c_config.binds[c_config.bind_count];
    long r = path_normalize_guest(guest, b->guest);
    if (r >= 0) r = anchor_check(fd, !c_strcmp(b->guest, "/"));
    if (r >= 0) r = path_fd(fd, b->host);
    if (r < 0) return r;
    long held = permanent(fd);
    if (held < 0) return held;
    r = node_of((int)held, &b->node);
    if (r < 0) { c_sys1(C_NR_close, held); return r; }
    c_sys1(C_NR_close, fd); b->fd = (int)held;
    ++c_config.bind_count;
    return 0;
}

static long anchored_unpath(const char *host, char *guest, usize cap)
{
    long n = path_length(host);
    if (n < 0) return n;
    if (!n || host[0] != '/') return -C_EACCES;
    char base[C_PATH_MAX], candidate[C_PATH_MAX], match[C_PATH_MAX];
    usize best = 0;
    for (int i = -1; i < c_config.bind_count; ++i) {
        int fd = i < 0 ? c_config.root_fd : c_config.binds[i].fd;
        const char *at = i < 0 ? "/" : c_config.binds[i].guest;
        long r = path_fd(fd, base);
        if (r < 0) return r;
        usize k = c_strlen(base);
        if (k < best || !path_prefix(host, (usize)n, base, k)) continue;
        r = path_join(at, host + (k == 1 ? 0 : k), candidate, sizeof(candidate));
        if (r < 0) return r;
        int visible = c_config.root_fd;
        usize depth = 0;
        for (int j = 0; j < c_config.bind_count; ++j) {
            struct c_bind *b = &c_config.binds[j];
            usize d = c_strlen(b->guest);
            if (d >= depth && c_prefix(candidate, b->guest)) { visible = b->fd; depth = d; }
        }
        if (visible != fd) continue;
        memcpy(match, candidate, c_strlen(candidate) + 1);
        best = k;
    }
    if (!best) return -C_EACCES;
    long r = c_copy(guest, cap, match);
    return r < 0 ? r : 0;
}

long c_proc_number(const char *path)
{
    static const char *const prefixes[] = {"/proc/self/fd/", "/proc/thread-self/fd/", "/dev/fd/"};
    if (!path) return -1;
    for (usize i = 0; i < sizeof(prefixes)/sizeof(prefixes[0]); ++i) {
        const char *p = path, *q = prefixes[i];
        while (*q && *p == *q) { ++p; ++q; }
        if (*q || !*p) continue;
        unsigned fd = 0;
        for (; *p; ++p) {
            unsigned d = (unsigned)(*p - '0');
            if (d > 9 || fd > (0x7fffffffU - d) / 10) return -1;
            fd = fd * 10 + d;
        }
        return fd;
    }
    return -1;
}

int c_memfd(int fd)
{
    struct stat st;
    if (fd < 0 || c_private_fd(fd) || c_sys2(C_NR_fstat, fd, (long)&st) < 0 ||
        !S_ISREG(st.st_mode) || st.st_nlink) return 0;
    return c_sys3(C_NR_fcntl, fd, C_F_GET_SEALS, 0) >= 0;
}

void c_put(struct c_location *loc)
{
    if (loc->fd >= 0) c_sys1(C_NR_close, loc->fd);
    if (loc->parent >= 0) c_sys1(C_NR_close, loc->parent);
    loc->fd = loc->parent = -1;
}

long c_location_path(const struct c_location *loc, char *host)
{
    if (loc->fd < 0) return -C_ENOENT;
    c_proc_fd(loc->fd, host);
    return 0;
}

static int same_node(int fd, const char *name)
{
    struct stat a, b;
    return !c_sys2(C_NR_fstat, fd, (long)&a) &&
           !c_sys4(C_NR_newfstatat, C_AT_FDCWD, (long)name, (long)&b, C_AT_SYMLINK_NOFOLLOW) &&
           a.st_dev == b.st_dev && a.st_ino == b.st_ino;
}

static int self_fd_entry(int parent, const char *name)
{
    return parent >= 0 && *name >= '0' && *name <= '9' &&
           (same_node(parent, "/proc/self/fd") || same_node(parent, "/proc/thread-self/fd"));
}

static long read_proc_entry(const char *name, char *target, int following)
{
    char proc[sizeof("/proc/self/fd/") + 10] = "/proc/self/fd/";
    usize prefix = sizeof("/proc/self/fd/") - 1;
    if (c_copy(proc + prefix, sizeof(proc) - prefix, name) < 0) return -C_ENOENT;
    long number = c_proc_number(proc);
    if (number < 0 || c_private_fd((int)number)) return -C_EACCES;
    long ref = pin((int)number);
    if (ref < 0) return ref == -C_EBADF ? -C_ENOENT : ref;
    char actual[C_PATH_MAX], pinned[40]; c_proc_fd((int)ref, pinned);
    long r = path_readlink(pinned, actual);
    if (r >= 0 && actual[0] == '/' && !c_memfd((int)ref)) r = c_fd_guest((int)ref, target);
    else if (r >= 0 && !following) r = c_copy(target, C_PATH_MAX, actual);
    else if (r >= 0) r = -C_ENOTSUP;
    c_sys1(C_NR_close, ref);
    return r < 0 ? r : (long)c_strlen(target);
}

static long read_pinned_link(int fd, int parent, const char *name, char *target, int following)
{
    if (self_fd_entry(parent, name)) return read_proc_entry(name, target, following);
    struct statfs fs;
    long r = c_sys2(C_NR_fstatfs, fd, (long)&fs);
    if (r < 0) return r;
    if (fs.f_type == 0x9fa0) {
        if ((!*name || !c_strcmp(name, "cwd")) &&
            (same_node(fd, "/proc/self/cwd") || same_node(fd, "/proc/thread-self/cwd"))) {
            r = c_fd_guest(c_config.cwd_fd, target);
            return r < 0 ? r : (long)c_strlen(target);
        }
        if ((!*name || !c_strcmp(name, "root")) &&
            (same_node(fd, "/proc/self/root") || same_node(fd, "/proc/thread-self/root")))
            return c_copy(target, C_PATH_MAX, "/");
        if ((!*name || !c_strcmp(name, "exe")) &&
            (same_node(fd, "/proc/self/exe") || same_node(fd, "/proc/thread-self/exe")))
            return c_config.proc_exe[0] ? c_copy(target, C_PATH_MAX, c_config.proc_exe) : -C_EACCES;
    }
    r = c_sys4(C_NR_readlinkat, fd, (long)"", (long)target, C_PATH_MAX);
    if (r >= C_PATH_MAX) return -C_ENAMETOOLONG;
    if (r >= 0) {
        target[r] = 0;
        if (fs.f_type != 0x9fa0 || target[0] != '/') return r;
        char actual[C_PATH_MAX];
        memcpy(actual, target, (usize)r + 1);
        r = anchored_unpath(actual, target, C_PATH_MAX);
    } else if (following && r == -C_EACCES && parent >= 0) {
        /* Some Android policies permit opening a link but not reading its contents.
           Its host target is only a hint; walk the visible guest namespace again. */
        long followed = c_sys4(C_NR_openat, parent, (long)name, C_O_PATH | C_O_CLOEXEC, 0);
        if (followed < 0) return followed;
        char actual[C_PATH_MAX];
        r = path_fd((int)followed, actual);
        c_sys1(C_NR_close, followed);
        if (r >= 0) r = anchored_unpath(actual, target, C_PATH_MAX);
    }
    return r < 0 ? r : (long)c_strlen(target);
}

long c_read_location(const struct c_location *loc, char *value)
{
    if (loc->proc_link) return read_proc_entry(loc->name, value, 0);
    return loc->fd < 0 ? -C_ENOENT : read_pinned_link(loc->fd, loc->parent, loc->name, value, 0);
}

static long walk(char *pending, int follow, struct c_location *loc)
{
    int stack[C_PATH_MAX/2 + 1], depth = 0, links = 0;
    usize pos = 0, length = 1;
    loc->guest[0] = '/'; loc->guest[1] = 0;
    long r = c_pin_anchor(mount_at("/"), 1);
    if (r < 0) return r;
    stack[0] = (int)r;
    for (;;) {
        while (pending[pos] == '/') ++pos;
        if (!pending[pos]) {
            loc->mount = 1;
            loc->fd = stack[depth--];
            loc->mode = S_IFDIR;
            r = 0;
            break;
        }
        usize begin = pos;
        while (pending[pos] && pending[pos] != '/') ++pos;
        usize n = pos - begin, next = pos;
        while (pending[next] == '/') ++next;
        int last = !pending[next], slash = pending[pos] == '/';
        if (n == 1 && pending[begin] == '.') continue;
        if (n == 2 && !memcmp(pending + begin, "..", 2)) {
            if (depth) { c_sys1(C_NR_close, stack[depth--]); path_parent(loc->guest, &length); }
            continue;
        }
        if (n >= sizeof(loc->name)) { r = -C_ENAMETOOLONG; break; }
        memcpy(loc->name, pending + begin, n); loc->name[n] = 0;
        r = path_component(loc->guest, &length, loc->name, n);
        if (r < 0) break;
        int m = mount_at(loc->guest);
        long child = m >= 0 ? c_pin_anchor(m, 1) : c_sys4(C_NR_openat, stack[depth], (long)loc->name,
                                               C_O_PATH | C_O_NOFOLLOW | C_O_CLOEXEC, 0);
        struct c_mode_guard guard;
        int search = child == -C_EACCES && m < 0 &&
                     c_mode_begin(&guard, stack[depth], loc->guest, C_ELEV_SEARCH);
        if (search) child = c_sys4(C_NR_openat, stack[depth], (long)loc->name,
                                   C_O_PATH | C_O_NOFOLLOW | C_O_CLOEXEC, 0);
        struct stat st, named;
        r = child < 0 ? child : c_sys2(C_NR_fstat, child, (long)&st);
        int following = !last || follow > 0 || (slash && follow != -1);
        int proc_entry = r >= 0 && m < 0 && self_fd_entry(stack[depth], loc->name);
        if (r >= 0 && m < 0) {
            r = c_sys4(C_NR_newfstatat, stack[depth], (long)loc->name, (long)&named, C_AT_SYMLINK_NOFOLLOW);
            if (r >= 0 && (named.st_dev != st.st_dev || named.st_ino != st.st_ino ||
                            (named.st_mode & S_IFMT) != (st.st_mode & S_IFMT)) &&
                !(proc_entry && (following || follow == C_LOOK_READLINK))) r = -C_EACCES;
        }
        if (search && c_mode_end(&guard) < 0) r = -C_EIO;
        if (r < 0) {
            if (child >= 0) c_sys1(C_NR_close, child);
            if (r == -C_ENOENT && child == -C_ENOENT && last) {
                loc->parent = stack[depth--]; loc->trailing = slash; r = 0;
            }
            break;
        }
        if (proc_entry) {
            if (following) st.st_mode = S_IFLNK;
            else if (follow == C_LOOK_READLINK) {
                c_sys1(C_NR_close, child); loc->proc_link = 1; r = 0; break;
            } else if (!S_ISLNK(st.st_mode)) { c_sys1(C_NR_close, child); r = -C_EACCES; break; }
        }
        if (S_ISLNK(st.st_mode) && following) {
            char target[C_PATH_MAX];
            r = ++links > 40 ? -C_ELOOP : read_pinned_link((int)child, stack[depth], loc->name, target, 1);
            c_sys1(C_NR_close, child);
            if (r < 0) break;
            if (!r) { r = -C_ENOENT; break; }
            usize tail = c_strlen(pending + pos);
            if ((usize)r + tail >= C_PATH_MAX) { r = -C_ENAMETOOLONG; break; }
            memmove(pending + r, pending + pos, tail + 1);
            memcpy(pending, target, (usize)r);
            if (target[0] == '/') {
                while (depth) c_sys1(C_NR_close, stack[depth--]);
                length = 1; loc->guest[1] = 0;
            } else path_parent(loc->guest, &length);
            pos = 0;
            continue;
        }
        if (slash && !S_ISDIR(st.st_mode)) { c_sys1(C_NR_close, child); r = -C_ENOTDIR; break; }
        if (last) {
            loc->fd = (int)child; loc->parent = stack[depth--]; loc->mount = m >= 0;
            loc->mode = st.st_mode; loc->trailing = slash; r = 0; break;
        }
        if ((usize)depth + 1 >= sizeof(stack)/sizeof(stack[0])) {
            c_sys1(C_NR_close, child); r = -C_ENAMETOOLONG; break;
        }
        stack[++depth] = (int)child;
    }
    while (depth >= 0) c_sys1(C_NR_close, stack[depth--]);
    return r;
}

long c_lookup(int dirfd, const char *path, int follow, struct c_location *loc)
{
    char pending[C_PATH_MAX];
    loc->fd = loc->parent = -1; loc->mount = loc->trailing = loc->proc_link = loc->mode = 0;
    if (!c_config.anchored) return -C_EACCES;
    long r = c_guest_path(dirfd, path, pending);
    if (r < 0) return r;
    long n = c_proc_number(pending);
    if (n >= 0 && c_private_fd((int)n)) return -C_EBADF;
    if (follow > 0 && n >= 0) {
        struct stat st;
        long ref = pin((int)n);
        int memfd = ref >= 0 && c_memfd((int)ref);
        long mapped = ref < 0 ? ref : c_sys2(C_NR_fstat, ref, (long)&st);
        if (mapped >= 0 && S_ISREG(st.st_mode))
            mapped = memfd ? 0 : c_fd_guest((int)ref, loc->guest);
        if (mapped >= 0 && S_ISREG(st.st_mode)) {
            if (!memfd && st.st_nlink) {
                char proc[40]; c_proc_fd((int)ref, proc);
                r = c_sys4(C_NR_openat, C_AT_FDCWD, (long)proc, C_O_PATH | C_O_CLOEXEC, 0);
                c_sys1(C_NR_close, ref);
                if (r < 0) return r;
                long flags = c_sys3(C_NR_fcntl, r, C_F_GETFL, 0);
                if (flags < 0 || !(flags & C_O_PATH)) {
                    c_sys1(C_NR_close, r);
                    return flags < 0 ? flags : -C_ENOTSUP;
                }
                ref = r;
            }
            loc->fd = (int)ref; loc->mount = 1; loc->mode = S_IFREG;
            c_proc_fd((int)n, loc->guest);
            return 0;
        }
        if (ref >= 0) c_sys1(C_NR_close, ref);
    }
    return walk(pending, follow, loc);
}

long c_fd_guest(int fd, char *guest)
{
    struct stat a, b;
    char host[C_PATH_MAX];
    long r = c_sys2(C_NR_fstat, fd, (long)&a);
    if (r >= 0) r = path_fd(fd, host);
    if (r >= 0) r = c_unpath(host, guest, C_PATH_MAX);
    if (r < 0 || !c_config.anchored) return r;
    /* O_TMPFILE exposes only its parent path through procfd; resolve it in the pinned guest tree. */
    if (S_ISREG(a.st_mode) && !a.st_nlink) {
        char parent[C_PATH_MAX];
        usize n = c_strlen(guest), end = n;
        while (end > 1 && guest[end - 1] != '/') --end;
        usize size = end == 1 ? 1 : end - 1;
        if (!size || size >= sizeof(parent)) return -C_ENAMETOOLONG;
        memcpy(parent, guest, size);
        parent[size] = 0;
        struct c_location directory = {.fd = -1, .parent = -1};
        r = c_lookup(C_AT_FDCWD, parent, 1, &directory);
        if (r >= 0 && (directory.fd < 0 || !S_ISDIR(directory.mode))) r = -C_ENOTDIR;
        c_put(&directory);
        return r;
    }
    struct c_location loc = {.fd = -1, .parent = -1};
    r = c_lookup(C_AT_FDCWD, guest, 0, &loc);
    if (r < 0) return r;
    r = loc.fd < 0 ? -C_ENOENT : c_sys2(C_NR_fstat, loc.fd, (long)&b);
    if (r >= 0 && (a.st_dev != b.st_dev || a.st_ino != b.st_ino)) r = -C_EACCES;
    c_put(&loc);
    return r;
}

long c_set_cwd(int dirfd, const char *path)
{
    struct c_location loc;
    long r = c_mutable_state();
    if (r < 0) return r;
    r = c_lookup(dirfd, path, 1, &loc);
    if (r < 0) return r;
    if (loc.fd < 0) r = -C_ENOENT;
    else if (!S_ISDIR(loc.mode)) r = -C_ENOTDIR;
    else {
        r = c_sys3(C_NR_faccessat, loc.fd, (long)".", 1);
        if (r >= 0) r = permanent(loc.fd);
        if (r >= 0) {
            int fd = (int)r;
            r = node_of(fd, &c_config.cwd_node);
            if (r >= 0) { c_sys1(C_NR_close, c_config.cwd_fd); c_config.cwd_fd = fd; }
            else c_sys1(C_NR_close, fd);
        }
    }
    c_put(&loc);
    return r;
}

long c_jail(const char *path)
{
    struct c_location loc;
    long r = c_mutable_state();
    if (r < 0) return r;
    r = c_lookup(C_AT_FDCWD, path, 1, &loc);
    if (r < 0) return r;
    if (loc.fd < 0) r = -C_ENOENT;
    else if (!S_ISDIR(loc.mode)) r = -C_ENOTDIR;
    else r = c_sys3(C_NR_faccessat, loc.fd, (long)".", 1);
    char label[C_PATH_MAX];
    if (r >= 0) r = path_join(c_config.root_chrooted ? c_config.chroot_guest : "/",
                              loc.guest, label, sizeof(label));
    struct c_node node;
    if (r >= 0) r = node_of(loc.fd, &node);
    if (r >= 0) r = permanent(loc.fd);
    if (r < 0) { c_put(&loc); return r; }
    int new_root = (int)r;
    r = permanent(new_root);
    if (r < 0) { c_sys1(C_NR_close, new_root); c_put(&loc); return r; }
    int cwd_default = (int)r, count = 0;
    usize k = c_strlen(loc.guest);
    for (int i = 0; i < c_config.bind_count; ++i) {
        struct c_bind *b = &c_config.binds[i];
        if (!c_prefix(b->guest, loc.guest) || !c_strcmp(b->guest, loc.guest)) {
            c_sys1(C_NR_close, b->fd);
            continue;
        }
        if (k > 1) memmove(b->guest, b->guest + k, c_strlen(b->guest + k) + 1);
        if (i != count) c_config.binds[count] = *b;
        ++count;
    }
    c_config.bind_count = count;
    if (k > 1 && c_config.proc_exe[0]) {
        if (c_prefix(c_config.proc_exe, loc.guest))
            memmove(c_config.proc_exe, c_config.proc_exe + k, c_strlen(c_config.proc_exe + k) + 1);
        else c_config.proc_exe[0] = 0;
    }
    c_sys1(C_NR_close, c_config.root_fd); c_config.root_fd = new_root; c_config.root_node = node;
    c_config.root_chrooted = 1;
    c_copy(c_config.chroot_guest, sizeof(c_config.chroot_guest), label);
    if (c_fd_guest(c_config.cwd_fd, label) < 0) {
        c_sys1(C_NR_close, c_config.cwd_fd); c_config.cwd_fd = cwd_default; c_config.cwd_node = node;
    } else c_sys1(C_NR_close, cwd_default);
    c_put(&loc);
    return 0;
}
