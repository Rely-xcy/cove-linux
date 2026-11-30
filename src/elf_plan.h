#ifndef COVE_ELF_PLAN_H
#define COVE_ELF_PLAN_H

#include "cove.h"

#define C_ELF_MAX_PHDR 128

struct c_elf_phdr {
    u32 type;
    u32 flags;
    u64 offset;
    u64 vaddr;
    u64 paddr;
    u64 filesz;
    u64 memsz;
    u64 align;
};

struct c_elf_plan {
    long fd;
    struct c_image image;
    struct c_elf_phdr ph[C_ELF_MAX_PHDR];
    u16 loads[C_ELF_MAX_PHDR];
    u16 type;
    int count;
    u64 low;
    u64 page;
    u64 alignment;
};

/* Do not copy a live plan. Release or map it (possibly into its image) before reusing it. */
long c_elf_prepare(const char *host_path, struct c_elf_plan *plan);
void c_elf_release(struct c_elf_plan *plan);
long c_elf_map_prepared(struct c_elf_plan *plan, struct c_image *mapped);

#endif
