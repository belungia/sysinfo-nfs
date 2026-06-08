#pragma once
#include <stdint.h>
#include <sys/socket.h>
#include <pthread.h>

#define WORK_QUEUE_CAP 2048

typedef struct {
    uint8_t  buf[65536];
    uint32_t len;
    int      sock_fd;       /* сокет, в который слать ответ */
    struct sockaddr_storage addr;  /* адрес отправителя (для sendto по UDP) */
    socklen_t addr_len;
} work_item_t;

typedef struct {
    work_item_t    items[WORK_QUEUE_CAP];
    int            head, tail, count;
    pthread_mutex_t lock;
    pthread_cond_t  not_empty;
    pthread_cond_t  not_full;
    pthread_t      *threads;
    int             num_threads;
    volatile int    running;
} threadpool_t;

/* создать пул из n рабочих потоков */
int  threadpool_init(threadpool_t *tp, int n);
/* положить задачу в очередь (если очередь полна - ждём) */
void threadpool_push(threadpool_t *tp, const work_item_t *item);
/* аккуратно остановить пул, дождавшись все потоки */
void threadpool_destroy(threadpool_t *tp);

extern threadpool_t g_pool;
