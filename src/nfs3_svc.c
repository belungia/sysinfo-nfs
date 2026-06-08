#include "nfs3_svc.h"
#include "vfs.h"
#include "xdr.h"
#include "rpc.h"
#include <string.h>
#include <stdlib.h>
#include <sys/statvfs.h>

/* номера процедур NFSv3 */
#define NFS3PROC_NULL       0
#define NFS3PROC_GETATTR    1
#define NFS3PROC_SETATTR    2
#define NFS3PROC_LOOKUP     3
#define NFS3PROC_ACCESS     4
#define NFS3PROC_READLINK   5
#define NFS3PROC_READ       6
#define NFS3PROC_WRITE      7
#define NFS3PROC_CREATE     8
#define NFS3PROC_MKDIR      9
#define NFS3PROC_SYMLINK   10
#define NFS3PROC_MKNOD     11
#define NFS3PROC_REMOVE    12
#define NFS3PROC_RMDIR     13
#define NFS3PROC_RENAME    14
#define NFS3PROC_LINK      15
#define NFS3PROC_READDIR   16
#define NFS3PROC_READDIRPLUS 17
#define NFS3PROC_FSSTAT    18
#define NFS3PROC_FSINFO    19
#define NFS3PROC_PATHCONF  20
#define NFS3PROC_COMMIT    21

/* коды ошибок NFS3 */
#define NFS3_OK           0
#define NFS3ERR_PERM      1
#define NFS3ERR_NOENT     2
#define NFS3ERR_IO        5
#define NFS3ERR_ACCES    13
#define NFS3ERR_EXIST    17
#define NFS3ERR_NOTDIR   20
#define NFS3ERR_ISDIR    21
#define NFS3ERR_NOSPC    28
#define NFS3ERR_ROFS     30
#define NFS3ERR_NAMETOOLONG 63
#define NFS3ERR_NOTEMPTY 66
#define NFS3ERR_STALE    70
#define NFS3ERR_BADHANDLE 10001

/* типы файла ftype3 в NFSv3 */
#define NF3REG   1
#define NF3DIR   2
#define NF3LNK   5

/* биты свойств ФС (FSF3) */
#define FSF3_LINK         0x0001
#define FSF3_SYMLINK      0x0002
#define FSF3_HOMOGENEOUS  0x0008
#define FSF3_CANSETTIME   0x0010

/* максимум данных на один запрос чтения/записи; надо оставить место под
 * заголовки RPC + fattr в буфере ответа на 64 КиБ, поэтому держим 32 КиБ */
#define NFS3_MAX_DATA 32768u
/* верификатор записи (8 байт, постоянный между запросами) */
static const uint8_t WRITE_VERF[8] = {0x53, 0x59, 0x53, 0x49, 0x4e, 0x46, 0x4f, 0x21};

/* упаковка/распаковка */

/* дескриптор NFSv3: переменной длины (opaque с префиксом длины) */
static void encode_fh3(xbuf_t *x, const vfs_fh_t *fh) {
    uint8_t raw[VFS_FH_SIZE];
    memset(raw, 0, sizeof(raw));
    memcpy(raw, fh, sizeof(*fh));
    xb_w_opaque(x, raw, VFS_FH_SIZE);
}
static void decode_fh3(xbuf_t *x, vfs_fh_t *fh) {
    uint8_t raw[VFS_FH_SIZE];
    memset(raw, 0, sizeof(raw));
    xb_r_opaque(x, raw, sizeof(raw));
    memcpy(fh, raw, sizeof(*fh));
}

