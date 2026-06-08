#pragma once
#include <stdint.h>
#include <sys/types.h>
#include <time.h>

/* дескриптор файла (file handle), ровно 32 байта = NFS_FHSIZE */
#define VFS_FH_SIZE 32

typedef enum {
    VFS_NONE      = 0,
    VFS_ROOT      = 1,  /* /                */
    VFS_FS_DIR    = 2,  /* /fs              */
    VFS_FS_NODE   = 3,  /* /fs/...          */
    VFS_PROC_DIR  = 4,  /* /processes       */
    VFS_PROC_FILE = 5,  /* /processes/<pid> */
    VFS_USER_DIR  = 6,  /* /users           */
    VFS_USER_FILE = 7,  /* /users/<name>    */
    VFS_SESS_DIR  = 8,  /* /sessions        */
    VFS_SESS_FILE = 9,  /* /sessions/<name> */
} vfs_type_t;

typedef struct {
    uint32_t type;       /* vfs_type_t */
    uint32_t fileid;     /* уникальный номер inode */
    char     name[24];   /* идентификатор: PID / имя пользователя / кусок пути */
} vfs_fh_t;

/* проверка размера на этапе компиляции */
typedef char _vfs_fh_size_check[(sizeof(vfs_fh_t) == VFS_FH_SIZE) ? 1 : -1];

/* атрибуты файла */
typedef struct {
    uint32_t ftype;   /* 1=REG, 2=DIR, 5=LNK */
    uint32_t mode;
    uint32_t nlink;
    uint32_t uid;
    uint32_t gid;
    uint64_t size;
    uint32_t fileid;
    uint32_t atime_sec, atime_usec;
    uint32_t mtime_sec, mtime_usec;
    uint32_t ctime_sec, ctime_usec;
} vfs_attrs_t;

/* запись каталога */
#define VFS_NAMELEN 256
typedef struct {
    char     name[VFS_NAMELEN];
    uint32_t fileid;
} vfs_dirent_t;

/* коды ошибок (значения совпадают с nfsstat) */
#define VFS_OK          0
#define VFS_EPERM       1
#define VFS_ENOENT      2
#define VFS_EIO         5
#define VFS_EACCES      13
#define VFS_EINVAL      22
#define VFS_EEXIST      17
#define VFS_ENOTDIR     20
#define VFS_EISDIR      21
#define VFS_EFBIG       27
#define VFS_ENOSPC      28
#define VFS_EROFS       30
#define VFS_ENAMETOOLONG 63
#define VFS_ENOTEMPTY   66
#define VFS_ESTALE      70

/* указатель на конфиг (выставляется в main.c) */
typedef struct server_config server_config_t;
extern server_config_t *g_cfg;

/* операции VFS */

/* инициализация, вызывается один раз при старте */
void vfs_init(void);

int vfs_getattr(const vfs_fh_t *fh, vfs_attrs_t *attrs);

int vfs_lookup(const vfs_fh_t *dir, const char *name,
               vfs_fh_t *out_fh, vfs_attrs_t *out_attrs);

int vfs_read(const vfs_fh_t *fh, uint64_t offset, uint32_t count,
             uint8_t *buf, uint32_t *bytes_read);

/* прочитать цель симлинка в buf (с завершающим нулём) */
int vfs_readlink(const vfs_fh_t *fh, char *buf, uint32_t cap);

/* readdir: cookie - индекс следующей записи (0 = с начала);
 * заполняет не больше max_ents записей, ставит *eof=1, когда записей больше нет */
int vfs_readdir(const vfs_fh_t *dir, uint32_t cookie,
                vfs_dirent_t *entries, int max_ents,
                int *num_ents, int *eof);

/* операции записи (доп. задание) */
int vfs_write(const vfs_fh_t *fh, uint64_t offset,
              const uint8_t *buf, uint32_t count, uint32_t *written);
int vfs_create(const vfs_fh_t *dir, const char *name, uint32_t mode,
               vfs_fh_t *out_fh, vfs_attrs_t *out_attrs);
int vfs_remove(const vfs_fh_t *dir, const char *name);
int vfs_mkdir(const vfs_fh_t *dir, const char *name, uint32_t mode,
              vfs_fh_t *out_fh, vfs_attrs_t *out_attrs);
int vfs_rmdir(const vfs_fh_t *dir, const char *name);
int vfs_rename(const vfs_fh_t *from_dir, const char *from_name,
               const vfs_fh_t *to_dir, const char *to_name);
int vfs_setattr(const vfs_fh_t *fh, const vfs_attrs_t *attrs, uint32_t mask);

/* вспомогательные функции для модулей vfs_*.c */

