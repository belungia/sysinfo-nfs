#include "config.h"
#include <libconfig.h>
#include <string.h>
#include <stdio.h>

void config_defaults(struct server_config *cfg) {
    memset(cfg, 0, sizeof(*cfg));
    strncpy(cfg->bind_addr, "0.0.0.0", sizeof(cfg->bind_addr) - 1);
    cfg->nfs_port     = 2049;
    cfg->mount_port   = 892;
    cfg->portmap_port = 111;
    cfg->num_threads  = 4;
    cfg->io_mode     = IO_MODE_COMBINED;
    strncpy(cfg->fs_root, "/", sizeof(cfg->fs_root) - 1);
    cfg->allow_all   = 1;
}

int config_load(const char *path, struct server_config *cfg) {
    config_defaults(cfg);

    config_t lc;
    config_init(&lc);

    if (config_read_file(&lc, path) == CONFIG_FALSE) {
        fprintf(stderr, "config: %s:%d: %s\n",
                config_error_file(&lc),
                config_error_line(&lc),
                config_error_text(&lc));
        config_destroy(&lc);
        return -1;
    }

    /* секция server */
    const char *s;
    int iv;

    if (config_lookup_string(&lc, "server.bind_addr", &s))
        strncpy(cfg->bind_addr, s, sizeof(cfg->bind_addr) - 1);
    if (config_lookup_int(&lc, "server.nfs_port",     &iv)) cfg->nfs_port     = iv;
    if (config_lookup_int(&lc, "server.mount_port",   &iv)) cfg->mount_port   = iv;
    if (config_lookup_int(&lc, "server.portmap_port", &iv)) cfg->portmap_port = iv;
    if (config_lookup_int(&lc, "server.num_threads",  &iv)) cfg->num_threads  = iv;
    if (config_lookup_int(&lc, "server.register_portmap", &iv))
        cfg->register_portmap = iv;

    if (config_lookup_string(&lc, "server.io_mode", &s)) {
        if      (strcmp(s, "threadpool") == 0) cfg->io_mode = IO_MODE_THREADPOOL;
        else if (strcmp(s, "epoll")      == 0) cfg->io_mode = IO_MODE_EPOLL;
        else                                   cfg->io_mode = IO_MODE_COMBINED;
    }

    /* секция fs */
    if (config_lookup_string(&lc, "fs.root", &s))
        strncpy(cfg->fs_root, s, sizeof(cfg->fs_root) - 1);

    /* секция auth; allow_all можно писать как bool (true/false) или как число */
    int bv;
    if (config_lookup_bool(&lc, "auth.allow_all", &bv))      cfg->allow_all = bv;
    else if (config_lookup_int(&lc, "auth.allow_all", &iv))  cfg->allow_all = iv;
    config_setting_t *hosts = config_lookup(&lc, "auth.allowed_hosts");
    if (hosts && config_setting_is_array(hosts)) {
        int n = config_setting_length(hosts);
        if (n > 32) n = 32;
        cfg->num_allowed_hosts = n;
        for (int i = 0; i < n; i++) {
            const char *h = config_setting_get_string_elem(hosts, i);
            if (h)
                strncpy(cfg->allowed_hosts[i], h, 63);
        }
    }

    config_destroy(&lc);
    return 0;
}