/* кодирование fattr3 (полный набор атрибутов файла NFSv3) */
static void encode_fattr3(xbuf_t *x, const vfs_attrs_t *a) {
    uint32_t t = NF3REG;
    if      (a->ftype == 2) t = NF3DIR;
    else if (a->ftype == 5) t = NF3LNK;
    xb_w32(x, t);
    xb_w32(x, a->mode);
    xb_w32(x, a->nlink ? a->nlink : 1u);
    xb_w32(x, a->uid);
    xb_w32(x, a->gid);
    xb_w64(x, a->size);                  /* размер (uint64) */
    xb_w64(x, (a->size + 511u) & ~511u); /* занято места, округлили до 512 */
    xb_w32(x, 0); xb_w32(x, 0);         /* rdev (specdata3) */
    xb_w64(x, 1u);                       /* fsid */
    xb_w64(x, (uint64_t)a->fileid);      /* fileid */
    xb_w32(x, a->atime_sec);  xb_w32(x, a->atime_usec * 1000u);
    xb_w32(x, a->mtime_sec);  xb_w32(x, a->mtime_usec * 1000u);
    xb_w32(x, a->ctime_sec);  xb_w32(x, a->ctime_usec * 1000u);
}

/* post_op_attr: либо TRUE + fattr3, либо FALSE */
static void encode_post_op_attr(xbuf_t *x, const vfs_fh_t *fh) {
    vfs_attrs_t a;
    if (fh && vfs_getattr(fh, &a) == VFS_OK) {
        xb_w32(x, 1u);
        encode_fattr3(x, &a);
    } else {
        xb_w32(x, 0u);
    }
}

/* wcc_data: pre_op_attr=FALSE + post_op_attr */
static void encode_wcc_data(xbuf_t *x, const vfs_fh_t *fh) {
    xb_w32(x, 0u); /* pre_op_attr отсутствует */
    encode_post_op_attr(x, fh);
}

/* post_op_fh3: TRUE + fh либо FALSE */
static void encode_post_op_fh3(xbuf_t *x, const vfs_fh_t *fh) {
    if (fh) { xb_w32(x, 1u); encode_fh3(x, fh); }
    else    { xb_w32(x, 0u); }
}

/* распаковка sattr3: mode, uid, gid, size, atime, mtime */
typedef struct {
    int      set_mode;  uint32_t mode;
    int      set_uid;   uint32_t uid;
    int      set_gid;   uint32_t gid;
    int      set_size;  uint64_t size;
    int      set_atime; uint32_t atime_sec, atime_nsec;
    int      set_mtime; uint32_t mtime_sec, mtime_nsec;
} sattr3_t;

static void decode_sattr3(xbuf_t *x, sattr3_t *s) {
    memset(s, 0, sizeof(*s));
    /* mode */
    if (xb_r32(x)) { s->set_mode = 1; s->mode = xb_r32(x); }
    /* uid */
    if (xb_r32(x)) { s->set_uid  = 1; s->uid  = xb_r32(x); }
    /* gid */
    if (xb_r32(x)) { s->set_gid  = 1; s->gid  = xb_r32(x); }
    /* size */
    if (xb_r32(x)) { s->set_size = 1; s->size = xb_r64(x); }
    /* atime: значение 2 (SET_TO_CLIENT_TIME) - время задаёт клиент */
    uint32_t at = xb_r32(x);
    if (at == 2) { s->set_atime = 1; s->atime_sec = xb_r32(x); s->atime_nsec = xb_r32(x); }
    uint32_t mt = xb_r32(x);
    if (mt == 2) { s->set_mtime = 1; s->mtime_sec = xb_r32(x); s->mtime_nsec = xb_r32(x); }
}

static void apply_sattr3(const vfs_fh_t *fh, const sattr3_t *s) {
    vfs_attrs_t a;
    memset(&a, 0, sizeof(a));
    uint32_t mask = 0;
    if (s->set_mode) { a.mode = s->mode; mask |= 1u; }
    if (s->set_size) { a.size = s->size; mask |= 2u; }
    if (s->set_atime || s->set_mtime) {
        a.atime_sec = s->atime_sec; a.atime_usec = s->atime_nsec / 1000u;
        a.mtime_sec = s->mtime_sec; a.mtime_usec = s->mtime_nsec / 1000u;
        mask |= 4u;
    }
    if (mask) vfs_setattr(fh, &a, mask);
}

/* обработчики процедур */

