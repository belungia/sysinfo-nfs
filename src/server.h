#pragma once
#include "config.h"

/* запустить сервер в режиме cfg->io_mode;
 * блокируется до остановки по SIGINT/SIGTERM */
int server_run(struct server_config *cfg);
