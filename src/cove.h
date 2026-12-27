#ifndef COVE_H
#define COVE_H

#if !defined(__aarch64__)
#error "cove-linux currently supports Linux AArch64 only"
#endif

typedef unsigned long usize;
typedef unsigned long u64;
typedef signed long i64;
typedef unsigned int u32;
typedef unsigned short u16;
typedef unsigned char u8;

#define C_PATH_MAX 4096
#define C_MAX_BINDS 8
#define C_MAX_ARGS 2048
#define C_MAX_GROUPS 65536
#define C_NR_flock 32
#define C_LOCK_EX_NB 6
#define C_ELEV_SEARCH 0100
#define C_ELEV_WRITE 0200
#define C_ELEV_READ 0400
#define C_F_DUPFD 0
#define C_F_GETFD 1
#define C_F_SETFD 2
#define C_F_GETFL 3
#define C_F_DUPFD_CLOEXEC 1030
#define C_F_GET_SEALS 1034
#define C_AT_FDCWD (-100)
#define C_AT_SYMLINK_NOFOLLOW 0x100
#define C_AT_EMPTY_PATH 0x1000
#define C_O_RDONLY 0
#define C_O_WRONLY 1
#define C_O_RDWR 2
#define C_O_CREAT 0100
#define C_O_EXCL 0200
#define C_O_TRUNC 01000
#define C_O_DIRECTORY 040000
#define C_O_NOFOLLOW 0100000
#define C_O_CLOEXEC 02000000
#define C_O_PATH 010000000
#define C_PROT_READ 1
#define C_PROT_WRITE 2
#define C_PROT_EXEC 4
#define C_MAP_PRIVATE 2
#define C_MAP_FIXED 0x10
#define C_MAP_ANONYMOUS 0x20
#define C_MAP_FIXED_NOREPLACE 0x100000
#define C_EPERM 1
#define C_ENOENT 2
#define C_EINTR 4
#define C_EIO 5
#define C_E2BIG 7
#define C_ENOEXEC 8
#define C_EBADF 9
#define C_ENOMEM 12
#define C_EACCES 13
#define C_EFAULT 14
#define C_EBUSY 16
#define C_EEXIST 17
#define C_ENOTDIR 20
#define C_EINVAL 22
#define C_EMFILE 24
#define C_ENOSPC 28
#define C_EROFS 30
#define C_ERANGE 34
#define C_ENAMETOOLONG 36
#define C_ENOSYS 38
#define C_ELOOP 40
#define C_ENOTSUP 95

