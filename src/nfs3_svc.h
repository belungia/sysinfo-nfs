#pragma once
#include <stdint.h>
#include "rpc.h"
#include "xdr.h"

/* обработать уже разобранный вызов с vers==3 и prog==NFS_PROGRAM:
 * in_buf / in_len - весь исходный пакет;
 * возвращает длину ответа */
uint32_t nfs3_handle(const rpc_call_t *call,
                     const uint8_t *in_buf, uint32_t in_len,
                     uint8_t *out_buf, uint32_t out_cap);