static void h3_getattr(xbuf_t *in, xbuf_t *out, uint32_t xid) {
    vfs_fh_t fh;
    decode_fh3(in, &fh);
    if (!xbuf_ok(in)) { rpc_reply_garbage(out, xid); return; }

    vfs_attrs_t a;
    int err = vfs_getattr(&fh, &a);
    rpc_reply_accepted(out, xid);
    xb_w32(out, (uint32_t)err);
    if (err == VFS_OK) encode_fattr3(out, &a);
}

static void h3_setattr(xbuf_t *in, xbuf_t *out, uint32_t xid) {
    vfs_fh_t fh;
    decode_fh3(in, &fh);
    sattr3_t sa;
    decode_sattr3(in, &sa);
    /* guard - необязательная проверка (bool) */
    uint32_t guard = xb_r32(in);
    if (guard) { xb_r32(in); xb_r32(in); } /* проверку ctime пропускаем */
    if (!xbuf_ok(in)) { rpc_reply_garbage(out, xid); return; }

    apply_sattr3(&fh, &sa);
    vfs_attrs_t a;
    int err = vfs_getattr(&fh, &a);
    rpc_reply_accepted(out, xid);
    xb_w32(out, (uint32_t)err);
    encode_wcc_data(out, err == VFS_OK ? &fh : NULL);
}

static void h3_lookup(xbuf_t *in, xbuf_t *out, uint32_t xid) {
    vfs_fh_t dir_fh;
    decode_fh3(in, &dir_fh);
    char name[256];
    xb_r_str(in, name, sizeof(name));
    if (!xbuf_ok(in)) { rpc_reply_garbage(out, xid); return; }

    vfs_fh_t file_fh;
    vfs_attrs_t file_a;
    int err = vfs_lookup(&dir_fh, name, &file_fh, &file_a);

    rpc_reply_accepted(out, xid);
    xb_w32(out, (uint32_t)err);
    if (err == VFS_OK) {
        encode_fh3(out, &file_fh);
        xb_w32(out, 1u); encode_fattr3(out, &file_a); /* атрибуты объекта */
        encode_post_op_attr(out, &dir_fh);             /* атрибуты каталога */
    } else {
        encode_post_op_attr(out, &dir_fh);
    }
}

static void h3_access(xbuf_t *in, xbuf_t *out, uint32_t xid) {
    vfs_fh_t fh;
    decode_fh3(in, &fh);
    uint32_t access_req = xb_r32(in);
    if (!xbuf_ok(in)) { rpc_reply_garbage(out, xid); return; }
    (void)access_req;

    rpc_reply_accepted(out, xid);
    xb_w32(out, NFS3_OK);
    encode_post_op_attr(out, &fh);
    /* разрешаем всё, что запросили */
    xb_w32(out, access_req & 0x3fu);
}

static void h3_read(xbuf_t *in, xbuf_t *out, uint32_t xid) {
    vfs_fh_t fh;
    decode_fh3(in, &fh);
    uint64_t offset = xb_r64(in);
    uint32_t count  = xb_r32(in);
    if (!xbuf_ok(in)) { rpc_reply_garbage(out, xid); return; }

    if (count > NFS3_MAX_DATA) count = NFS3_MAX_DATA;

    uint8_t *buf = malloc(count);
    if (!buf) {
        rpc_reply_accepted(out, xid);
        xb_w32(out, NFS3ERR_IO);
        encode_post_op_attr(out, NULL);
        return;
    }

    uint32_t rd = 0;
    int err = vfs_read(&fh, offset, count, buf, &rd);

    vfs_attrs_t a;
    int ga = vfs_getattr(&fh, &a);

    rpc_reply_accepted(out, xid);
    xb_w32(out, (uint32_t)err);
    if (ga == VFS_OK) { xb_w32(out, 1u); encode_fattr3(out, &a); }
    else               { xb_w32(out, 0u); }

    if (err == VFS_OK) {
        /* EOF, если вернули меньше запрошенного (у виртуальных файлов размер
         * динамический и может не совпадать с атрибутом) или дошли до конца */
        uint32_t eof = (rd < count || offset + rd >= a.size) ? 1u : 0u;
        xb_w32(out, rd);           /* сколько реально прочитали */
        xb_w32(out, eof);          /* флаг конца файла */
        xb_w_opaque(out, buf, rd); /* данные */
    }
    free(buf);
}

