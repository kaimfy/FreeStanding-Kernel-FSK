#include "kernel/user.h"
#include "kernel/vfs.h"
#include "kernel/kmem.h"
#include "kernel/klog.h"

static fs_array_t    g_users;
static fs_rng_t      g_salt_rng;
static fs_spinlock_t g_user_lock = FS_SPINLOCK_INIT;
static uint32_t      g_next_uid  = 1001U;
static bool          g_user_ready = false;

static void fill_salt(uint8_t salt[USER_SALT_LEN]) {
    for (size_t i = 0U; i < USER_SALT_LEN; i += 8U) {
        uint64_t r = fs_rng_next_u64(&g_salt_rng) ^ fs_cpu_read_tsc();
        memcpy(salt + i, &r, 8U);
    }
}

static fs_status_t create_user_internal(uint32_t uid, uint32_t gid,
                                        const char *name, const char *password,
                                        const char *home, const char *role,
                                        bool locked) {
    user_account_t acc;
    memset(&acc, 0, sizeof(acc));
    acc.uid    = uid;
    acc.gid    = gid;
    acc.active = true;
    acc.locked = locked;
    strlcpy(acc.name, name, sizeof(acc.name));
    strlcpy(acc.home, home, sizeof(acc.home));
    strlcpy(acc.role, role ? role : "user", sizeof(acc.role));

    fill_salt(acc.salt);
    if (password && password[0] != '\0') {
        fs_pbkdf_sha256(password, strlen(password),
                        acc.salt, sizeof(acc.salt),
                        USER_KDF_ITERS, acc.pass_hash);
    }

    return fs_array_push_back(&g_users, &acc);
}

void user_init(void) {
    fs_spinlock_init(&g_user_lock);
    fs_array_init(&g_users, sizeof(user_account_t), kmem_allocator());
    fs_rng_seed(&g_salt_rng, fs_cpu_read_tsc() ^ 0xA5A5F0F012345678ULL);
    g_next_uid = 1001U;
    g_user_ready = true;

    create_user_internal(UID_ROOT,   GID_ROOT,   "root",   "root",  "/home/root",  "admin",   false);
    create_user_internal(UID_DAEMON, GID_DAEMON, "daemon", "",      "/",           "service", true);
    create_user_internal(1000U,      1000U,      "guest",  "guest", "/home/guest", "user",    false);

    /* Ensure home directories exist with proper ownership */
    vfs_cred_t root_cred = { UID_ROOT, GID_ROOT };
    vfs_mkdir(root_cred, "/", "/home/root", 0700U);
    vfs_chown(root_cred, "/", "/home/root", UID_ROOT, GID_ROOT);
    vfs_mkdir(root_cred, "/", "/home/guest", 0755U);
    vfs_chown(root_cred, "/", "/home/guest", 1000U, 1000U);

    user_sync_etc_file();
}

void user_sync_etc_file(void) {
    if (!g_user_ready) return;
    char buf[2048];
    size_t pos = 0U;

    int hdr = snprintf(buf, sizeof(buf),
                       "# FSK User Database (name:uid:gid:role:home:status:hash_prefix)\n");
    if (hdr > 0) pos = (size_t)hdr;

    uint64_t flags = fs_spinlock_lock_irqsave(&g_user_lock);
    size_t n = fs_array_len(&g_users);
    for (size_t i = 0U; i < n && pos + 128U < sizeof(buf); i++) {
        const user_account_t *u = (const user_account_t *)fs_array_cget(&g_users, i);
        if (!u || !u->active) continue;
        char hex[FS_SHA256_HEX_SIZE];
        fs_sha256_to_hex(u->pass_hash, hex);
        hex[12] = '\0';
        int w = snprintf(buf + pos, sizeof(buf) - pos,
                         "%s:%u:%u:%s:%s:%s:sha256$%s...\n",
                         u->name, u->uid, u->gid, u->role, u->home,
                         u->locked ? "locked" : "active", hex);
        if (w > 0 && pos + (size_t)w < sizeof(buf)) {
            pos += (size_t)w;
        }
    }
    fs_spinlock_unlock_irqrestore(&g_user_lock, flags);

    vfs_write_system_file("/etc/users", buf, pos, UID_ROOT, GID_ROOT, 0644U);
}

