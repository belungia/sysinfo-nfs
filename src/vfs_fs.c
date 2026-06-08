#include "vfs.h"
#include "config.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <fcntl.h>
#include <unistd.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include "getdents.h"
#include <errno.h>
#include <dirent.h>
#include <time.h>
#include <utime.h>

#define FS_DIR_INODE  2u

/* собрать абсолютный путь: cfg.fs_root + relpath */
static void build_path(char *out, size_t cap, const char *relpath) {
    const char *root = g_cfg ? g_cfg->fs_root : "/";
    if (relpath == NULL || strcmp(relpath, "/") == 0 || relpath[0] == '\0') {
        snprintf(out, cap, "%s", root);
        return;
    }
    snprintf(out, cap, "%s/%s", root,
             relpath[0] == '/' ? relpath + 1 : relpath);
}

/* относительный путь по дескриптору /fs в буфер вызывающего (1 — ок, 0 — нет):
 * VFS_FS_DIR с fileid==2 - это "/" (корень /fs),
 * VFS_FS_NODE - ищем fileid в g_fs_table (потокобезопасно, с копией) */
static int fh_relpath(const vfs_fh_t *fh, char *out, size_t cap) {
    if (fh->type == VFS_FS_DIR && fh->fileid == FS_DIR_INODE) {
        strncpy(out, "/", cap - 1);
        out[cap - 1] = '\0';
        return 1;
    }
    return fs_table_path(fh->fileid, out, cap);
}

/* перевести errno в код ошибки VFS */
static int errno_to_vfs(int e) {
    switch (e) {
    case ENOENT:   return VFS_ENOENT;
    case EACCES:   return VFS_EACCES;
    case EPERM:    return VFS_EPERM;
    case EEXIST:   return VFS_EEXIST;
    case ENOTDIR:  return VFS_ENOTDIR;
    case EISDIR:   return VFS_EISDIR;
    case ENOSPC:   return VFS_ENOSPC;
    case EROFS:    return VFS_EROFS;
    case ENAMETOOLONG: return VFS_ENAMETOOLONG;
    case ENOTEMPTY:return VFS_ENOTEMPTY;
    default:       return VFS_EIO;
    }
}

/* заполнить vfs_attrs_t из struct stat */
static void stat_to_attrs(const struct stat *st, vfs_attrs_t *a, uint32_t fileid) {
    memset(a, 0, sizeof(*a));
    if      (S_ISREG(st->st_mode))  a->ftype = 1;
    else if (S_ISDIR(st->st_mode))  a->ftype = 2;
    else if (S_ISLNK(st->st_mode))  a->ftype = 5;
    else                             a->ftype = 1;
    a->mode       = (uint32_t)st->st_mode;
    a->nlink      = (uint32_t)st->st_nlink;
    a->uid        = (uint32_t)st->st_uid;
    a->gid        = (uint32_t)st->st_gid;
    a->size       = (uint64_t)st->st_size;
    a->fileid     = fileid;
    a->atime_sec  = (uint32_t)st->st_atime;
    a->mtime_sec  = (uint32_t)st->st_mtime;
    a->ctime_sec  = (uint32_t)st->st_ctime;
}

/* псевдо-ФС (/proc, /sys) сообщают st_size==0 для файлов, у которых на самом
 * деле есть содержимое при чтении; NFS-клиент верит размеру и для нулевого
 * файла вообще не делает READ - cat показывает пусто; поэтому отдаём
 * ненулевую подсказку размера, а наш READ ставит EOF по факту прочитанного,
 * так что реальное (меньшее) содержимое отдаётся как надо */
#define PSEUDO_SIZE_HINT  (1u << 20)   /* 1 МиБ - с запасом на типичные proc/sys */

static int is_pseudo_path(const char *rel) {
    return strncmp(rel, "/proc/", 6) == 0 || strcmp(rel, "/proc") == 0 ||
           strncmp(rel, "/sys/",  5) == 0 || strcmp(rel, "/sys")  == 0;
}

static void fixup_pseudo_size(const char *rel, vfs_attrs_t *a) {
    if (a->ftype == 1 && a->size == 0 && is_pseudo_path(rel))
        a->size = PSEUDO_SIZE_HINT;
}

