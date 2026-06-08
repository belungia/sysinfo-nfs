#include "config.h"
#include "server.h"
#include "vfs.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Global config pointer used by VFS modules */
server_config_t *g_cfg = NULL;

static void usage(const char *prog) {
    fprintf(stderr, "Usage: %s [-c config_file]\n", prog);
    fprintf(stderr, "  -c <file>   config file (default: server.conf)\n");
}

int main(int argc, char *argv[]) {
    const char *conf_path = "server.conf";

    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "-c") == 0 && i + 1 < argc) {
            conf_path = argv[++i];
        } else if (strcmp(argv[i], "-h") == 0 || strcmp(argv[i], "--help") == 0) {
            usage(argv[0]);
            return 0;
        } else {
            fprintf(stderr, "Unknown option: %s\n", argv[i]);
            usage(argv[0]);
            return 1;
        }
    }

    server_config_t *cfg = malloc(sizeof(*cfg));
    if (!cfg) { perror("malloc"); return 1; }

    if (config_load(conf_path, cfg) != 0) {
        fprintf(stderr, "Failed to load config from '%s', using defaults\n", conf_path);
        config_defaults(cfg);
    }

    g_cfg = cfg;

    printf("sysinfo_nfs starting\n");
    printf("  NFS  port: %d\n", cfg->nfs_port);
    printf("  MOUNT port: %d\n", cfg->mount_port);
    printf("  FS root: %s\n", cfg->fs_root);

    vfs_init();

    int ret = server_run(cfg);

    free(cfg);
    return ret;
}
