#ifndef FSK_IO_H
#define FSK_IO_H

#include "freestanding.h"

#define IO_DEV_NAME_MAX 32U

/* Device IOCTL request codes */
enum {
    IOCTL_TTY_SET_MODE    = 0x1001U,
    IOCTL_TTY_GET_MODE    = 0x1002U,
    IOCTL_TTY_CLEAR       = 0x1003U,
    IOCTL_VGA_SET_COLOR   = 0x2001U, /* arg: (bg << 8) | fg */
    IOCTL_VGA_CLEAR       = 0x2002U,
    IOCTL_VGA_GET_ATTR    = 0x2003U,
    IOCTL_REG_READ        = 0x3001U, /* arg: io_reg_req_t* */
    IOCTL_REG_WRITE       = 0x3002U, /* arg: io_reg_req_t* */
    IOCTL_REG_RESET       = 0x3003U
};

typedef struct io_reg_req {
    size_t   reg_index;
    uint32_t value;
} io_reg_req_t;

typedef enum io_dev_type {
    IO_DEV_CHAR       = 0,
    IO_DEV_BLOCK      = 1,
    IO_DEV_CONTROLLER = 2
} io_dev_type_t;

typedef struct io_device io_device_t;

typedef struct io_device_ops {
    ptrdiff_t   (*read)(io_device_t *dev, void *buf, size_t len, size_t offset);
    ptrdiff_t   (*write)(io_device_t *dev, const void *buf, size_t len, size_t offset);
    fs_status_t (*ioctl)(io_device_t *dev, uint32_t req, uintptr_t arg);
} io_device_ops_t;

struct io_device {
    char             name[IO_DEV_NAME_MAX];
    char             desc[64];
    io_dev_type_t    type;
    uint32_t         major;
    uint32_t         minor;
    io_device_ops_t  ops;
    void            *priv;
    uint64_t         rx_bytes;
    uint64_t         tx_bytes;
    uint64_t         op_count;
};

void          io_init(void);
fs_status_t   io_register_device(const char *name, const char *desc,
                                 io_dev_type_t type, uint32_t major, uint32_t minor,
                                 io_device_ops_t ops, void *priv);
io_device_t  *io_find_device(const char *name);
size_t        io_device_count(void);
io_device_t  *io_device_at(size_t index);

ptrdiff_t     io_dev_read(io_device_t *dev, void *buf, size_t len, size_t offset);
ptrdiff_t     io_dev_write(io_device_t *dev, const void *buf, size_t len, size_t offset);
fs_status_t   io_dev_ioctl(io_device_t *dev, uint32_t req, uintptr_t arg);

/* Inspect the built-in fs_reg_bank_t I/O controller */
const fs_reg_bank_t *io_ctrl_reg_bank(void);

#endif /* FSK_IO_H */
