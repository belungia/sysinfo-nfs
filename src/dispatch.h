#pragma once
#include <stdint.h>

/* разбирает входящий RPC-пакет и по номеру программы отдаёт его нужному
 * сервису (NFS / MOUNT / PORTMAP); возвращает длину ответа, 0 - пакет проигнорирован */
uint32_t service_dispatch(const uint8_t *in_buf, uint32_t in_len,
                          uint8_t *out_buf, uint32_t out_cap);
