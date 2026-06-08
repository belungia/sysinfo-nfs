#include "nfs_svc.h"
#include "nfs3_svc.h"
#include "vfs.h"
#include "xdr.h"
#include "rpc.h"
#include <string.h>
#include <stdlib.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <time.h>

/* номера процедур NFS v2 */
#define NFSPROC_NULL       0
#define NFSPROC_GETATTR    1
#define NFSPROC_SETATTR    2
#define NFSPROC_ROOT       3
#define NFSPROC_LOOKUP     4
#define NFSPROC_READLINK   5
#define NFSPROC_READ       6
#define NFSPROC_WRITECACHE 7
#define NFSPROC_WRITE      8
#define NFSPROC_CREATE     9
#define NFSPROC_REMOVE    10
#define NFSPROC_RENAME    11
#define NFSPROC_LINK      12
#define NFSPROC_SYMLINK   13
#define NFSPROC_MKDIR     14
#define NFSPROC_RMDIR     15
#define NFSPROC_READDIR   16
#define NFSPROC_STATFS    17

/* коды ошибок NFS */
#define NFS_OK        0
#define NFSERR_PERM   1
#define NFSERR_NOENT  2
#define NFSERR_IO     5
#define NFSERR_ACCES  13

/* типы файла для поля fattr.type в NFSv2 */
#define NFNON  0
#define NFREG  1
#define NFDIR  2
#define NFLNK  5

#define FH_SIZE 32
#define MAX_READ_DATA 8192u

/* упаковка/распаковка */

static void encode_fh(xbuf_t *x, const vfs_fh_t *fh) {
    /* opaque фиксированной длины 32 байта, без префикса длины */
    uint8_t raw[FH_SIZE];
    memset(raw, 0, FH_SIZE);
    memcpy(raw, fh, sizeof(*fh));
    xb_w_fixed(x, raw, FH_SIZE);
}

static void decode_fh(xbuf_t *x, vfs_fh_t *fh) {
    uint8_t raw[FH_SIZE];
    memset(raw, 0, sizeof(raw));
    xb_r_fixed(x, raw, FH_SIZE);
    memcpy(fh, raw, sizeof(*fh));
}

/* vfs_attrs_t → NFS fattr (17 полей uint32) */
static void encode_fattr(xbuf_t *x, const vfs_attrs_t *a) {
    /* тип */
    uint32_t t = NFNON;
    if      (a->ftype == 1) t = NFREG;
    else if (a->ftype == 2) t = NFDIR;
    else if (a->ftype == 5) t = NFLNK;
    xb_w32(x, t);
    xb_w32(x, a->mode);
    xb_w32(x, a->nlink ? a->nlink : 1);
    xb_w32(x, a->uid);
    xb_w32(x, a->gid);
    /* размер: в NFSv2 только младшие 32 бита */
    xb_w32(x, (uint32_t)a->size);
    xb_w32(x, 4096);               /* размер блока */
    xb_w32(x, 0);                  /* rdev */
    xb_w32(x, (uint32_t)((a->size + 511) / 512)); /* число блоков */
    xb_w32(x, 1);                  /* fsid */
    xb_w32(x, a->fileid);
    xb_w32(x, a->atime_sec);  xb_w32(x, a->atime_usec);
    xb_w32(x, a->mtime_sec);  xb_w32(x, a->mtime_usec);
    xb_w32(x, a->ctime_sec);  xb_w32(x, a->ctime_usec);
}

/* обработчики процедур */

static void handle_null(xbuf_t *out, uint32_t xid) {
    rpc_reply_accepted(out, xid);
}

static void handle_getattr(xbuf_t *in, xbuf_t *out, uint32_t xid) {
    vfs_fh_t fh;
    decode_fh(in, &fh);
    if (!xbuf_ok(in)) { rpc_reply_garbage(out, xid); return; }

    vfs_attrs_t attrs;
    int err = vfs_getattr(&fh, &attrs);
    rpc_reply_accepted(out, xid);
    xb_w32(out, (uint32_t)err);
    if (err == VFS_OK) encode_fattr(out, &attrs);
}