static user_account_t *find_mutable_by_name(const char *name) {
    if (!g_user_ready || !name) return NULL;
    size_t n = fs_array_len(&g_users);
    for (size_t i = 0U; i < n; i++) {
        user_account_t *u = (user_account_t *)fs_array_get(&g_users, i);
        if (u && u->active && strcmp(u->name, name) == 0) {
            return u;
        }
    }
    return NULL;
}

fs_status_t user_authenticate(const char *username, const char *password,
                              uint32_t *out_uid, uint32_t *out_gid) {
    if (!username || !password) return FS_ERR_INVALID_ARG;

    uint64_t flags = fs_spinlock_lock_irqsave(&g_user_lock);
    user_account_t *u = find_mutable_by_name(username);
    if (!u || u->locked) {
        fs_spinlock_unlock_irqrestore(&g_user_lock, flags);
        return FS_ERR_PERMISSION;
    }

    uint8_t salt[USER_SALT_LEN];
    uint8_t expected[FS_SHA256_DIGEST_SIZE];
    uint32_t uid = u->uid;
    uint32_t gid = u->gid;
    memcpy(salt, u->salt, sizeof(salt));
    memcpy(expected, u->pass_hash, sizeof(expected));
    fs_spinlock_unlock_irqrestore(&g_user_lock, flags);

    uint8_t derived[FS_SHA256_DIGEST_SIZE];
    fs_pbkdf_sha256(password, strlen(password),
                    salt, sizeof(salt),
                    USER_KDF_ITERS, derived);

    bool ok = fs_consttime_eq(derived, expected, sizeof(derived));
    memzero_explicit(derived, sizeof(derived));
    memzero_explicit(expected, sizeof(expected));

    if (!ok) {
        return FS_ERR_PERMISSION;
    }
    if (out_uid) *out_uid = uid;
    if (out_gid) *out_gid = gid;
    return FS_OK;
}

fs_status_t user_add(uint32_t caller_uid, const char *name,
                     const char *password, const char *role, uint32_t *out_uid) {
    if (caller_uid != UID_ROOT) return FS_ERR_PERMISSION;
    if (!name || name[0] == '\0' || strlen(name) >= USER_NAME_MAX) {
        return FS_ERR_INVALID_ARG;
    }
    for (const char *p = name; *p; p++) {
        if (!isalnum((unsigned char)*p) && *p != '_' && *p != '-') {
            return FS_ERR_INVALID_ARG;
        }
    }

    uint64_t flags = fs_spinlock_lock_irqsave(&g_user_lock);
    if (find_mutable_by_name(name) != NULL) {
        fs_spinlock_unlock_irqrestore(&g_user_lock, flags);
        return FS_ERR_EXISTS;
    }
    uint32_t uid = g_next_uid++;
    uint32_t gid = uid;

    char home[USER_HOME_MAX];
    snprintf(home, sizeof(home), "/home/%s", name);
    fs_status_t st = create_user_internal(uid, gid, name,
                                          password ? password : name,
                                          home, role ? role : "user", false);
    fs_spinlock_unlock_irqrestore(&g_user_lock, flags);

    if (st == FS_OK) {
        vfs_cred_t root_cred = { UID_ROOT, GID_ROOT };
        vfs_mkdir(root_cred, "/", home, 0755U);
        vfs_chown(root_cred, "/", home, uid, gid);
        user_sync_etc_file();
        if (out_uid) *out_uid = uid;
        klog(KLOG_INFO, "user", "Created user '%s' (uid=%u, home=%s)", name, uid, home);
    }
    return st;
}

fs_status_t user_del(uint32_t caller_uid, const char *name) {
    if (caller_uid != UID_ROOT) return FS_ERR_PERMISSION;
    if (!name) return FS_ERR_INVALID_ARG;
    if (strcmp(name, "root") == 0 || strcmp(name, "daemon") == 0) {
        return FS_ERR_PERMISSION;
    }

    uint64_t flags = fs_spinlock_lock_irqsave(&g_user_lock);
    user_account_t *u = find_mutable_by_name(name);
    if (!u) {
        fs_spinlock_unlock_irqrestore(&g_user_lock, flags);
        return FS_ERR_NOT_FOUND;
    }
    u->active = false;
    memzero_explicit(u->pass_hash, sizeof(u->pass_hash));
    fs_spinlock_unlock_irqrestore(&g_user_lock, flags);

    user_sync_etc_file();
    klog(KLOG_INFO, "user", "Removed user '%s'", name);
    return FS_OK;
}

