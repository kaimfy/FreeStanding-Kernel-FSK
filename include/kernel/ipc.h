#ifndef FSK_IPC_H
#define FSK_IPC_H

#include "freestanding.h"
#include "kernel/vfs.h"
#include "kernel/sync.h"

#define IPC_CHAN_NAME_MAX  32U
#define IPC_MSG_DATA_MAX  192U
#define IPC_PIPE_BUF_SIZE 4096U

typedef struct ipc_msg {
    int32_t  sender_pid;
    uint32_t sender_uid;
    uint32_t type;
    uint64_t timestamp_ms;
    size_t   len;
    char     data[IPC_MSG_DATA_MAX];
} ipc_msg_t;

void        ipc_init(void);
void        ipc_start_daemons(void);

/* Kernel Pipes (VFS-integrated) */
fs_status_t ipc_pipe_create(vfs_file_t **out_read_end, vfs_file_t **out_write_end);
ptrdiff_t   ipc_pipe_read(ipc_pipe_t *pipe, void *buf, size_t len);
ptrdiff_t   ipc_pipe_write(ipc_pipe_t *pipe, const void *buf, size_t len);
void        ipc_pipe_close_end(ipc_pipe_t *pipe, bool is_writer);

/* Named IPC Message Channels */
fs_status_t ipc_channel_create(const char *name, size_t capacity);
fs_status_t ipc_send(const char *channel_name, uint32_t msg_type,
                     const void *data, size_t len, bool blocking);
fs_status_t ipc_recv(const char *channel_name, ipc_msg_t *out_msg, bool blocking);
size_t      ipc_format_status(char *buf, size_t cap);

#endif /* FSK_IPC_H */