static void h3_write(xbuf_t *in, xbuf_t *out, uint32_t xid) {
    vfs_fh_t fh;
    decode_fh3(in, &fh);
    uint64_t offset = xb_r64(in);
    uint32_t count  = xb_r32(in);
    xb_r32(in); /* режим stable - у нас запись всегда синхронная */
    if (!xbuf_ok(in)) { rpc_reply_garbage(out, xid); return; }

    uint32_t data_len = xb_r32(in);
    uint32_t padded   = (data_len + 3u) & ~3u;
    const uint8_t *data = in->data + in->pos;
    if (in->pos + padded > in->cap) { rpc_reply_garbage(out, xid); return; }
    in->pos += padded;
    (void)count;

    uint32_t wr = 0;
    int err = vfs_write(&fh, offset, data, data_len, &wr);

    rpc_reply_accepted(out, xid);
    xb_w32(out, (uint32_t)err);
    encode_wcc_data(out, &fh);
    if (err == VFS_OK) {
        xb_w32(out, wr);       /* сколько записали */
        xb_w32(out, 2u);       /* FILE_SYNC - данные на диске */
        xb_w_fixed(out, WRITE_VERF, 8); /* верификатор записи */
    }
}

static void h3_create(xbuf_t *in, xbuf_t *out, uint32_t xid) {
    vfs_fh_t dir_fh;
    decode_fh3(in, &dir_fh);
    char name[256];
    xb_r_str(in, name, sizeof(name));
    uint32_t createhow = xb_r32(in); /* 0=UNCHECKED, 1=GUARDED, 2=EXCLUSIVE */
    sattr3_t sa;
    if (createhow != 2) decode_sattr3(in, &sa);
    else { /* exclusive: 8-байтный верификатор, пропускаем */ xb_r32(in); xb_r32(in); memset(&sa, 0, sizeof(sa)); }
    if (!xbuf_ok(in)) { rpc_reply_garbage(out, xid); return; }

    uint32_t mode = sa.set_mode ? (sa.mode & 07777u) : 0644u;
    vfs_fh_t new_fh;
    vfs_attrs_t na;
    int err = vfs_create(&dir_fh, name, mode, &new_fh, &na);

    rpc_reply_accepted(out, xid);
    xb_w32(out, (uint32_t)err);
    if (err == VFS_OK) {
        encode_post_op_fh3(out, &new_fh);
        xb_w32(out, 1u); encode_fattr3(out, &na);
    }
    encode_wcc_data(out, &dir_fh);
}

static void h3_mkdir(xbuf_t *in, xbuf_t *out, uint32_t xid) {
    vfs_fh_t dir_fh;
    decode_fh3(in, &dir_fh);
    char name[256];
    xb_r_str(in, name, sizeof(name));
    sattr3_t sa;
    decode_sattr3(in, &sa);
    if (!xbuf_ok(in)) { rpc_reply_garbage(out, xid); return; }

    uint32_t mode = sa.set_mode ? (sa.mode & 07777u) : 0755u;
    vfs_fh_t new_fh;
    vfs_attrs_t na;
    int err = vfs_mkdir(&dir_fh, name, mode, &new_fh, &na);

    rpc_reply_accepted(out, xid);
    xb_w32(out, (uint32_t)err);
    if (err == VFS_OK) {
        encode_post_op_fh3(out, &new_fh);
        xb_w32(out, 1u); encode_fattr3(out, &na);
    }
    encode_wcc_data(out, &dir_fh);
}

static void h3_remove(xbuf_t *in, xbuf_t *out, uint32_t xid) {
    vfs_fh_t dir_fh;
    decode_fh3(in, &dir_fh);
    char name[256];
    xb_r_str(in, name, sizeof(name));
    if (!xbuf_ok(in)) { rpc_reply_garbage(out, xid); return; }

    int err = vfs_remove(&dir_fh, name);
    rpc_reply_accepted(out, xid);
    xb_w32(out, (uint32_t)err);
    encode_wcc_data(out, &dir_fh);
}

