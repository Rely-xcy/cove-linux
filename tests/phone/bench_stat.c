#include "cove.h"

#define C_S_IFMT 0170000
#define C_S_IFREG 0100000
#define EXPECTED_SIZE 16
#define MAX_COUNT 4096

struct aarch64_stat {
    u64 device;
    u64 inode;
    u32 mode;
    u32 link_count;
    u32 uid;
    u32 gid;
    u64 rdevice;
    u64 reserved1;
    i64 size;
    int block_size;
    int reserved2;
    u64 blocks;
    i64 access_sec;
    i64 access_nsec;
    i64 modify_sec;
    i64 modify_nsec;
    i64 change_sec;
    i64 change_nsec;
    u32 reserved3[2];
};

_Static_assert(sizeof(struct aarch64_stat) == 128, "AArch64 struct stat size");
_Static_assert(__builtin_offsetof(struct aarch64_stat, mode) == 16, "AArch64 struct stat mode offset");
_Static_assert(__builtin_offsetof(struct aarch64_stat, size) == 48, "AArch64 struct stat size offset");

static const char absolute_path[] = "/data/message";
static const char relative_path[] = "../data/message";

static void finish(int status) __attribute__((noreturn));
static void finish(int status)
{
    c_sys1(C_NR_exit_group, status);
    __builtin_unreachable();
}

static int parse_count(const char *text, u64 *count)
{
    if (!text[0]) return 0;
    u64 value = 0;
    for (usize i = 0; text[i]; ++i) {
        if (text[i] < '0' || text[i] > '9') return 0;
        u64 digit = (u64)(text[i] - '0');
        if (value > (MAX_COUNT - digit) / 10) return 0;
        value = value * 10 + digit;
    }
    if (!value) return 0;
    *count = value;
    return 1;
}

static int valid_stat(const struct aarch64_stat *st)
{
    return (st->mode & C_S_IFMT) == C_S_IFREG && st->size == EXPECTED_SIZE;
}

void probe_main(u64 *initial_stack)
{
    usize argc = initial_stack[0];
    char **argv = (char **)(initial_stack + 1);
    if (argc != 2) finish(2);

    u64 count;
    if (!parse_count(argv[1], &count)) finish(2);

    struct aarch64_stat st;
    u64 expected_device = 0, expected_inode = 0;
    for (u64 i = 0; i < count; ++i) {
        if (c_sys4(C_NR_newfstatat, C_AT_FDCWD, (long)absolute_path, (long)&st, 0) != 0)
            finish(3);
        if (!valid_stat(&st)) finish(4);
        if (i == 0) {
            expected_device = st.device;
            expected_inode = st.inode;
        } else if (st.device != expected_device || st.inode != expected_inode) {
            finish(5);
        }

        if (c_sys4(C_NR_newfstatat, C_AT_FDCWD, (long)relative_path, (long)&st, 0) != 0)
            finish(3);
        if (!valid_stat(&st) || st.device != expected_device || st.inode != expected_inode)
            finish(5);
    }

    finish(0);
}
