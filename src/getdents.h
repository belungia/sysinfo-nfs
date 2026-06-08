#pragma once
/* структура для SYS_getdents64; объявляем сами, чтобы не ловить конфликт
 * между <linux/dirent.h> и <dirent.h> */
#include <stdint.h>

struct lnx_dirent64 {
    uint64_t d_ino;
    int64_t  d_off;
    uint16_t d_reclen;
    uint8_t  d_type;
    char     d_name[];
};
