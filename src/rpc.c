#include "rpc.h"
#include <string.h>

int rpc_parse_call(const uint8_t *buf, uint32_t len, rpc_call_t *call) {
    xbuf_t x;
    xbuf_init_r(&x, (uint8_t*)buf, len);

    call->uid = 65534;
    call->gid = 65534;

    call->xid      = xb_r32(&x);
    uint32_t mtype = xb_r32(&x);
    if (!xbuf_ok(&x) || mtype != RPC_CALL) return -1;

    uint32_t rpcvers = xb_r32(&x);
    if (!xbuf_ok(&x) || rpcvers != 2) return -1;

    call->prog = xb_r32(&x);
    call->vers = xb_r32(&x);
    call->proc = xb_r32(&x);

    /* учётные данные (credentials) */
    call->cred_flavor = xb_r32(&x);
    uint32_t cred_len = xb_r32(&x);
    uint32_t cred_padded = (cred_len + 3u) & ~3u;

    if (call->cred_flavor == AUTH_SYS && cred_len >= 16) {
        /* поля: stamp, machinename, uid, gid, список gids */
        xb_r32(&x);          /* stamp */
        xb_skip_opaque(&x);  /* machinename */
        call->uid = xb_r32(&x);
        call->gid = xb_r32(&x);
        /* остальные группы нам не нужны - пропускаем */
        uint32_t ngids = xb_r32(&x);
        for (uint32_t i = 0; i < ngids && xbuf_ok(&x); i++) xb_r32(&x);
    } else {
        if (x.pos + cred_padded > x.cap) return -1;
        x.pos += cred_padded;
    }

    /* верификатор */
    xb_r32(&x);          /* тип верификатора */
    xb_skip_opaque(&x);

    if (!xbuf_ok(&x)) return -1;

    call->args_off = x.pos;
    return 0;
}

static void reply_header(xbuf_t *x, uint32_t xid) {
    xb_w32(x, xid);
    xb_w32(x, RPC_REPLY);
    xb_w32(x, MSG_ACCEPTED);
    /* верификатор типа AUTH_NONE */
    xb_w32(x, AUTH_NONE);
    xb_w32(x, 0);
}

void rpc_reply_accepted(xbuf_t *x, uint32_t xid) {
    reply_header(x, xid);
    xb_w32(x, SUCCESS);
}

void rpc_reply_prog_unavail(xbuf_t *x, uint32_t xid) {
    reply_header(x, xid);
    xb_w32(x, PROG_UNAVAIL);
}

void rpc_reply_prog_mismatch(xbuf_t *x, uint32_t xid, uint32_t lo, uint32_t hi) {
    reply_header(x, xid);
    xb_w32(x, PROG_MISMATCH);
    xb_w32(x, lo);
    xb_w32(x, hi);
}

void rpc_reply_proc_unavail(xbuf_t *x, uint32_t xid) {
    reply_header(x, xid);
    xb_w32(x, PROC_UNAVAIL);
}

void rpc_reply_garbage(xbuf_t *x, uint32_t xid) {
    reply_header(x, xid);
    xb_w32(x, GARBAGE_ARGS);
}