static void h3_rmdir(xbuf_t *in, xbuf_t *out, uint32_t xid) {
    vfs_fh_t dir_fh;
    decode_fh3(in, &dir_fh);
    char name[256];
    xb_r_str(in, name, sizeof(name));
    if (!xbuf_ok(in)) { rpc_reply_garbage(out, xid); return; }

    int err = vfs_rmdir(&dir_fh, name);
    rpc_reply_accepted(out, xid);
    xb_w32(out, (uint32_t)err);
    encode_wcc_data(out, &dir_fh);
}

static void h3_rename(xbuf_t *in, xbuf_t *out, uint32_t xid) {
    vfs_fh_t from_dir, to_dir;
    char from_name[256], to_name[256];
    decode_fh3(in, &from_dir);
    xb_r_str(in, from_name, sizeof(from_name));
    decode_fh3(in, &to_dir);
    xb_r_str(in, to_name, sizeof(to_name));
    if (!xbuf_ok(in)) { rpc_reply_garbage(out, xid); return; }

    int err = vfs_rename(&from_dir, from_name, &to_dir, to_name);
    rpc_reply_accepted(out, xid);
    xb_w32(out, (uint32_t)err);
    encode_wcc_data(out, &from_dir);
    encode_wcc_data(out, &to_dir);
}

static void h3_readdir(xbuf_t *in, xbuf_t *out, uint32_t xid) {
    vfs_fh_t fh;
    decode_fh3(in, &fh);
    uint64_t cookie     = xb_r64(in);
    /* cookieverf (8 байт) */
    xb_r32(in); xb_r32(in);
    uint32_t count = xb_r32(in);
    if (!xbuf_ok(in)) { rpc_reply_garbage(out, xid); return; }
    (void)count;

    vfs_dirent_t ents[512];
    int num = 0, eof = 0;
    int err = vfs_readdir(&fh, (uint32_t)cookie, ents, 512, &num, &eof);

    rpc_reply_accepted(out, xid);
    xb_w32(out, (uint32_t)err);
    if (err != VFS_OK) { encode_post_op_attr(out, NULL); return; }
    encode_post_op_attr(out, &fh);
    /* cookieverf в ответе */
    xb_w32(out, 0u); xb_w32(out, 0u);

    for (int i = 0; i < num; i++) {
        xb_w32(out, 1u);                    /* запись есть */
        xb_w64(out, (uint64_t)ents[i].fileid);
        xb_w_str(out, ents[i].name);
        xb_w64(out, (uint64_t)(cookie + (uint32_t)i + 1u)); /* следующий cookie */
    }
    xb_w32(out, 0u);       /* конец списка */
    xb_w32(out, eof ? 1u : 0u);
}

static void h3_readdirplus(xbuf_t *in, xbuf_t *out, uint32_t xid) {
    vfs_fh_t dir_fh;
    decode_fh3(in, &dir_fh);
    uint64_t cookie = xb_r64(in);
    /* cookieverf (8 байт) */
    xb_r32(in); xb_r32(in);
    uint32_t dircount  = xb_r32(in);
    uint32_t maxcount  = xb_r32(in);
    if (!xbuf_ok(in)) { rpc_reply_garbage(out, xid); return; }
    (void)dircount; (void)maxcount;

    vfs_dirent_t ents[256];
    int num = 0, eof = 0;
    int err = vfs_readdir(&dir_fh, (uint32_t)cookie, ents, 256, &num, &eof);

    rpc_reply_accepted(out, xid);
    xb_w32(out, (uint32_t)err);
    if (err != VFS_OK) { encode_post_op_attr(out, NULL); return; }
    encode_post_op_attr(out, &dir_fh);
    /* cookieverf в ответе */
    xb_w32(out, 0u); xb_w32(out, 0u);

    for (int i = 0; i < num; i++) {
        xb_w32(out, 1u);                         /* запись есть */
        xb_w64(out, (uint64_t)ents[i].fileid);
        xb_w_str(out, ents[i].name);
        xb_w64(out, (uint64_t)(cookie + (uint32_t)i + 1u)); /* следующий cookie */

        /* для readdirplus сразу прикладываем атрибуты - делаем lookup */
        vfs_fh_t child_fh;
        vfs_attrs_t child_a;
        int lerr = vfs_lookup(&dir_fh, ents[i].name, &child_fh, &child_a);
        if (lerr == VFS_OK) {
            xb_w32(out, 1u); encode_fattr3(out, &child_a);
            encode_post_op_fh3(out, &child_fh);
        } else {
            xb_w32(out, 0u); /* атрибутов нет */
            xb_w32(out, 0u); /* дескриптора нет */
        }
    }
    xb_w32(out, 0u);            /* конец списка */
    xb_w32(out, eof ? 1u : 0u);
}