/* getattr */
int vfs_fs_getattr(const vfs_fh_t *fh, vfs_attrs_t *a) {
    if (fh->type == VFS_FS_DIR && fh->fileid == FS_DIR_INODE) {
        char path[4096];
        build_path(path, sizeof(path), "/");
        struct stat st;
        if (stat(path, &st) != 0) {
            /* если до корня не достучались - подставляем правдоподобные атрибуты */
            memset(a, 0, sizeof(*a));
            a->ftype = 2; a->mode = 0040755u; a->nlink = 2;
            a->size = 4096; a->fileid = FS_DIR_INODE;
            return VFS_OK;
        }
        stat_to_attrs(&st, a, FS_DIR_INODE);
        a->ftype = 2;
        return VFS_OK;
    }

    char rel[4096];
    if (!fh_relpath(fh, rel, sizeof(rel))) return VFS_ESTALE;

    char path[4096];
    build_path(path, sizeof(path), rel);
    struct stat st;
    if (lstat(path, &st) != 0) return errno_to_vfs(errno);
    stat_to_attrs(&st, a, fh->fileid);
    fixup_pseudo_size(rel, a);
    return VFS_OK;
}

/* lookup */
int vfs_fs_lookup(const vfs_fh_t *dir, const char *name,
                  vfs_fh_t *out, vfs_attrs_t *a) {
    char dir_rel[4096];
    if (!fh_relpath(dir, dir_rel, sizeof(dir_rel))) return VFS_ESTALE;

    /* собираем относительный путь до элемента */
    char new_rel[4096];
    if (strcmp(dir_rel, "/") == 0)
        snprintf(new_rel, sizeof(new_rel), "/%s", name);
    else
        snprintf(new_rel, sizeof(new_rel), "%s/%s", dir_rel, name);

    char abs_path[4096];
    build_path(abs_path, sizeof(abs_path), new_rel);

    struct stat st;
    if (lstat(abs_path, &st) != 0) return errno_to_vfs(errno);

    uint32_t fid = fs_table_alloc(new_rel);
    if (!fid) return VFS_ENOSPC;

    vfs_type_t t = S_ISDIR(st.st_mode) ? VFS_FS_NODE : VFS_FS_NODE;
    vfs_fh_set(out, t, fid, name);
    stat_to_attrs(&st, a, fid);
    fixup_pseudo_size(new_rel, a);
    return VFS_OK;
}

/* readdir */
int vfs_fs_readdir(const vfs_fh_t *dir, uint32_t cookie,
                   vfs_dirent_t *ents, int max, int *num, int *eof) {
    *num = 0;
    *eof = 1;

    char rel[4096];
    if (!fh_relpath(dir, rel, sizeof(rel))) return VFS_ESTALE;

    char abs_path[4096];
    build_path(abs_path, sizeof(abs_path), rel);

    int dfd = open(abs_path, O_RDONLY | O_DIRECTORY);
    if (dfd < 0) return errno_to_vfs(errno);

    /* Стримим каталог через getdents64, не накапливая всё в памяти: cookie —
     * это индекс записи, с которой надо продолжить; пропускаем уже отданные,
     * набираем не больше max за один ответ. */
    int idx = 0;            /* порядковый номер валидной записи */
    char gbuf[65536];
    ssize_t gn;
    while ((gn = syscall(SYS_getdents64, dfd, gbuf, sizeof(gbuf))) > 0) {
        for (ssize_t off = 0; off < gn; ) {
            struct lnx_dirent64 *de = (struct lnx_dirent64 *)(gbuf + off);
            off += de->d_reclen;
            const char *nm = de->d_name;
            if (nm[0] == '.' &&
                (nm[1] == '\0' || (nm[1] == '.' && nm[2] == '\0')))
                continue;                 /* пропускаем "." и ".." */
            if (idx++ < (int)cookie) continue;   /* уже отдано ранее */
            if (*num >= max) {            /* в каталоге есть ещё записи */
                *eof = 0;
                close(dfd);
                return VFS_OK;
            }
            /* путь до элемента нужен, чтобы выдать стабильный fileid */
            char child_rel[4096];
            if (strcmp(rel, "/") == 0)
                snprintf(child_rel, sizeof(child_rel), "/%s", nm);
            else
                snprintf(child_rel, sizeof(child_rel), "%s/%s", rel, nm);
            uint32_t fid = fs_table_alloc(child_rel);
            if (!fid) fid = (uint32_t)(de->d_ino & 0xffffffffu);

            strncpy(ents[*num].name, nm, VFS_NAMELEN - 1);
            ents[*num].name[VFS_NAMELEN - 1] = '\0';
            ents[*num].fileid = fid;
            (*num)++;
        }
    }
    close(dfd);
    *eof = 1;   /* дочитали каталог до конца */
    return VFS_OK;
}

