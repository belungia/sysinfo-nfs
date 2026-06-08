#include "vfs.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <fcntl.h>
#include <unistd.h>
#include <sys/stat.h>
#include <errno.h>
#include <ctype.h>

#define USER_DIR_INODE  4u
#define USER_FILE_SIZE  4096u

/* разобранная строка из /etc/passwd */
typedef struct {
    char name[64];
    char passwd[64]; /* 'x' или хеш */
    uint32_t uid, gid;
    char gecos[128];
    char home[256];
    char shell[128];
} passwd_entry_t;

/* найти запись в /etc/passwd по имени; 1 - нашли */
static int find_passwd(const char *needle, passwd_entry_t *out) {
    int fd = open("/etc/passwd", O_RDONLY);
    if (fd < 0) return 0;

    char buf[65536];
    ssize_t n = read(fd, buf, sizeof(buf) - 1);
    close(fd);
    if (n <= 0) return 0;
    buf[n] = '\0';

    char *line = buf;
    while (*line) {
        char *nl = strchr(line, '\n');
        if (nl) *nl = '\0';
        /* поля: имя:пароль:uid:gid:gecos:домашний_каталог:шелл */
        char *f[7];
        char copy[512];
        strncpy(copy, line, sizeof(copy) - 1);
        copy[sizeof(copy) - 1] = '\0';
        char *p = copy;
        int i;
        for (i = 0; i < 7; i++) {
            f[i] = p;
            char *col = strchr(p, ':');
            if (col) { *col = '\0'; p = col + 1; }
            else { i++; break; }
        }
        if (i >= 7 && (needle == NULL || strcmp(f[0], needle) == 0)) {
            strncpy(out->name,   f[0], 63);
            strncpy(out->passwd, f[1], 63);
            out->uid = (uint32_t)atoi(f[2]);
            out->gid = (uint32_t)atoi(f[3]);
            strncpy(out->gecos, f[4], 127);
            strncpy(out->home,  f[5], 255);
            strncpy(out->shell, f[6], 127);
            return 1;
        }
        if (!nl) break;
        line = nl + 1;
    }
    return 0;
}

/* пробуем достать хеш из /etc/shadow (может требоваться root) */
static void get_shadow_hash(const char *name, char *hash_out, size_t maxlen) {
    int fd = open("/etc/shadow", O_RDONLY);
    if (fd < 0) { strncpy(hash_out, "x", maxlen); return; }

    char buf[65536];
    ssize_t n = read(fd, buf, sizeof(buf) - 1);
    close(fd);
    if (n <= 0) { strncpy(hash_out, "x", maxlen); return; }
    buf[n] = '\0';

    char *line = buf;
    while (*line) {
        char *nl = strchr(line, '\n');
        if (nl) *nl = '\0';
        /* формат: имя:хеш:... */
        char *col = strchr(line, ':');
        if (col) {
            *col = '\0';
            if (strcmp(line, name) == 0) {
                char *col2 = strchr(col + 1, ':');
                if (col2) *col2 = '\0';
                strncpy(hash_out, col + 1, maxlen - 1);
                hash_out[maxlen - 1] = '\0';
                return;
            }
        }
        if (!nl) break;
        line = nl + 1;
    }
    strncpy(hash_out, "x", maxlen);
}

/* getattr */
int vfs_users_getattr(const vfs_fh_t *fh, vfs_attrs_t *a) {
    memset(a, 0, sizeof(*a));
    if (fh->type == VFS_USER_DIR) {
        a->ftype  = 2;
        a->mode   = 0040555u;
        a->nlink  = 2;
        a->size   = 4096;
        a->fileid = USER_DIR_INODE;
        return VFS_OK;
    }
    /* файл конкретного пользователя */
    a->ftype  = 1;
    a->mode   = 0100444u;
    a->nlink  = 1;
    a->size   = USER_FILE_SIZE;
    a->fileid = fh->fileid;
    struct stat st;
    if (stat("/etc/passwd", &st) == 0) {
        a->mtime_sec = (uint32_t)st.st_mtime;
        a->ctime_sec = (uint32_t)st.st_ctime;
        a->atime_sec = (uint32_t)st.st_atime;
    }
    return VFS_OK;
}

/* lookup */
int vfs_users_lookup(const char *name, vfs_fh_t *out, vfs_attrs_t *a) {
    passwd_entry_t pe;
    if (!find_passwd(name, &pe)) return VFS_ENOENT;

    uint32_t fid = 200000u + (vfs_hash(name) % 50000u);
    vfs_fh_set(out, VFS_USER_FILE, fid, name);
    memset(a, 0, sizeof(*a));
    a->ftype  = 1;
    a->mode   = 0100444u;
    a->nlink  = 1;
    a->size   = USER_FILE_SIZE;
    a->fileid = fid;
    struct stat st;
    if (stat("/etc/passwd", &st) == 0) {
        a->mtime_sec = (uint32_t)st.st_mtime;
        a->ctime_sec = (uint32_t)st.st_ctime;
        a->atime_sec = (uint32_t)st.st_atime;
    }
    return VFS_OK;
}

/* readdir */
int vfs_users_readdir(uint32_t cookie, vfs_dirent_t *ents,
                      int max, int *num, int *eof) {
    *num = 0;
    *eof = 1;

    int fd = open("/etc/passwd", O_RDONLY);
    if (fd < 0) return VFS_EIO;
    char buf[65536];
    ssize_t n = read(fd, buf, sizeof(buf) - 1);
    close(fd);
    if (n <= 0) return VFS_EIO;
    buf[n] = '\0';

    /* собираем все имена пользователей */
    char names[2048][64];
    int total = 0;

    char *line = buf;
    while (*line && total < 2048) {
        char *nl = strchr(line, '\n');
        if (nl) *nl = '\0';
        char *col = strchr(line, ':');
        if (col) {
            size_t nlen = (size_t)(col - line);
            if (nlen > 0 && nlen < 64) {
                memcpy(names[total], line, nlen);
                names[total][nlen] = '\0';
                total++;
            }
        }
        if (!nl) break;
        line = nl + 1;
    }

    for (int i = (int)cookie; i < total && *num < max; i++) {
        uint32_t fid = 200000u + (vfs_hash(names[i]) % 50000u);
        strncpy(ents[*num].name, names[i], VFS_NAMELEN - 1);
        ents[*num].name[VFS_NAMELEN - 1] = '\0';
        ents[*num].fileid = fid;
        (*num)++;
    }
    *eof = ((int)cookie + *num >= total);
    return VFS_OK;
}

/* read */
int vfs_users_read(const vfs_fh_t *fh, uint64_t offset, uint32_t count,
                   uint8_t *buf, uint32_t *rd) {
    passwd_entry_t pe;
    if (!find_passwd(fh->name, &pe)) return VFS_ENOENT;

    char hash[256] = "x";
    get_shadow_hash(fh->name, hash, sizeof(hash));

    char content[USER_FILE_SIZE];
    int len = snprintf(content, sizeof(content),
        "Name: %s\n"
        "UID: %u\n"
        "GID: %u\n"
        "GECOS: %s\n"
        "Home: %s\n"
        "Shell: %s\n"
        "PasswordHash: %s\n",
        pe.name, pe.uid, pe.gid, pe.gecos, pe.home, pe.shell, hash);

    *rd = 0;
    if (len > 0 && offset < (uint64_t)len) {
        uint32_t avail = (uint32_t)len - (uint32_t)offset;
        *rd = avail < count ? avail : count;
        memcpy(buf, content + offset, *rd);
    }
    return VFS_OK;
}
