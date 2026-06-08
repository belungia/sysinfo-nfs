#pragma once
#include <stdint.h>

#define IO_MODE_THREADPOOL 0
#define IO_MODE_EPOLL 1
#define IO_MODE_COMBINED 2

struct server_config
{
    char bind_addr[64];
    int nfs_port;
    int mount_port;
    int portmap_port;
    int num_threads;
    int io_mode;
    char fs_root[4096];
    int allow_all;
    char allowed_hosts[32][64];
    int num_allowed_hosts;
    int register_portmap;
};

/* читает конфиг через libconfig: 0 - успех, -1 - ошибка */
int config_load(const char *path, struct server_config *cfg);
/* заполняет cfg значениями по умолчанию */
void config_defaults(struct server_config *cfg);