static void h3_fsstat(xbuf_t *in, xbuf_t *out, uint32_t xid) {
    vfs_fh_t fh;
    decode_fh3(in, &fh);
    if (!xbuf_ok(in)) { rpc_reply_garbage(out, xid); return; }

    struct statvfs sv;
    if (statvfs("/", &sv) != 0) {
        sv.f_frsize = 4096; sv.f_blocks = 1000000;
        sv.f_bfree  = 500000; sv.f_bavail = 500000;
        sv.f_files  = 1000000; sv.f_ffree = 500000; sv.f_favail = 500000;
    }

    rpc_reply_accepted(out, xid);
    xb_w32(out, NFS3_OK);
    encode_post_op_attr(out, &fh);
    xb_w64(out, (uint64_t)sv.f_frsize * sv.f_blocks);  /* всего байт */
    xb_w64(out, (uint64_t)sv.f_frsize * sv.f_bfree);   /* свободно байт */
    xb_w64(out, (uint64_t)sv.f_frsize * sv.f_bavail);  /* доступно байт */
    xb_w64(out, (uint64_t)sv.f_files);                 /* всего inode */
    xb_w64(out, (uint64_t)sv.f_ffree);                 /* свободно inode */
    xb_w64(out, (uint64_t)sv.f_favail);                /* доступно inode */
    xb_w32(out, 0u);                                   /* invarsec */
}

static void h3_fsinfo(xbuf_t *in, xbuf_t *out, uint32_t xid) {
    vfs_fh_t fh;
    decode_fh3(in, &fh);
    if (!xbuf_ok(in)) { rpc_reply_garbage(out, xid); return; }

    rpc_reply_accepted(out, xid);
    xb_w32(out, NFS3_OK);
    encode_post_op_attr(out, &fh);
    xb_w32(out, NFS3_MAX_DATA);  /* макс. чтение */
    xb_w32(out, NFS3_MAX_DATA);  /* предпочт. чтение */
    xb_w32(out, 4096u);           /* кратность чтения */
    xb_w32(out, NFS3_MAX_DATA);  /* макс. запись */
    xb_w32(out, NFS3_MAX_DATA);  /* предпочт. запись */
    xb_w32(out, 4096u);           /* кратность записи */
    xb_w32(out, 65536u);          /* предпочт. размер для readdir */
    xb_w64(out, (uint64_t)0x7fffffffffffffffull); /* макс. размер файла */
    xb_w32(out, 1u); xb_w32(out, 0u); /* шаг времени: 1 секунда */
    xb_w32(out, FSF3_HOMOGENEOUS | FSF3_CANSETTIME); /* свойства ФС */
}

static void h3_pathconf(xbuf_t *in, xbuf_t *out, uint32_t xid) {
    vfs_fh_t fh;
    decode_fh3(in, &fh);
    if (!xbuf_ok(in)) { rpc_reply_garbage(out, xid); return; }

    rpc_reply_accepted(out, xid);
    xb_w32(out, NFS3_OK);
    encode_post_op_attr(out, &fh);
    xb_w32(out, 0u);    /* макс. число жёстких ссылок */
    xb_w32(out, 255u);  /* макс. длина имени */
    xb_w32(out, 1u);    /* имена не обрезаются */
    xb_w32(out, 0u);    /* chown без ограничений */
    xb_w32(out, 0u);    /* регистр имён важен */
    xb_w32(out, 1u);    /* регистр сохраняется */
}

