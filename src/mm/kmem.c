#include "kernel/kmem.h"
#include "kernel/arch.h"

/* Cap managed RAM to our 1 GiB identity-mapped boot window */
#define FSK_MAX_MAPPED_ADDR (1024ULL * 1024ULL * 1024ULL)
#define FSK_KERNEL_HEAP_MAX (16U * 1024U * 1024U)

static fs_frame_alloc_t g_pmm;
static fs_spinlock_t    g_pmm_lock = FS_SPINLOCK_INIT;
static size_t           g_total_ram_bytes = 0U;
static size_t           g_kernel_image_bytes = 0U;

void kmem_init(uint64_t mb_magic, const multiboot_info_t *mb_info) {
    uintptr_t kstart = (uintptr_t)__kernel_start;
    uintptr_t kend   = FS_ALIGN_UP((uintptr_t)__kernel_end, (uintptr_t)FSK_PAGE_SIZE);
    g_kernel_image_bytes = (size_t)(kend - kstart);

    /* Leave a safe 64 KiB guard above __kernel_end */
    uintptr_t usable_start = FS_ALIGN_UP(kend + 65536U, (uintptr_t)FSK_PAGE_SIZE);
    uintptr_t usable_end   = usable_start + (16U * 1024U * 1024U); /* Safe fallback */
    uint64_t  detected_ram = 32ULL * 1024ULL * 1024ULL;

    if (mb_magic == FSK_MULTIBOOT_BOOTLOADER_MAGIC && mb_info != NULL) {
        if ((mb_info->flags & FSK_MB_FLAG_MMAP) != 0U && mb_info->mmap_length > 0U) {
            uint64_t total_avail = 0ULL;
            uint64_t best_start  = 0ULL;
            uint64_t best_len    = 0ULL;

            uintptr_t cur = (uintptr_t)mb_info->mmap_addr;
            uintptr_t end = cur + (uintptr_t)mb_info->mmap_length;
            while (cur < end) {
                const multiboot_mmap_entry_t *e = (const multiboot_mmap_entry_t *)cur;
                if (e->type == FSK_MB_MMAP_AVAILABLE) {
                    total_avail += e->len;
                    uint64_t seg_start = e->addr;
                    uint64_t seg_end   = e->addr + e->len;
                    if (seg_end > FSK_MAX_MAPPED_ADDR) {
                        seg_end = FSK_MAX_MAPPED_ADDR;
                    }
                    if (seg_start < (uint64_t)usable_start) {
                        seg_start = (uint64_t)usable_start;
                    }
                    if (seg_end > seg_start) {
                        uint64_t seg_len = seg_end - seg_start;
                        if (seg_len > best_len) {
                            best_start = seg_start;
                            best_len   = seg_len;
                        }
                    }
                }
                if (e->size == 0U) break;
                cur += (uintptr_t)e->size + sizeof(uint32_t);
            }

            if (total_avail > 0ULL) {
                detected_ram = total_avail;
            }
            if (best_len >= (4ULL * 1024ULL * 1024ULL)) {
                usable_start = FS_ALIGN_UP((uintptr_t)best_start, (uintptr_t)FSK_PAGE_SIZE);
                usable_end   = FS_ALIGN_DOWN((uintptr_t)(best_start + best_len), (uintptr_t)FSK_PAGE_SIZE);
            }
        } else if ((mb_info->flags & FSK_MB_FLAG_MEM) != 0U) {
            uint64_t upper_end = 0x100000ULL + (uint64_t)mb_info->mem_upper * 1024ULL;
            detected_ram = upper_end;
            if (upper_end > FSK_MAX_MAPPED_ADDR) {
                upper_end = FSK_MAX_MAPPED_ADDR;
            }
            if (upper_end > (uint64_t)usable_start + (4ULL * 1024ULL * 1024ULL)) {
                usable_end = FS_ALIGN_DOWN((uintptr_t)upper_end, (uintptr_t)FSK_PAGE_SIZE);
            }
        }
    }

    g_total_ram_bytes = (size_t)detected_ram;

    size_t usable_bytes = (size_t)(usable_end - usable_start);
    size_t heap_size    = usable_bytes / 2U;
    if (heap_size > FSK_KERNEL_HEAP_MAX) {
        heap_size = FSK_KERNEL_HEAP_MAX;
    }
    heap_size = FS_ALIGN_DOWN(heap_size, (size_t)FSK_PAGE_SIZE);

    void *heap_base = (void *)usable_start;
    if (fs_heap_set_default_region(heap_base, heap_size) != FS_OK) {
        kernel_panic("kmem_init: failed to initialize freestanding kernel heap (%zu bytes)", heap_size);
    }

    void  *pmm_base = (void *)(usable_start + heap_size);
    size_t pmm_size = usable_bytes - heap_size;
    if (fs_frame_alloc_init_in_buffer(&g_pmm, pmm_base, pmm_size, FSK_PAGE_SIZE) != FS_OK) {
        kernel_panic("kmem_init: failed to initialize physical frame allocator (%zu bytes)", pmm_size);
    }
}

void *kmem_alloc_frame(void) {
    uint64_t flags = fs_spinlock_lock_irqsave(&g_pmm_lock);
    void *p = fs_frame_alloc(&g_pmm);
    fs_spinlock_unlock_irqrestore(&g_pmm_lock, flags);
    if (p) {
        memset(p, 0, FSK_PAGE_SIZE);
    }
    return p;
}

void *kmem_alloc_frames(size_t count) {
    uint64_t flags = fs_spinlock_lock_irqsave(&g_pmm_lock);
    void *p = fs_frame_alloc_contiguous(&g_pmm, count);
    fs_spinlock_unlock_irqrestore(&g_pmm_lock, flags);
    if (p) {
        memset(p, 0, count * FSK_PAGE_SIZE);
    }
    return p;
}

fs_status_t kmem_free_frame(void *ptr) {
    uint64_t flags = fs_spinlock_lock_irqsave(&g_pmm_lock);
    fs_status_t st = fs_frame_free(&g_pmm, ptr);
    fs_spinlock_unlock_irqrestore(&g_pmm_lock, flags);
    return st;
}

fs_status_t kmem_free_frames(void *ptr, size_t count) {
    uint64_t flags = fs_spinlock_lock_irqsave(&g_pmm_lock);
    fs_status_t st = fs_frame_free_contiguous(&g_pmm, ptr, count);
    fs_spinlock_unlock_irqrestore(&g_pmm_lock, flags);
    return st;
}

fs_allocator_t *kmem_allocator(void) {
    return fs_allocator_default();
}

void kmem_get_stats(kmem_stats_t *out) {
    if (!out) return;
    memset(out, 0, sizeof(*out));
    out->total_ram_bytes    = g_total_ram_bytes;
    out->kernel_image_bytes = g_kernel_image_bytes;

    uint64_t flags = fs_spinlock_lock_irqsave(&g_pmm_lock);
    out->pmm_total_frames = fs_frame_total_count(&g_pmm);
    out->pmm_free_frames  = fs_frame_free_count(&g_pmm);
    out->pmm_frame_size   = FSK_PAGE_SIZE;
    fs_spinlock_unlock_irqrestore(&g_pmm_lock, flags);

    fs_heap_stats(fs_heap_get_default(), &out->heap);
}
