#ifndef FSK_KMEM_H
#define FSK_KMEM_H

#include "freestanding.h"
#include "kernel/boot.h"

#define FSK_PAGE_SIZE 4096U

typedef struct kmem_stats {
    size_t          total_ram_bytes;
    size_t          kernel_image_bytes;
    size_t          pmm_total_frames;
    size_t          pmm_free_frames;
    size_t          pmm_frame_size;
    fs_heap_stats_t heap;
} kmem_stats_t;

void            kmem_init(uint64_t mb_magic, const multiboot_info_t *mb_info);
void           *kmem_alloc_frame(void);
void           *kmem_alloc_frames(size_t count);
fs_status_t     kmem_free_frame(void *ptr);
fs_status_t     kmem_free_frames(void *ptr, size_t count);
fs_allocator_t *kmem_allocator(void);
void            kmem_get_stats(kmem_stats_t *out);

#endif /* FSK_KMEM_H */