/* read */
int vfs_fs_read(const vfs_fh_t *fh, uint64_t offset, uint32_t count,
                uint8_t *buf, uint32_t *rd) {
    char rel[4096];
    if (!fh_relpath(fh, rel, sizeof(rel))) return VFS_ESTALE;

    char path[4096];
    build_path(path, sizeof(path), rel);

    int fd = open(path, O_RDONLY);
    if (fd < 0) return errno_to_vfs(errno);

    if (offset > 0 && lseek(fd, (off_t)offset, SEEK_SET) < 0) {
        close(fd);
        return VFS_EIO;
    }
    ssize_t n = read(fd, buf, count);
    close(fd);
    if (n < 0) return errno_to_vfs(errno);
    *rd = (uint32_t)n;
    return VFS_OK;
}

/* readlink */
int vfs_fs_readlink(const vfs_fh_t *fh, char *buf, uint32_t cap) {
    char rel[4096];
    if (!fh_relpath(fh, rel, sizeof(rel))) return VFS_ESTALE;

    char path[4096];
    build_path(path, sizeof(path), rel);

    ssize_t n = readlink(path, buf, cap - 1);
    if (n < 0) return errno_to_vfs(errno);
    buf[n] = '\0';
    return VFS_OK;
}

/* write */
int vfs_fs_write(const vfs_fh_t *fh, uint64_t offset,
                 const uint8_t *buf, uint32_t count, uint32_t *wr) {
    char rel[4096];
    if (!fh_relpath(fh, rel, sizeof(rel))) return VFS_ESTALE;

    char path[4096];
    build_path(path, sizeof(path), rel);

    int fd = open(path, O_WRONLY);
    if (fd < 0) return errno_to_vfs(errno);
    if (lseek(fd, (off_t)offset, SEEK_SET) < 0) { close(fd); return VFS_EIO; }
    ssize_t n = write(fd, buf, count);
    close(fd);
    if (n < 0) return errno_to_vfs(errno);
    *wr = (uint32_t)n;
    return VFS_OK;
}

/* create */
int vfs_fs_create(const vfs_fh_t *dir, const char *name, uint32_t mode,
                  vfs_fh_t *out, vfs_attrs_t *a) {
    char dir_rel[4096];
    if (!fh_relpath(dir, dir_rel, sizeof(dir_rel))) return VFS_ESTALE;

    char new_rel[4096];
    if (strcmp(dir_rel, "/") == 0)
        snprintf(new_rel, sizeof(new_rel), "/%s", name);
    else
        snprintf(new_rel, sizeof(new_rel), "%s/%s", dir_rel, name);

    char path[4096];
    build_path(path, sizeof(path), new_rel);

    int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, mode & 07777u);
    if (fd < 0) return errno_to_vfs(errno);
    close(fd);

    struct stat st;
    if (lstat(path, &st) != 0) return errno_to_vfs(errno);
    uint32_t fid = fs_table_alloc(new_rel);
    vfs_fh_set(out, VFS_FS_NODE, fid, name);
    stat_to_attrs(&st, a, fid);
    return VFS_OK;
}

/* remove */
int vfs_fs_remove(const vfs_fh_t *dir, const char *name) {
    char dir_rel[4096];
    if (!fh_relpath(dir, dir_rel, sizeof(dir_rel))) return VFS_ESTALE;

    char new_rel[4096];
    if (strcmp(dir_rel, "/") == 0)
        snprintf(new_rel, sizeof(new_rel), "/%s", name);
    else
        snprintf(new_rel, sizeof(new_rel), "%s/%s", dir_rel, name);

    char path[4096];
    build_path(path, sizeof(path), new_rel);

    if (unlink(path) != 0) return errno_to_vfs(errno);
    return VFS_OK;
}

