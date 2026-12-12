#ifndef FSK_USER_H
#define FSK_USER_H

#include "freestanding.h"

#define USER_NAME_MAX  32U
#define USER_HOME_MAX  128U
#define USER_SALT_LEN  16U
#define USER_KDF_ITERS 64U

#define UID_ROOT   0U
#define GID_ROOT   0U
#define UID_DAEMON 1U
#define GID_DAEMON 1U

/* UNIX-style permission bit masks */
#define PERM_R 4U
#define PERM_W 2U
#define PERM_X 1U

typedef struct user_account {
    uint32_t uid;
    uint32_t gid;
    char     name[USER_NAME_MAX];
    char     home[USER_HOME_MAX];
    char     role[32];
    uint8_t  salt[USER_SALT_LEN];
    uint8_t  pass_hash[FS_SHA256_DIGEST_SIZE];
    bool     active;
    bool     locked;
} user_account_t;

void                  user_init(void);
void                  user_sync_etc_file(void);

fs_status_t           user_authenticate(const char *username, const char *password,
                                        uint32_t *out_uid, uint32_t *out_gid);
fs_status_t           user_add(uint32_t caller_uid, const char *name,
                               const char *password, const char *role, uint32_t *out_uid);
fs_status_t           user_del(uint32_t caller_uid, const char *name);
fs_status_t           user_passwd(uint32_t caller_uid, const char *name,
                                  const char *new_password);
fs_status_t           user_set_locked(uint32_t caller_uid, const char *name, bool locked);

const user_account_t *user_find_by_name(const char *name);
const user_account_t *user_find_by_uid(uint32_t uid);
size_t                user_count(void);
const user_account_t *user_at(size_t index);
const char           *user_name_or_unknown(uint32_t uid);
const char           *user_group_name(uint32_t gid);

bool                  user_check_perm(uint32_t uid, uint32_t gid,
                                      uint32_t owner_uid, uint32_t owner_gid,
                                      uint16_t mode, uint16_t req_bits);

#endif /* FSK_USER_H */