static void h3_commit(xbuf_t *in, xbuf_t *out, uint32_t xid) {
    vfs_fh_t fh;
    decode_fh3(in, &fh);
    xb_r64(in); /* offset */
    xb_r32(in); /* count */
    if (!xbuf_ok(in)) { rpc_reply_garbage(out, xid); return; }

    rpc_reply_accepted(out, xid);
    xb_w32(out, NFS3_OK);
    encode_wcc_data(out, &fh);
    xb_w_fixed(out, WRITE_VERF, 8);
}

static void h3_readlink(xbuf_t *in, xbuf_t *out, uint32_t xid) {
    vfs_fh_t fh;
    decode_fh3(in, &fh);
    if (!xbuf_ok(in)) { rpc_reply_garbage(out, xid); return; }

    char target[4096];
    int err = vfs_readlink(&fh, target, sizeof(target));

    rpc_reply_accepted(out, xid);
    xb_w32(out, (uint32_t)err);
    encode_post_op_attr(out, &fh);       /* атрибуты симлинка */
    if (err == VFS_OK)
        xb_w_str(out, target);           /* путь, куда указывает ссылка */
}

/* главный диспетчер NFSv3 */
uint32_t nfs3_handle(const rpc_call_t *call,
                     const uint8_t *in_buf, uint32_t in_len,
                     uint8_t *out_buf, uint32_t out_cap) {
    xbuf_t out;
    xbuf_init_w(&out, out_buf, out_cap);

    xbuf_t in;
    xbuf_init_r(&in, (uint8_t*)in_buf + call->args_off,
                in_len - call->args_off);

    switch (call->proc) {
    case NFS3PROC_NULL:
        rpc_reply_accepted(&out, call->xid);
        break;
    case NFS3PROC_GETATTR:     h3_getattr(&in, &out, call->xid); break;
    case NFS3PROC_SETATTR:     h3_setattr(&in, &out, call->xid); break;
    case NFS3PROC_LOOKUP:      h3_lookup(&in, &out, call->xid); break;
    case NFS3PROC_ACCESS:      h3_access(&in, &out, call->xid); break;
    case NFS3PROC_READ:        h3_read(&in, &out, call->xid); break;
    case NFS3PROC_WRITE:       h3_write(&in, &out, call->xid); break;
    case NFS3PROC_CREATE:      h3_create(&in, &out, call->xid); break;
    case NFS3PROC_MKDIR:       h3_mkdir(&in, &out, call->xid); break;
    case NFS3PROC_REMOVE:      h3_remove(&in, &out, call->xid); break;
    case NFS3PROC_RMDIR:       h3_rmdir(&in, &out, call->xid); break;
    case NFS3PROC_RENAME:      h3_rename(&in, &out, call->xid); break;
    case NFS3PROC_READDIR:     h3_readdir(&in, &out, call->xid); break;
    case NFS3PROC_READDIRPLUS: h3_readdirplus(&in, &out, call->xid); break;
    case NFS3PROC_FSSTAT:      h3_fsstat(&in, &out, call->xid); break;
    case NFS3PROC_FSINFO:      h3_fsinfo(&in, &out, call->xid); break;
    case NFS3PROC_PATHCONF:    h3_pathconf(&in, &out, call->xid); break;
    case NFS3PROC_COMMIT:      h3_commit(&in, &out, call->xid); break;
    case NFS3PROC_READLINK:    h3_readlink(&in, &out, call->xid); break;
    case NFS3PROC_SYMLINK:
    case NFS3PROC_MKNOD:
    case NFS3PROC_LINK:
        rpc_reply_accepted(&out, call->xid);
        xb_w32(&out, NFS3ERR_ROFS);
        break;
    default:
        rpc_reply_proc_unavail(&out, call->xid);
        break;
    }

    return xbuf_ok(&out) ? out.pos : 0;
}