/* mkdir */
int vfs_fs_mkdir(const vfs_fh_t *dir, const char *name, uint32_t mode,
                 vfs_fh_t *out, vfs_attrs_t *a) {
    char dir_rel[4096];
    if (!fh_relpath(dir, dir_rel, sizeof(dir_rel))) return VFS_ESTALE;

    char new_rel[4096];
    if (strcmp(dir_rel, "/") == 0)
        snprintf(new_rel, sizeof(new_rel), "/%s", name);
    else
        snprintf(new_rel, sizeof(new_rel), "%s/%s", dir_rel, name);

    char path[4096];
    build_path(path, sizeof(path), new_rel);

    if (mkdir(path, mode & 07777u) != 0) return errno_to_vfs(errno);

    struct stat st;
    if (lstat(path, &st) != 0) return errno_to_vfs(errno);
    uint32_t fid = fs_table_alloc(new_rel);
    vfs_fh_set(out, VFS_FS_NODE, fid, name);
    stat_to_attrs(&st, a, fid);
    return VFS_OK;
}

/* rmdir */
int vfs_fs_rmdir(const vfs_fh_t *dir, const char *name) {
    char dir_rel[4096];
    if (!fh_relpath(dir, dir_rel, sizeof(dir_rel))) return VFS_ESTALE;

    char new_rel[4096];
    if (strcmp(dir_rel, "/") == 0)
        snprintf(new_rel, sizeof(new_rel), "/%s", name);
    else
        snprintf(new_rel, sizeof(new_rel), "%s/%s", dir_rel, name);

    char path[4096];
    build_path(path, sizeof(path), new_rel);

    if (rmdir(path) != 0) return errno_to_vfs(errno);
    return VFS_OK;
}

/* rename */
int vfs_fs_rename(const vfs_fh_t *from_dir, const char *from_name,
                  const vfs_fh_t *to_dir, const char *to_name) {
    char from_rel[4096], to_rel[4096];
    if (!fh_relpath(from_dir, from_rel, sizeof(from_rel)) ||
        !fh_relpath(to_dir,   to_rel,   sizeof(to_rel))) return VFS_ESTALE;

    char src_rel[4096], dst_rel[4096];
    if (strcmp(from_rel, "/") == 0)
        snprintf(src_rel, sizeof(src_rel), "/%s", from_name);
    else
        snprintf(src_rel, sizeof(src_rel), "%s/%s", from_rel, from_name);
    if (strcmp(to_rel, "/") == 0)
        snprintf(dst_rel, sizeof(dst_rel), "/%s", to_name);
    else
        snprintf(dst_rel, sizeof(dst_rel), "%s/%s", to_rel, to_name);

    char src[4096], dst[4096];
    build_path(src, sizeof(src), src_rel);
    build_path(dst, sizeof(dst), dst_rel);

    if (rename(src, dst) != 0) return errno_to_vfs(errno);
    /* подвинуть привязку handle→путь, чтобы старый handle клиента после
     * rename указывал на новое имя, а не на исчезнувшее старое */
    fs_table_rename(src_rel, dst_rel);
    return VFS_OK;
}

/* setattr */
int vfs_fs_setattr(const vfs_fh_t *fh, const vfs_attrs_t *attrs, uint32_t mask) {
    char rel[4096];
    if (!fh_relpath(fh, rel, sizeof(rel))) return VFS_ESTALE;
    char path[4096];
    build_path(path, sizeof(path), rel);

    /* права */
    if (mask & 1u) {
        if (chmod(path, attrs->mode & 07777u) != 0)
            return errno_to_vfs(errno);
    }
    /* размер (обрезать файл) */
    if (mask & 2u) {
        if (truncate(path, (off_t)attrs->size) != 0)
            return errno_to_vfs(errno);
    }
    /* время доступа/модификации */
    if (mask & 4u) {
        struct utimbuf tb;
        tb.actime  = (time_t)attrs->atime_sec;
        tb.modtime = (time_t)attrs->mtime_sec;
        utime(path, &tb);
    }
    return VFS_OK;
}