static void handle_setattr(xbuf_t *in, xbuf_t *out, uint32_t xid) {
    vfs_fh_t fh;
    decode_fh(in, &fh);
    /* sattr: mode, uid, gid, size, atime(сек+мксек), mtime(сек+мксек) */
    uint32_t mode  = xb_r32(in);
    uint32_t uid   = xb_r32(in);
    uint32_t gid   = xb_r32(in);
    uint32_t size  = xb_r32(in);
    uint32_t atime_s = xb_r32(in), atime_us = xb_r32(in);
    uint32_t mtime_s = xb_r32(in), mtime_us = xb_r32(in);
    if (!xbuf_ok(in)) { rpc_reply_garbage(out, xid); return; }

    vfs_attrs_t a;
    memset(&a, 0, sizeof(a));
    a.mode = mode; a.uid = uid; a.gid = gid;
    a.size = size;
    a.atime_sec = atime_s; a.atime_usec = atime_us;
    a.mtime_sec = mtime_s; a.mtime_usec = mtime_us;

    /* в NFSv2 значение 0xffffffff означает "не менять это поле" */
    uint32_t mask = 0;
    if (mode != 0xffffffffu) mask |= 1u;
    if (size != 0xffffffffu) mask |= 2u;
    if (atime_s != 0xffffffffu) mask |= 4u;

    int err = vfs_setattr(&fh, &a, mask);

    vfs_attrs_t cur;
    if (err == VFS_OK) vfs_getattr(&fh, &cur);

    rpc_reply_accepted(out, xid);
    xb_w32(out, (uint32_t)err);
    if (err == VFS_OK) encode_fattr(out, &cur);
}

static void handle_lookup(xbuf_t *in, xbuf_t *out, uint32_t xid) {
    vfs_fh_t dir_fh;
    decode_fh(in, &dir_fh);
    char name[256];
    xb_r_str(in, name, sizeof(name));
    if (!xbuf_ok(in)) { rpc_reply_garbage(out, xid); return; }

    vfs_fh_t file_fh;
    vfs_attrs_t attrs;
    int err = vfs_lookup(&dir_fh, name, &file_fh, &attrs);

    rpc_reply_accepted(out, xid);
    xb_w32(out, (uint32_t)err);
    if (err == VFS_OK) {
        encode_fh(out, &file_fh);
        encode_fattr(out, &attrs);
    }
}

static void handle_read(xbuf_t *in, xbuf_t *out, uint32_t xid) {
    vfs_fh_t fh;
    decode_fh(in, &fh);
    uint32_t offset = xb_r32(in);
    uint32_t count  = xb_r32(in);
    xb_r32(in); /* totalcount, не используем */
    if (!xbuf_ok(in)) { rpc_reply_garbage(out, xid); return; }

    if (count > MAX_READ_DATA) count = MAX_READ_DATA;

    uint8_t *buf = malloc(count);
    if (!buf) { rpc_reply_accepted(out, xid); xb_w32(out, NFSERR_IO); return; }

    uint32_t rd = 0;
    int err = vfs_read(&fh, offset, count, buf, &rd);

    rpc_reply_accepted(out, xid);
    xb_w32(out, (uint32_t)err);
    if (err == VFS_OK) {
        /* возвращаем актуальные атрибуты */
        vfs_attrs_t attrs;
        vfs_getattr(&fh, &attrs);
        encode_fattr(out, &attrs);
        xb_w_opaque(out, buf, rd);
    }
    free(buf);
}

static void handle_write(xbuf_t *in, xbuf_t *out, uint32_t xid) {
    vfs_fh_t fh;
    decode_fh(in, &fh);
    xb_r32(in); /* beginoffset */
    uint32_t offset = xb_r32(in);
    xb_r32(in); /* totalcount */
    if (!xbuf_ok(in)) { rpc_reply_garbage(out, xid); return; }

    /* сами данные */
    uint32_t data_len = xb_r32(in);
    uint32_t padded = (data_len + 3u) & ~3u;
    const uint8_t *data_ptr = in->data + in->pos;
    if (in->pos + padded > in->cap) { rpc_reply_garbage(out, xid); return; }
    in->pos += padded;

    uint32_t wr = 0;
    int err = vfs_write(&fh, offset, data_ptr, data_len, &wr);

    vfs_attrs_t attrs;
    if (err == VFS_OK) vfs_getattr(&fh, &attrs);

    rpc_reply_accepted(out, xid);
    xb_w32(out, (uint32_t)err);
    if (err == VFS_OK) encode_fattr(out, &attrs);
}

