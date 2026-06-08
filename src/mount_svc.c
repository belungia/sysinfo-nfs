#include "mount_svc.h"
#include "rpc.h"
#include "xdr.h"
#include "vfs.h"
#include <string.h>
#include <pthread.h>

/* номера процедур MOUNT */
#define MOUNTPROC_NULL    0
#define MOUNTPROC_MNT     1
#define MOUNTPROC_DUMP    2
#define MOUNTPROC_UMNT    3
#define MOUNTPROC_UMNTALL 4
#define MOUNTPROC_EXPORT  5

#define MOUNT_OK  0

/* список смонтировавшихся клиентов (для DUMP) */
#define MAX_MOUNTS 256
typedef struct { char host[64]; char path[256]; } mount_entry_t;
static mount_entry_t g_mounts[MAX_MOUNTS];
static int           g_mount_cnt = 0;
static pthread_mutex_t g_mount_lock = PTHREAD_MUTEX_INITIALIZER;

static void add_mount(const char *host, const char *path) {
    pthread_mutex_lock(&g_mount_lock);
    for (int i = 0; i < g_mount_cnt; i++) {
        if (strcmp(g_mounts[i].host, host) == 0 &&
            strcmp(g_mounts[i].path, path) == 0) {
            pthread_mutex_unlock(&g_mount_lock);
            return;
        }
    }
    if (g_mount_cnt < MAX_MOUNTS) {
        strncpy(g_mounts[g_mount_cnt].host, host, 63);
        strncpy(g_mounts[g_mount_cnt].path, path, 255);
        g_mount_cnt++;
    }
    pthread_mutex_unlock(&g_mount_lock);
}

static void remove_mount(const char *host, const char *path) {
    pthread_mutex_lock(&g_mount_lock);
    for (int i = 0; i < g_mount_cnt; i++) {
        if (strcmp(g_mounts[i].host, host) == 0 &&
            strcmp(g_mounts[i].path, path) == 0) {
            g_mounts[i] = g_mounts[--g_mount_cnt];
            break;
        }
    }
    pthread_mutex_unlock(&g_mount_lock);
}

/* корневой дескриптор для NFSv2 (фикс. 32 байта, без префикса длины) */
static void encode_root_fh_v2(xbuf_t *x) {
    vfs_fh_t root;
    vfs_fh_set(&root, VFS_ROOT, 1, "/");
    uint8_t raw[VFS_FH_SIZE];
    memset(raw, 0, sizeof(raw));
    memcpy(raw, &root, sizeof(root));
    xb_w_fixed(x, raw, VFS_FH_SIZE);
}

/* корневой дескриптор для NFSv3 (переменная длина + список типов аутентификации) */
static void encode_root_fh_v3(xbuf_t *x) {
    vfs_fh_t root;
    vfs_fh_set(&root, VFS_ROOT, 1, "/");
    uint8_t raw[VFS_FH_SIZE];
    memset(raw, 0, sizeof(raw));
    memcpy(raw, &root, sizeof(root));
    /* opaque переменной длины (с префиксом длины) */
    xb_w_opaque(x, raw, VFS_FH_SIZE);
    /* типы аутентификации: [AUTH_SYS, AUTH_NONE] */
    xb_w32(x, 2u);
    xb_w32(x, 1u); /* AUTH_SYS */
    xb_w32(x, 0u); /* AUTH_NONE */
}

/* обработчики процедур */

static void handle_mnt(xbuf_t *in, xbuf_t *out, uint32_t xid,
                       const char *peer_host, uint32_t vers) {
    char path[1024];
    xb_r_str(in, path, sizeof(path));
    if (!xbuf_ok(in)) { rpc_reply_garbage(out, xid); return; }

    add_mount(peer_host, path);

    rpc_reply_accepted(out, xid);
    xb_w32(out, MOUNT_OK);
    if (vers == 3) encode_root_fh_v3(out);
    else           encode_root_fh_v2(out);
}

static void handle_dump(xbuf_t *out, uint32_t xid) {
    rpc_reply_accepted(out, xid);
    pthread_mutex_lock(&g_mount_lock);
    for (int i = 0; i < g_mount_cnt; i++) {
        xb_w32(out, 1u); /* запись есть */
        xb_w_str(out, g_mounts[i].host);
        xb_w_str(out, g_mounts[i].path);
    }
    pthread_mutex_unlock(&g_mount_lock);
    xb_w32(out, 0u); /* конец списка */
}

static void handle_umnt(xbuf_t *in, xbuf_t *out, uint32_t xid,
                        const char *peer_host) {
    char path[1024];
    xb_r_str(in, path, sizeof(path));
    if (!xbuf_ok(in)) { rpc_reply_garbage(out, xid); return; }

    remove_mount(peer_host, path);
    rpc_reply_accepted(out, xid);
}

static void handle_export(xbuf_t *out, uint32_t xid) {
    rpc_reply_accepted(out, xid);
    /* экспортируем "/" для всех */
    xb_w32(out, 1u); /* запись есть */
    xb_w_str(out, "/");
    xb_w32(out, 0u); /* без ограничений по группам */
    xb_w32(out, 0u); /* конец списка экспортов */
}

/* главный диспетчер MOUNT */
uint32_t mount_handle(const uint8_t *in_buf, uint32_t in_len,
                      uint8_t *out_buf, uint32_t out_cap) {
    rpc_call_t call;
    if (rpc_parse_call(in_buf, in_len, &call) != 0) return 0;

    xbuf_t out;
    xbuf_init_w(&out, out_buf, out_cap);

    if (call.prog != MOUNT_PROGRAM) {
        rpc_reply_prog_unavail(&out, call.xid);
        return out.pos;
    }
    /* поддерживаем MOUNT v1 (для NFSv2) и MOUNT v3 (для NFSv3) */
    if (call.vers != 1u && call.vers != 3u) {
        rpc_reply_prog_mismatch(&out, call.xid, 1u, 3u);
        return out.pos;
    }

    xbuf_t in;
    xbuf_init_r(&in, (uint8_t*)in_buf + call.args_off,
                 in_len - call.args_off);

    const char *peer = "unknown";

    switch (call.proc) {
    case MOUNTPROC_NULL:
        rpc_reply_accepted(&out, call.xid);
        break;
    case MOUNTPROC_MNT:
        handle_mnt(&in, &out, call.xid, peer, call.vers);
        break;
    case MOUNTPROC_DUMP:
        handle_dump(&out, call.xid);
        break;
    case MOUNTPROC_UMNT:
        handle_umnt(&in, &out, call.xid, peer);
        break;
    case MOUNTPROC_UMNTALL:
        rpc_reply_accepted(&out, call.xid);
        break;
    case MOUNTPROC_EXPORT:
        handle_export(&out, call.xid);
        break;
    default:
        rpc_reply_proc_unavail(&out, call.xid);
        break;
    }

    return xbuf_ok(&out) ? out.pos : 0;
}
