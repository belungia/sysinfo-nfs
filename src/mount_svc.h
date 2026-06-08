#pragma once
#include <stdint.h>

/* обработать один RPC-пакет MOUNT (v1/v3); возвращает длину ответа, 0 - пропуск */
uint32_t mount_handle(const uint8_t *in_buf, uint32_t in_len,
                      uint8_t *out_buf, uint32_t out_cap);
