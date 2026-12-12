#ifndef FSK_KLOG_H
#define FSK_KLOG_H

#include "freestanding.h"

typedef enum klog_level {
    KLOG_INFO = 0,
    KLOG_OK   = 1,
    KLOG_WARN = 2,
    KLOG_ERR  = 3
} klog_level_t;

void   klog_init(void);
void   klog_set_console_mirror(bool enabled);
void   klog(klog_level_t level, const char *subsys, const char *fmt, ...);
size_t klog_copy_buffer(char *out, size_t max_len);
size_t klog_total_bytes(void);

#endif /* FSK_KLOG_H */