static void handle_create(xbuf_t *in, xbuf_t *out, uint32_t xid) {
    vfs_fh_t dir_fh;
    decode_fh(in, &dir_fh);
    char name[256];
    xb_r_str(in, name, sizeof(name));
    /* sattr */
    uint32_t mode = xb_r32(in);
    xb_r32(in); xb_r32(in); xb_r32(in); /* uid, gid, size */
    xb_r32(in); xb_r32(in); xb_r32(in); xb_r32(in); /* время */
    if (!xbuf_ok(in)) { rpc_reply_garbage(out, xid); return; }

    vfs_fh_t new_fh;
    vfs_attrs_t attrs;
    int err = vfs_create(&dir_fh, name, mode ? mode : 0644u, &new_fh, &attrs);

    rpc_reply_accepted(out, xid);
    xb_w32(out, (uint32_t)err);
    if (err == VFS_OK) {
        encode_fh(out, &new_fh);
        encode_fattr(out, &attrs);
    }
}

static void handle_remove(xbuf_t *in, xbuf_t *out, uint32_t xid) {
    vfs_fh_t dir_fh;
    decode_fh(in, &dir_fh);
    char name[256];
    xb_r_str(in, name, sizeof(name));
    if (!xbuf_ok(in)) { rpc_reply_garbage(out, xid); return; }

    int err = vfs_remove(&dir_fh, name);
    rpc_reply_accepted(out, xid);
    xb_w32(out, (uint32_t)err);
}

static void handle_mkdir(xbuf_t *in, xbuf_t *out, uint32_t xid) {
    vfs_fh_t dir_fh;
    decode_fh(in, &dir_fh);
    char name[256];
    xb_r_str(in, name, sizeof(name));
    uint32_t mode = xb_r32(in);
    xb_r32(in); xb_r32(in); xb_r32(in); /* uid, gid, size */
    xb_r32(in); xb_r32(in); xb_r32(in); xb_r32(in); /* время */
    if (!xbuf_ok(in)) { rpc_reply_garbage(out, xid); return; }

    vfs_fh_t new_fh;
    vfs_attrs_t attrs;
    int err = vfs_mkdir(&dir_fh, name, mode ? mode : 0755u, &new_fh, &attrs);

    rpc_reply_accepted(out, xid);
    xb_w32(out, (uint32_t)err);
    if (err == VFS_OK) {
        encode_fh(out, &new_fh);
        encode_fattr(out, &attrs);
    }
}

static void handle_rmdir(xbuf_t *in, xbuf_t *out, uint32_t xid) {
    vfs_fh_t dir_fh;
    decode_fh(in, &dir_fh);
    char name[256];
    xb_r_str(in, name, sizeof(name));
    if (!xbuf_ok(in)) { rpc_reply_garbage(out, xid); return; }

    int err = vfs_rmdir(&dir_fh, name);
    rpc_reply_accepted(out, xid);
    xb_w32(out, (uint32_t)err);
}

static void handle_readlink(xbuf_t *in, xbuf_t *out, uint32_t xid) {
    vfs_fh_t fh;
    decode_fh(in, &fh);
    if (!xbuf_ok(in)) { rpc_reply_garbage(out, xid); return; }

    char target[1024];
    int err = vfs_readlink(&fh, target, sizeof(target));

    rpc_reply_accepted(out, xid);
    xb_w32(out, (uint32_t)err);
    if (err == VFS_OK)
        xb_w_str(out, target);   /* путь, на который указывает симлинк */
}

static void handle_rename(xbuf_t *in, xbuf_t *out, uint32_t xid) {
    vfs_fh_t from_dir, to_dir;
    char from_name[256], to_name[256];
    decode_fh(in, &from_dir);
    xb_r_str(in, from_name, sizeof(from_name));
    decode_fh(in, &to_dir);
    xb_r_str(in, to_name, sizeof(to_name));
    if (!xbuf_ok(in)) { rpc_reply_garbage(out, xid); return; }

    int err = vfs_rename(&from_dir, from_name, &to_dir, to_name);
    rpc_reply_accepted(out, xid);
    xb_w32(out, (uint32_t)err);
}

