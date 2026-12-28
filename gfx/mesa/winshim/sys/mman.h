#pragma once
/* The buffer's "mmap offset" from the kernel driver already is its address in this process. */
#include <stddef.h>
#include <stdint.h>
#define PROT_READ 1
#define PROT_WRITE 2
#define MAP_SHARED 1
#define MAP_FAILED ((void *)-1)
static inline void *mmap(void *addr, size_t length, int prot, int flags, int fd, uint64_t offset) {
    (void)addr; (void)length; (void)prot; (void)flags; (void)fd; return (void *)(uintptr_t)offset;
}
static inline int munmap(void *addr, size_t length) { (void)addr; (void)length; return 0; }
