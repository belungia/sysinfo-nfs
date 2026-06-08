#include "portmap_svc.h"
#include "rpc.h"
#include "xdr.h"
#include "config.h"
#include <string.h>
#include <stdio.h>

/* номера процедур PORTMAP v2 (RFC 1833) */
#define PMAPPROC_NULL    0
#define PMAPPROC_SET     1
#define PMAPPROC_UNSET   2
#define PMAPPROC_GETPORT 3
#define PMAPPROC_DUMP    4
#define PMAPPROC_CALLIT  5

/* номера IP-протоколов в поле mapping.prot */
#define IPPROTO_TCP_NUM  6
#define IPPROTO_UDP_NUM 17

/* номера программ, которые мы анонсируем */
#define PROG_NFS    100003u
#define PROG_MOUNT  100005u

extern struct server_config *g_cfg;

/* по программе/версии вернуть порт, на котором она работает; 0 - не зарегистрирована */
static uint32_t resolve_port(uint32_t prog, uint32_t vers) {
    (void)vers;
    if (!g_cfg) return 0;
    if (prog == PROG_NFS)   return (uint32_t)g_cfg->nfs_port;
    if (prog == PROG_MOUNT) return (uint32_t)g_cfg->mount_port;
    if (prog == PMAP_PROGRAM) return (uint32_t)g_cfg->portmap_port;
    return 0;
}

/* GETPORT: mapping { prog, vers, prot, port } → порт */
static void h_getport(xbuf_t *in, xbuf_t *out, uint32_t xid) {
    uint32_t prog = xb_r32(in);
    uint32_t vers = xb_r32(in);
    uint32_t prot = xb_r32(in);
    xb_r32(in); /* поле port не используем */
    if (!xbuf_ok(in)) { rpc_reply_garbage(out, xid); return; }
    (void)prot;

    uint32_t port = resolve_port(prog, vers);
    rpc_reply_accepted(out, xid);
    xb_w32(out, port);
}

/* DUMP: перечислить все привязки (prog, vers, prot, port), в конце 0 */
static void dump_one(xbuf_t *out, uint32_t prog, uint32_t vers,
                     uint32_t prot, uint32_t port) {
    if (!port) return;
    xb_w32(out, 1u);     /* дальше идёт значение */
    xb_w32(out, prog);
    xb_w32(out, vers);
    xb_w32(out, prot);
    xb_w32(out, port);
}

static void h_dump(xbuf_t *out, uint32_t xid) {
    rpc_reply_accepted(out, xid);
    uint32_t np = g_cfg ? (uint32_t)g_cfg->nfs_port   : 2049u;
    uint32_t mp = g_cfg ? (uint32_t)g_cfg->mount_port : 892u;
    /* NFS v2/v3 по UDP и TCP */
    dump_one(out, PROG_NFS, 2, IPPROTO_UDP_NUM, np);
    dump_one(out, PROG_NFS, 2, IPPROTO_TCP_NUM, np);
    dump_one(out, PROG_NFS, 3, IPPROTO_UDP_NUM, np);
    dump_one(out, PROG_NFS, 3, IPPROTO_TCP_NUM, np);
    /* MOUNT v1/v3 по UDP и TCP */
    dump_one(out, PROG_MOUNT, 1, IPPROTO_UDP_NUM, mp);
    dump_one(out, PROG_MOUNT, 1, IPPROTO_TCP_NUM, mp);
    dump_one(out, PROG_MOUNT, 3, IPPROTO_UDP_NUM, mp);
    dump_one(out, PROG_MOUNT, 3, IPPROTO_TCP_NUM, mp);
    /* сам portmap */
    uint32_t pp = g_cfg ? (uint32_t)g_cfg->portmap_port : PMAP_PORT;
    dump_one(out, PMAP_PROGRAM, 2, IPPROTO_UDP_NUM, pp);
    dump_one(out, PMAP_PROGRAM, 2, IPPROTO_TCP_NUM, pp);
    xb_w32(out, 0u); /* конец списка */
}

uint32_t portmap_handle(const uint8_t *in_buf, uint32_t in_len,
                        uint8_t *out_buf, uint32_t out_cap) {
    rpc_call_t call;
    if (rpc_parse_call(in_buf, in_len, &call) != 0) return 0;

    xbuf_t out;
    xbuf_init_w(&out, out_buf, out_cap);

    if (call.prog != PMAP_PROGRAM) {
        rpc_reply_prog_unavail(&out, call.xid);
        return out.pos;
    }
    /* реализуем PMAP v2; клиенты RPCBIND v3/v4 при несовпадении откатятся на v2 */
    if (call.vers != 2u) {
        rpc_reply_prog_mismatch(&out, call.xid, 2u, 2u);
        return out.pos;
    }

    xbuf_t in;
    xbuf_init_r(&in, (uint8_t*)in_buf + call.args_off, in_len - call.args_off);

    switch (call.proc) {
    case PMAPPROC_NULL:
        rpc_reply_accepted(&out, call.xid);
        break;
    case PMAPPROC_GETPORT:
        h_getport(&in, &out, call.xid);
        break;
    case PMAPPROC_DUMP:
        h_dump(&out, call.xid);
        break;
    case PMAPPROC_SET:
    case PMAPPROC_UNSET:
        /* менять регистрацию не даём - отвечаем FALSE */
        rpc_reply_accepted(&out, call.xid);
        xb_w32(&out, 0u);
        break;
    default:
        rpc_reply_proc_unavail(&out, call.xid);
        break;
    }

    return xbuf_ok(&out) ? out.pos : 0;
}