#define C_NR_setxattr 5
#define C_NR_lsetxattr 6
#define C_NR_getxattr 8
#define C_NR_lgetxattr 9
#define C_NR_listxattr 11
#define C_NR_llistxattr 12
#define C_NR_removexattr 14
#define C_NR_lremovexattr 15
#define C_NR_getcwd 17
#define C_NR_dup 23
#define C_NR_dup3 24
#define C_NR_fcntl 25
#define C_NR_inotify_add_watch 27
#define C_NR_ioctl 29
#define C_NR_mknodat 33
#define C_NR_mkdirat 34
#define C_NR_unlinkat 35
#define C_NR_symlinkat 36
#define C_NR_linkat 37
#define C_NR_renameat 38
#define C_NR_umount2 39
#define C_NR_mount 40
#define C_NR_pivot_root 41
#define C_NR_statfs 43
#define C_NR_fstatfs 44
#define C_NR_truncate 45
#define C_NR_faccessat 48
#define C_NR_chdir 49
#define C_NR_fchmod 52
#define C_NR_fchdir 50
#define C_NR_chroot 51
#define C_NR_fchmodat 53
#define C_NR_fchownat 54
#define C_NR_fchown 55
#define C_NR_openat 56
#define C_NR_close 57
#define C_NR_pipe2 59
#define C_NR_getdents64 61
#define C_NR_lseek 62
#define C_NR_read 63
#define C_NR_write 64
#define C_NR_pread64 67
#define C_NR_readlinkat 78
#define C_NR_newfstatat 79
#define C_NR_fstat 80
#define C_NR_utimensat 88
#define C_NR_capset 91
#define C_NR_exit 93
#define C_NR_unshare 97
#define C_NR_exit_group 94
#define C_NR_setresuid 147
#define C_NR_set_tid_address 96
#define C_NR_futex 98
#define C_NR_set_robust_list 99
#define C_NR_getresuid 148
#define C_NR_setgroups 159
#define C_NR_getgroups 158
#define C_NR_setresgid 149
#define C_NR_getresgid 150
#define C_NR_setfsuid 151
#define C_NR_setfsgid 152
#define C_NR_clock_gettime 113
#define C_NR_sched_getscheduler 120
#define C_NR_sched_getparam 121
#define C_NR_sched_setaffinity 122
#define C_NR_sched_getaffinity 123
#define C_NR_sched_yield 124
#define C_NR_tgkill 131
#define C_NR_setregid 143
#define C_NR_setreuid 145
#define C_NR_sigaltstack 132
#define C_NR_rt_sigaction 134
#define C_NR_rt_sigprocmask 135
#define C_NR_rt_sigreturn 139
#define C_NR_prctl 167
#define C_NR_getpid 172
#define C_NR_getuid 174
#define C_NR_geteuid 175
#define C_NR_getgid 176
#define C_NR_getegid 177
#define C_NR_gettid 178
#define C_NR_setgid 144
#define C_NR_setuid 146
#define C_NR_brk 214
#define C_NR_munmap 215
#define C_NR_clone 220
#define C_NR_execve 221
#define C_NR_mmap 222
#define C_NR_mprotect 226
#define C_NR_madvise 233
#define C_NR_wait4 260
#define C_NR_waitid 95
#define C_NR_kill 129
#define C_NR_rt_sigtimedwait 137
#define C_NR_setpgid 154
#define C_NR_name_to_handle_at 264
#define C_NR_open_by_handle_at 265
#define C_NR_setns 268
#define C_NR_renameat2 276
#define C_NR_seccomp 277
#define C_NR_getrandom 278
#define C_NR_execveat 281
#define C_NR_statx 291
#define C_NR_clone3 435
#define C_NR_close_range 436
#define C_NR_openat2 437
#define C_NR_faccessat2 439
#define C_NR_fchmodat2 452

struct c_node { u64 dev, ino; };

struct c_bind {
    char host[C_PATH_MAX];
    char guest[C_PATH_MAX];
    int fd;
    struct c_node node;
};

struct c_config {
    char root[C_PATH_MAX];
    char self[C_PATH_MAX];
    char executable[C_PATH_MAX];
    char proc_exe[C_PATH_MAX];
    struct c_bind binds[C_MAX_BINDS];
    usize page_size;
    u32 host_uid, host_euid, host_suid;
    u32 host_gid, host_egid, host_sgid;
    u32 guest_uid, guest_euid, guest_suid;
    u32 guest_gid, guest_egid, guest_sgid;
    int bind_count;
    int inherited_filter;
    int root_id;
    u32 guest_fsuid, guest_fsgid;
    int group_count;
    int anchored, root_fd, cwd_fd;
    struct c_node root_node, cwd_node;
    int root_chrooted;
    char chroot_guest[C_PATH_MAX];
};
extern struct c_config c_config;
extern u32 c_groups[C_MAX_GROUPS];

long c_syscall(long nr, long a0, long a1, long a2, long a3, long a4, long a5);
static inline long c_sys0(long n) { return c_syscall(n, 0, 0, 0, 0, 0, 0); }
static inline long c_sys1(long n, long a) { return c_syscall(n, a, 0, 0, 0, 0, 0); }
static inline long c_sys2(long n, long a, long b) { return c_syscall(n, a, b, 0, 0, 0, 0); }
static inline long c_sys3(long n, long a, long b, long c) { return c_syscall(n, a, b, c, 0, 0, 0); }
static inline long c_sys4(long n, long a, long b, long c, long d) { return c_syscall(n, a, b, c, d, 0, 0); }
static inline long c_sys5(long n, long a, long b, long c, long d, long e) { return c_syscall(n, a, b, c, d, e, 0); }
static inline long c_sys6(long n, long a, long b, long c, long d, long e, long f) { return c_syscall(n, a, b, c, d, e, f); }
static inline int c_is_error(long n) { return (u64)n >= (u64)-4095; }