/* заполнить fh типом, fileid и именем */
static inline void vfs_fh_set(vfs_fh_t *fh, vfs_type_t t,
                               uint32_t fileid, const char *name) {
    fh->type   = (uint32_t)t;
    fh->fileid = fileid;
    if (name) {
        __builtin_strncpy(fh->name, name, sizeof(fh->name) - 1);
        fh->name[sizeof(fh->name) - 1] = '\0';
    } else {
        fh->name[0] = '\0';
    }
}

/* хеш djb2 - для генерации номеров inode */
static inline uint32_t vfs_hash(const char *s) {
    uint32_t h = 5381;
    while (*s) h = ((h << 5) + h) ^ (uint8_t)*s++;
    return h;
}

/* точки входа в подмодули */
int  vfs_proc_getattr (const vfs_fh_t *fh, vfs_attrs_t *a);
int  vfs_proc_lookup  (const char *name, vfs_fh_t *out, vfs_attrs_t *a);
int  vfs_proc_readdir (uint32_t cookie, vfs_dirent_t *ents, int max, int *num, int *eof);
int  vfs_proc_read    (const vfs_fh_t *fh, uint64_t off, uint32_t cnt, uint8_t *buf, uint32_t *rd);
int  vfs_proc_write   (const vfs_fh_t *fh, const char *data, uint32_t len); /* доп.: spawn/kill */
int  vfs_proc_create  (const char *name, uint32_t mode, vfs_fh_t *out, vfs_attrs_t *a);

int  vfs_users_getattr (const vfs_fh_t *fh, vfs_attrs_t *a);
int  vfs_users_lookup  (const char *name, vfs_fh_t *out, vfs_attrs_t *a);
int  vfs_users_readdir (uint32_t cookie, vfs_dirent_t *ents, int max, int *num, int *eof);
int  vfs_users_read    (const vfs_fh_t *fh, uint64_t off, uint32_t cnt, uint8_t *buf, uint32_t *rd);

int  vfs_sess_getattr  (const vfs_fh_t *fh, vfs_attrs_t *a);
int  vfs_sess_lookup   (const char *name, vfs_fh_t *out, vfs_attrs_t *a);
int  vfs_sess_readdir  (uint32_t cookie, vfs_dirent_t *ents, int max, int *num, int *eof);
int  vfs_sess_read     (const vfs_fh_t *fh, uint64_t off, uint32_t cnt, uint8_t *buf, uint32_t *rd);

int  vfs_fs_getattr  (const vfs_fh_t *fh, vfs_attrs_t *a);
int  vfs_fs_lookup   (const vfs_fh_t *dir, const char *name, vfs_fh_t *out, vfs_attrs_t *a);
int  vfs_fs_readdir  (const vfs_fh_t *dir, uint32_t cookie, vfs_dirent_t *ents, int max, int *num, int *eof);
int  vfs_fs_read     (const vfs_fh_t *fh, uint64_t off, uint32_t cnt, uint8_t *buf, uint32_t *rd);
int  vfs_fs_readlink (const vfs_fh_t *fh, char *buf, uint32_t cap);
int  vfs_fs_write    (const vfs_fh_t *fh, uint64_t off, const uint8_t *buf, uint32_t cnt, uint32_t *wr);
int  vfs_fs_create   (const vfs_fh_t *dir, const char *name, uint32_t mode, vfs_fh_t *out, vfs_attrs_t *a);
int  vfs_fs_remove   (const vfs_fh_t *dir, const char *name);
int  vfs_fs_mkdir    (const vfs_fh_t *dir, const char *name, uint32_t mode, vfs_fh_t *out, vfs_attrs_t *a);
int  vfs_fs_rmdir    (const vfs_fh_t *dir, const char *name);
int  vfs_fs_rename   (const vfs_fh_t *from_dir, const char *from_name,
                      const vfs_fh_t *to_dir, const char *to_name);
int  vfs_fs_setattr  (const vfs_fh_t *fh, const vfs_attrs_t *attrs, uint32_t mask);

/* таблица дескрипторов для /fs (используется в vfs_fs.c) */
#define FS_TABLE_SIZE 8192

typedef struct {
    uint32_t fileid;
    char     path[4096];  /* путь относительно fs.root */
    int      valid;
} fs_node_t;

extern fs_node_t   g_fs_table[];
extern uint32_t    g_fs_next_id;
extern int         g_fs_mutex_init;
#include <pthread.h>
extern pthread_mutex_t g_fs_table_lock;

uint32_t    fs_table_alloc(const char *relpath);
int         fs_table_path (uint32_t fileid, char *out, size_t cap);
void        fs_table_rename(const char *old_rel, const char *new_rel);