static void handle_readdir(xbuf_t *in, xbuf_t *out, uint32_t xid) {
    vfs_fh_t fh;
    decode_fh(in, &fh);
    uint32_t cookie = xb_r32(in);
    uint32_t count  = xb_r32(in);
    if (!xbuf_ok(in)) { rpc_reply_garbage(out, xid); return; }
    (void)count;

    vfs_dirent_t ents[256];
    int num = 0, eof = 0;
    int err = vfs_readdir(&fh, cookie, ents, 256, &num, &eof);

    rpc_reply_accepted(out, xid);
    xb_w32(out, (uint32_t)err);
    if (err != VFS_OK) return;

    for (int i = 0; i < num; i++) {
        xb_w32(out, 1u); /* запись есть */
        xb_w32(out, ents[i].fileid);
        xb_w_str(out, ents[i].name);
        xb_w32(out, (uint32_t)(cookie + (uint32_t)i + 1u)); /* следующий cookie */
    }
    xb_w32(out, 0u); /* записей больше нет */
    xb_w32(out, eof ? 1u : 0u);
}

static void handle_statfs(xbuf_t *in, xbuf_t *out, uint32_t xid) {
    vfs_fh_t fh;
    decode_fh(in, &fh);
    if (!xbuf_ok(in)) { rpc_reply_garbage(out, xid); return; }
    (void)fh;

    struct statvfs sv;
    if (statvfs("/", &sv) != 0) {
        sv.f_frsize  = 4096;
        sv.f_blocks  = 1000000;
        sv.f_bfree   = 500000;
        sv.f_bavail  = 500000;
    }

    rpc_reply_accepted(out, xid);
    xb_w32(out, NFS_OK);
    xb_w32(out, 8192u);                     /* предпочтительный размер передачи */
    xb_w32(out, (uint32_t)sv.f_frsize);     /* размер блока */
    xb_w32(out, (uint32_t)sv.f_blocks);     /* всего блоков */
    xb_w32(out, (uint32_t)sv.f_bfree);      /* свободно блоков */
    xb_w32(out, (uint32_t)sv.f_bavail);     /* доступно блоков */
}

/* главный диспетчер NFS */
uint32_t nfs_handle(const uint8_t *in_buf, uint32_t in_len,
                    uint8_t *out_buf, uint32_t out_cap) {
    rpc_call_t call;
    if (rpc_parse_call(in_buf, in_len, &call) != 0) return 0;

    xbuf_t out;
    xbuf_init_w(&out, out_buf, out_cap);

    if (call.prog != NFS_PROGRAM) {
        rpc_reply_prog_unavail(&out, call.xid);
        return out.pos;
    }
    if (call.vers == 3)
        return nfs3_handle(&call, in_buf, in_len, out_buf, out_cap);
    if (call.vers != NFS_VERSION) {
        rpc_reply_prog_mismatch(&out, call.xid, 2u, 3u);
        return out.pos;
    }

    xbuf_t in;
    xbuf_init_r(&in, (uint8_t*)in_buf + call.args_off,
                 in_len - call.args_off);

    switch (call.proc) {
    case NFSPROC_NULL:       handle_null(&out, call.xid); break;
    case NFSPROC_GETATTR:    handle_getattr(&in, &out, call.xid); break;
    case NFSPROC_SETATTR:    handle_setattr(&in, &out, call.xid); break;
    case NFSPROC_ROOT:       handle_null(&out, call.xid); break;
    case NFSPROC_LOOKUP:     handle_lookup(&in, &out, call.xid); break;
    case NFSPROC_READ:       handle_read(&in, &out, call.xid); break;
    case NFSPROC_WRITECACHE: handle_null(&out, call.xid); break;
    case NFSPROC_WRITE:      handle_write(&in, &out, call.xid); break;
    case NFSPROC_CREATE:     handle_create(&in, &out, call.xid); break;
    case NFSPROC_REMOVE:     handle_remove(&in, &out, call.xid); break;
    case NFSPROC_MKDIR:      handle_mkdir(&in, &out, call.xid); break;
    case NFSPROC_RMDIR:      handle_rmdir(&in, &out, call.xid); break;
    case NFSPROC_RENAME:     handle_rename(&in, &out, call.xid); break;
    case NFSPROC_READDIR:    handle_readdir(&in, &out, call.xid); break;
    case NFSPROC_STATFS:     handle_statfs(&in, &out, call.xid); break;
    case NFSPROC_READLINK:   handle_readlink(&in, &out, call.xid); break;
    case NFSPROC_LINK:
    case NFSPROC_SYMLINK:
        rpc_reply_accepted(&out, call.xid);
        xb_w32(&out, 30u); /* NFSERR_ROFS - операция не поддерживается */
        break;
    default:
        rpc_reply_proc_unavail(&out, call.xid);
        break;
    }

    return xbuf_ok(&out) ? out.pos : 0;
}
