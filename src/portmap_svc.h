#pragma once
#include <stdint.h>

#define PMAP_PROGRAM   100000u
#define PMAP_PORT      111  /* стандартный порт portmapper (по умолчанию) */

/* обработать запрос PORTMAP/RPCBIND (программа 100000):
 * на GETPORT (v2) отдаём порты NFS и MOUNT из g_cfg;
 * возвращает длину ответа, 0 - пропуск */
uint32_t portmap_handle(const uint8_t *in_buf, uint32_t in_len,
                        uint8_t *out_buf, uint32_t out_cap);
