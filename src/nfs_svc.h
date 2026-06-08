#pragma once
#include <stdint.h>
#include "rpc.h"
#include "xdr.h"

/* обработать один RPC-пакет NFS v2:
 * in_buf / in_len - входящие байты RPC,
 * out_buf / out_cap - буфер для ответа;
 * возвращает длину ответа (0 - ответа нет, пакет проигнорирован) */
uint32_t nfs_handle(const uint8_t *in_buf, uint32_t in_len,
                    uint8_t *out_buf, uint32_t out_cap);