fs_status_t user_passwd(uint32_t caller_uid, const char *name, const char *new_password) {
    if (!name || !new_password || new_password[0] == '\0') {
        return FS_ERR_INVALID_ARG;
    }

    uint64_t flags = fs_spinlock_lock_irqsave(&g_user_lock);
    user_account_t *u = find_mutable_by_name(name);
    if (!u) {
        fs_spinlock_unlock_irqrestore(&g_user_lock, flags);
        return FS_ERR_NOT_FOUND;
    }
    if (caller_uid != UID_ROOT && caller_uid != u->uid) {
        fs_spinlock_unlock_irqrestore(&g_user_lock, flags);
        return FS_ERR_PERMISSION;
    }

    fill_salt(u->salt);
    fs_pbkdf_sha256(new_password, strlen(new_password),
                    u->salt, sizeof(u->salt),
                    USER_KDF_ITERS, u->pass_hash);
    fs_spinlock_unlock_irqrestore(&g_user_lock, flags);

    user_sync_etc_file();
    klog(KLOG_INFO, "user", "Updated password for '%s'", name);
    return FS_OK;
}

fs_status_t user_set_locked(uint32_t caller_uid, const char *name, bool locked) {
    if (caller_uid != UID_ROOT) return FS_ERR_PERMISSION;
    if (!name || strcmp(name, "root") == 0) return FS_ERR_PERMISSION;

    uint64_t flags = fs_spinlock_lock_irqsave(&g_user_lock);
    user_account_t *u = find_mutable_by_name(name);
    if (!u) {
        fs_spinlock_unlock_irqrestore(&g_user_lock, flags);
        return FS_ERR_NOT_FOUND;
    }
    u->locked = locked;
    fs_spinlock_unlock_irqrestore(&g_user_lock, flags);

    user_sync_etc_file();
    return FS_OK;
}

const user_account_t *user_find_by_name(const char *name) {
    if (!g_user_ready || !name) return NULL;
    size_t n = fs_array_len(&g_users);
    for (size_t i = 0U; i < n; i++) {
        const user_account_t *u = (const user_account_t *)fs_array_cget(&g_users, i);
        if (u && u->active && strcmp(u->name, name) == 0) {
            return u;
        }
    }
    return NULL;
}

const user_account_t *user_find_by_uid(uint32_t uid) {
    if (!g_user_ready) return NULL;
    size_t n = fs_array_len(&g_users);
    for (size_t i = 0U; i < n; i++) {
        const user_account_t *u = (const user_account_t *)fs_array_cget(&g_users, i);
        if (u && u->active && u->uid == uid) {
            return u;
        }
    }
    return NULL;
}

size_t user_count(void) {
    return g_user_ready ? fs_array_len(&g_users) : 0U;
}

const user_account_t *user_at(size_t index) {
    if (!g_user_ready) return NULL;
    return (const user_account_t *)fs_array_cget(&g_users, index);
}

const char *user_name_or_unknown(uint32_t uid) {
    const user_account_t *u = user_find_by_uid(uid);
    return u ? u->name : "unknown";
}

const char *user_group_name(uint32_t gid) {
    if (gid == GID_ROOT)   return "wheel";
    if (gid == GID_DAEMON) return "daemon";
    const user_account_t *u = user_find_by_uid(gid);
    return u ? u->name : "users";
}

bool user_check_perm(uint32_t uid, uint32_t gid,
                     uint32_t owner_uid, uint32_t owner_gid,
                     uint16_t mode, uint16_t req_bits) {
    if (uid == UID_ROOT) return true;
    uint16_t eff = 0U;
    if (uid == owner_uid) {
        eff = (uint16_t)((mode >> 6) & 0x7U);
    } else if (gid == owner_gid) {
        eff = (uint16_t)((mode >> 3) & 0x7U);
    } else {
        eff = (uint16_t)(mode & 0x7U);
    }
    return (eff & req_bits) == req_bits;
}
