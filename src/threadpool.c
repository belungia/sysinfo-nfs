#include "threadpool.h"
#include "dispatch.h"
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <unistd.h>

threadpool_t g_pool;

static void process_item(work_item_t *item) {
    uint8_t  reply[65536];
    uint32_t rlen = service_dispatch(item->buf, item->len, reply, sizeof(reply));

    if (rlen > 0) {
        sendto(item->sock_fd, reply, rlen, 0,
               (struct sockaddr*)&item->addr, item->addr_len);
    }
}

static void *worker(void *arg) {
    threadpool_t *tp = (threadpool_t*)arg;
    while (1) {
        pthread_mutex_lock(&tp->lock);
        while (tp->count == 0 && tp->running)
            pthread_cond_wait(&tp->not_empty, &tp->lock);
        if (!tp->running && tp->count == 0) {
            pthread_mutex_unlock(&tp->lock);
            break;
        }
        work_item_t item = tp->items[tp->head];
        tp->head = (tp->head + 1) % WORK_QUEUE_CAP;
        tp->count--;
        pthread_cond_signal(&tp->not_full);
        pthread_mutex_unlock(&tp->lock);

        process_item(&item);
    }
    return NULL;
}

int threadpool_init(threadpool_t *tp, int n) {
    memset(tp, 0, sizeof(*tp));
    pthread_mutex_init(&tp->lock, NULL);
    pthread_cond_init(&tp->not_empty, NULL);
    pthread_cond_init(&tp->not_full, NULL);
    tp->running = 1;
    tp->num_threads = n;
    tp->threads = malloc((size_t)n * sizeof(pthread_t));
    if (!tp->threads) return -1;
    for (int i = 0; i < n; i++) {
        if (pthread_create(&tp->threads[i], NULL, worker, tp) != 0) {
            tp->num_threads = i;
            return -1;
        }
    }
    return 0;
}

void threadpool_push(threadpool_t *tp, const work_item_t *item) {
    pthread_mutex_lock(&tp->lock);
    while (tp->count == WORK_QUEUE_CAP)
        pthread_cond_wait(&tp->not_full, &tp->lock);
    tp->items[tp->tail] = *item;
    tp->tail = (tp->tail + 1) % WORK_QUEUE_CAP;
    tp->count++;
    pthread_cond_signal(&tp->not_empty);
    pthread_mutex_unlock(&tp->lock);
}

void threadpool_destroy(threadpool_t *tp) {
    pthread_mutex_lock(&tp->lock);
    tp->running = 0;
    pthread_cond_broadcast(&tp->not_empty);
    pthread_mutex_unlock(&tp->lock);
    for (int i = 0; i < tp->num_threads; i++)
        pthread_join(tp->threads[i], NULL);
    free(tp->threads);
    pthread_mutex_destroy(&tp->lock);
    pthread_cond_destroy(&tp->not_empty);
    pthread_cond_destroy(&tp->not_full);
}
