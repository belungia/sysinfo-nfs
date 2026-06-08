#include "dispatch.h"
#include "rpc.h"
#include "xdr.h"
#include "nfs_svc.h"
#include "mount_svc.h"
#include "portmap_svc.h"
#include <string.h>
#include <arpa/inet.h>

uint32_t service_dispatch(const uint8_t *in_buf, uint32_t in_len,
                          uint8_t *out_buf, uint32_t out_cap) {
    /* номер программы в RPC лежит со смещения 12:
     * xid(4) + тип(4) + версия rpc(4) + дальше prog */
    if (in_len < 16) return 0;
    uint32_t prog;
    memcpy(&prog, in_buf + 12, 4);
    prog = ntohl(prog);

    if (prog == NFS_PROGRAM)
        return nfs_handle(in_buf, in_len, out_buf, out_cap);
    if (prog == MOUNT_PROGRAM)
        return mount_handle(in_buf, in_len, out_buf, out_cap);
    if (prog == PMAP_PROGRAM)
        return portmap_handle(in_buf, in_len, out_buf, out_cap);

    /* неизвестная программа - сразу отвечаем PROG_UNAVAIL, чтобы клиент
     * не висел в ожидании */
    rpc_call_t call;
    if (rpc_parse_call(in_buf, in_len, &call) != 0) return 0;
    xbuf_t out;
    xbuf_init_w(&out, out_buf, out_cap);
    rpc_reply_prog_unavail(&out, call.xid);
    return out.pos;
}