void *memcpy(void *dst, const void *src, usize n);
void *memset(void *dst, int value, usize n);
void *memmove(void *dst, const void *src, usize n);
int memcmp(const void *a, const void *b, usize n);
usize c_strlen(const char *s);
int c_strcmp(const char *a, const char *b);
int c_prefix(const char *path, const char *prefix);
long c_copy(char *dst, usize cap, const char *src);
void c_print(const char *s);
void c_number(long n);
void c_fail(const char *s, long error) __attribute__((noreturn));
void c_exit(int status) __attribute__((noreturn));
long c_map(usize size, int prot);
long c_mutable_state(void);

long c_init_root(const char *root);
long c_add_bind(const char *spec);
long c_guest_path(int dirfd, const char *path, char *guest);
long c_path(int dirfd, const char *path, char *host, int follow_final);
long c_unpath(const char *host, char *guest, usize cap);

#define C_LOOK_READLINK (-2)
struct c_location {
    int fd, parent, mount, trailing, proc_link;
    unsigned mode;
    char name[256], guest[C_PATH_MAX];
};
void c_proc_fd(int fd, char *name);
long c_lookup(int dirfd, const char *path, int follow, struct c_location *loc);
void c_put(struct c_location *loc);
int c_private_fd(int fd);
long c_pin_anchor(int fd, int cloexec);
long c_fd_guest(int fd, char *guest);
long c_set_cwd(int dirfd, const char *path);
long c_jail(const char *path);
long c_resume_root(int root, int cwd);
long c_resume_bind(int fd, const char *guest);
int c_memfd(int fd);
long c_proc_number(const char *path);
long c_location_path(const struct c_location *loc, char *host);
long c_read_location(const struct c_location *loc, char *value);
struct c_mode_guard {
    int fd, lock;
    unsigned saved, temporary;
    struct c_node node;
    u64 signals;
};
int c_mode_begin(struct c_mode_guard *guard, int fd, const char *guest, unsigned need);
long c_mode_end(struct c_mode_guard *guard);

struct c_image {
    u64 entry;
    u64 phdr;
    u64 phnum;
    u64 phent;
    u64 base;
    u64 map_start;
    u64 map_size;
    u64 brk_start;
    int executable_stack;
    char interpreter[C_PATH_MAX];
};
long c_elf_probe(const char *host_path, struct c_image *image);
long c_elf_load(const char *host_path, struct c_image *image);
void c_elf_unload(struct c_image *image);

struct c_sigcontext {
    u64 fault_address;
    u64 regs[31];
    u64 sp;
    u64 pc;
    u64 pstate;
    u8 reserved[4096] __attribute__((aligned(16)));
};
struct c_ucontext {
    u64 flags;
    u64 link;
    u64 stack_sp;
    u32 stack_flags;
    u32 stack_pad;
    u64 stack_size;
    u64 mask;
    u8 mask_pad[120];
    struct c_sigcontext machine;
};
struct c_sigaction {
    u64 handler;
    u64 flags;
    u64 restorer;
    u64 mask;
};
_Static_assert(__builtin_offsetof(struct c_ucontext, machine) == 176, "AArch64 ucontext ABI");
_Static_assert(__builtin_offsetof(struct c_sigcontext, pc) == 264, "AArch64 sigcontext ABI");

void c_supervise(void);
void c_require_backend(int inherited);
long c_brk_init(void);
long c_dispatch(long nr, u64 *args, struct c_ucontext *uc);
long c_exec(const char *path, char *const argv[], char *const envp[]);
void c_enter(u64 entry, u64 stack) __attribute__((noreturn));
void c_sigreturn(void);
long c_probe_syscall(void);
void c_start(u64 *stack) __attribute__((noreturn));

#endif
