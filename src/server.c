#include "server.h"
#include "threadpool.h"
#include "dispatch.h"
#include "portmap_svc.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <errno.h>
#include <signal.h>
#include <sys/socket.h>
#include <sys/epoll.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <fcntl.h>
#include <pthread.h>

#define MAX_EVENTS 64
#define RECV_BUF 65536

/* глобальный конфиг (определён в main.c) - нужен для контроля доступа по хостам */
extern struct server_config *g_cfg;

static volatile sig_atomic_t g_running = 1;

static void sig_handler(int s)
{
    (void)s;
    g_running = 0;
}

/* контроль доступа по хостам (секция auth в конфиге):
 * 1 - клиента обслуживаем; при allow_all (по умолчанию) пускаем всех,
 * иначе только тех, кто есть в allowed_hosts */
static int host_allowed(const struct sockaddr_storage *ss)
{
    if (!g_cfg || g_cfg->allow_all)
        return 1;
    if (ss->ss_family != AF_INET)
        return 0;
    const struct sockaddr_in *sa = (const struct sockaddr_in *)ss;
    char ip[INET_ADDRSTRLEN];
    if (!inet_ntop(AF_INET, &sa->sin_addr, ip, sizeof(ip)))
        return 0;
    for (int i = 0; i < g_cfg->num_allowed_hosts; i++)
        if (strcmp(ip, g_cfg->allowed_hosts[i]) == 0)
            return 1;
    return 0;
}

/* создание сокетов */
static int make_udp_socket(const char *addr, int port)
{
    int fd = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (fd < 0)
    {
        perror("socket");
        return -1;
    }

    int one = 1;
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
    setsockopt(fd, SOL_SOCKET, SO_REUSEPORT, &one, sizeof(one));

    struct sockaddr_in sa;
    memset(&sa, 0, sizeof(sa));
    sa.sin_family = AF_INET;
    sa.sin_port = htons((uint16_t)port);
    inet_pton(AF_INET, addr, &sa.sin_addr);

    if (bind(fd, (struct sockaddr *)&sa, sizeof(sa)) < 0)
    {
        perror("bind");
        close(fd);
        return -1;
    }
    return fd;
}

static int make_tcp_socket(const char *addr, int port)
{
    int fd = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (fd < 0)
    {
        perror("socket");
        return -1;
    }

    int one = 1;
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
    setsockopt(fd, SOL_SOCKET, SO_REUSEPORT, &one, sizeof(one));

    struct sockaddr_in sa;
    memset(&sa, 0, sizeof(sa));
    sa.sin_family = AF_INET;
    sa.sin_port = htons((uint16_t)port);
    inet_pton(AF_INET, addr, &sa.sin_addr);

    if (bind(fd, (struct sockaddr *)&sa, sizeof(sa)) < 0)
    {
        perror("bind");
        close(fd);
        return -1;
    }
    if (listen(fd, 128) < 0)
    {
        perror("listen");
        close(fd);
        return -1;
    }
    return fd;
}

static void set_nonblock(int fd)
{
    int flags = fcntl(fd, F_GETFL, 0);
    if (flags >= 0)
        fcntl(fd, F_SETFL, flags | O_NONBLOCK);
}

/* состояние одного TCP-соединения */
#define MAX_TCP_CLIENTS 4096
typedef struct
{
    int fd;
    int is_nfs;
    uint8_t buf[65536 + 4]; /* 4 байта record mark + данные */
    uint32_t have;          /* сколько байт уже приняли */
    struct sockaddr_storage peer;
    socklen_t peer_len;
} tcp_client_t;

static tcp_client_t *g_tcp_clients[MAX_TCP_CLIENTS];
static pthread_mutex_t g_tcp_lock = PTHREAD_MUTEX_INITIALIZER;

static tcp_client_t *tcp_client_new(int fd, int is_nfs,
                                    struct sockaddr_storage *peer,
                                    socklen_t peer_len)
{
    tcp_client_t *c = calloc(1, sizeof(*c));
    if (!c)
        return NULL;
    c->fd = fd;
    c->is_nfs = is_nfs;
    c->peer = *peer;
    c->peer_len = peer_len;
    pthread_mutex_lock(&g_tcp_lock);
    for (int i = 0; i < MAX_TCP_CLIENTS; i++)
    {
        if (!g_tcp_clients[i])
        {
            g_tcp_clients[i] = c;
            break;
        }
    }
    pthread_mutex_unlock(&g_tcp_lock);
    return c;
}

static void tcp_client_remove(tcp_client_t *c)
{
    pthread_mutex_lock(&g_tcp_lock);
    for (int i = 0; i < MAX_TCP_CLIENTS; i++)
    {
        if (g_tcp_clients[i] == c)
        {
            g_tcp_clients[i] = NULL;
            break;
        }
    }
    pthread_mutex_unlock(&g_tcp_lock);
    close(c->fd);
    free(c);
}

/* обработать одно целое RPC-сообщение по TCP (4-байтный record mark уже снят) */
static void handle_tcp_msg(tcp_client_t *c, const uint8_t *data, uint32_t len)
{
    uint8_t reply[65536];
    uint32_t rlen = service_dispatch(data, len, reply, sizeof(reply));

    if (rlen > 0)
    {
        /* впереди ставим record mark (последний фрагмент + длина), затем тело;
         * один буфер - один write() */
        uint8_t out[4 + 65536];
        uint32_t mark = htonl(0x80000000u | rlen);
        memcpy(out, &mark, 4);
        memcpy(out + 4, reply, rlen);
        ssize_t off = 0, total = 4 + rlen;
        while (off < total)
        {
            ssize_t w = write(c->fd, out + off, total - off);
            if (w <= 0)
                break;
            off += w;
        }
    }
}

/* вызывается, когда на TCP-сокете клиента есть данные */
static void tcp_recv(tcp_client_t *c, int epoll_fd)
{
    ssize_t n = read(c->fd, c->buf + c->have, sizeof(c->buf) - c->have);
    if (n <= 0)
    {
        epoll_ctl(epoll_fd, EPOLL_CTL_DEL, c->fd, NULL);
        tcp_client_remove(c);
        return;
    }
    c->have += (uint32_t)n;

    /* разбираем целиком пришедшие фрагменты */
    while (c->have >= 4)
    {
        uint32_t mark;
        memcpy(&mark, c->buf, 4);
        mark = ntohl(mark);
        uint32_t frag_len = mark & 0x7fffffffu;

        if (c->have < 4 + frag_len)
            break; /* данных пока не хватает */

        handle_tcp_msg(c, c->buf + 4, frag_len);

        /* сдвигаем остаток к началу буфера */
        uint32_t consumed = 4 + frag_len;
        if (c->have > consumed)
            memmove(c->buf, c->buf + consumed, c->have - consumed);
        c->have -= consumed;
    }
}

/* набор слушающих сокетов: NFS, MOUNT, PORTMAP - по UDP и TCP на каждый */
#define NUM_SVC 3
typedef struct
{
    int udp[NUM_SVC];
    int tcp[NUM_SVC];
} listen_set_t;

static int fd_in(const int *arr, int fd)
{
    for (int i = 0; i < NUM_SVC; i++)
        if (arr[i] == fd)
            return 1;
    return 0;
}

/* добавить дескриптор в epoll */
static void epoll_add_fd(int epfd, int fd)
{
    struct epoll_event ev;
    ev.events = EPOLLIN;
    ev.data.fd = fd;
    epoll_ctl(epfd, EPOLL_CTL_ADD, fd, &ev);
}

/* основной цикл epoll (общий для всех режимов) */
static void run_epoll_loop(int epfd, const listen_set_t *ls, int use_pool)
{
    struct epoll_event events[MAX_EVENTS];
    uint8_t recv_buf[RECV_BUF];
    uint8_t send_buf[65536];

    while (g_running)
    {
        int n = epoll_wait(epfd, events, MAX_EVENTS, 500);
        if (n < 0)
        {
            if (errno == EINTR)
                continue;
            break;
        }

        for (int i = 0; i < n; i++)
        {
            int efd = events[i].data.fd;

            /* UDP: одна датаграмма = одно RPC-сообщение */
            if (fd_in(ls->udp, efd))
            {
                if (use_pool)
                {
                    work_item_t item;
                    memset(&item, 0, sizeof(item));
                    item.addr_len = sizeof(item.addr);
                    ssize_t r = recvfrom(efd, item.buf, sizeof(item.buf), 0,
                                         (struct sockaddr *)&item.addr,
                                         &item.addr_len);
                    if (r > 0 && host_allowed(&item.addr))
                    {
                        item.len = (uint32_t)r;
                        item.sock_fd = efd;
                        threadpool_push(&g_pool, &item);
                    }
                }
                else
                {
                    struct sockaddr_storage addr;
                    socklen_t addr_len = sizeof(addr);
                    ssize_t r = recvfrom(efd, recv_buf, sizeof(recv_buf), 0,
                                         (struct sockaddr *)&addr, &addr_len);
                    if (r <= 0 || !host_allowed(&addr))
                        continue;
                    uint32_t rlen = service_dispatch(recv_buf, (uint32_t)r,
                                                     send_buf, sizeof(send_buf));
                    if (rlen > 0)
                        sendto(efd, send_buf, rlen, 0,
                               (struct sockaddr *)&addr, addr_len);
                }
                continue;
            }

            /* TCP: принимаем новое соединение */
            if (fd_in(ls->tcp, efd))
            {
                struct sockaddr_storage peer;
                socklen_t peer_len = sizeof(peer);
                int cfd = accept(efd, (struct sockaddr *)&peer, &peer_len);
                if (cfd < 0)
                    continue;
                if (!host_allowed(&peer))
                {
                    close(cfd);
                    continue;
                }
                set_nonblock(cfd);
                tcp_client_t *c = tcp_client_new(cfd, 0, &peer, peer_len);
                if (!c)
                {
                    close(cfd);
                    continue;
                }
                struct epoll_event ev2;
                ev2.events = EPOLLIN | EPOLLRDHUP;
                ev2.data.ptr = c;
                epoll_ctl(epfd, EPOLL_CTL_ADD, cfd, &ev2);
                continue;
            }

            /* данные от подключённого TCP-клиента */
            tcp_client_t *c = (tcp_client_t *)events[i].data.ptr;
            if (events[i].events & (EPOLLRDHUP | EPOLLHUP | EPOLLERR))
            {
                epoll_ctl(epfd, EPOLL_CTL_DEL, c->fd, NULL);
                tcp_client_remove(c);
            }
            else
            {
                tcp_recv(c, epfd);
            }
        }
    }
}

/* создать все сокеты NFS/MOUNT/PORTMAP в ls; 0 - успех */
static int make_listen_set(struct server_config *cfg, listen_set_t *ls)
{
    int ports[NUM_SVC] = {cfg->nfs_port, cfg->mount_port, cfg->portmap_port};
    for (int i = 0; i < NUM_SVC; i++)
    {
        ls->udp[i] = -1;
        ls->tcp[i] = -1;
    }
    for (int i = 0; i < NUM_SVC; i++)
    {
        ls->udp[i] = make_udp_socket(cfg->bind_addr, ports[i]);
        ls->tcp[i] = make_tcp_socket(cfg->bind_addr, ports[i]);
        if (ls->udp[i] < 0 || ls->tcp[i] < 0)
            return -1;
    }
    return 0;
}

static void close_listen_set(listen_set_t *ls)
{
    for (int i = 0; i < NUM_SVC; i++)
    {
        if (ls->udp[i] >= 0)
            close(ls->udp[i]);
        if (ls->tcp[i] >= 0)
            close(ls->tcp[i]);
    }
}

static void epoll_add_listen_set(int epfd, const listen_set_t *ls)
{
    for (int i = 0; i < NUM_SVC; i++)
    {
        epoll_add_fd(epfd, ls->udp[i]);
        epoll_add_fd(epfd, ls->tcp[i]);
    }
}

/* режим combined: на каждый поток - свой epoll-воркер */
typedef struct
{
    listen_set_t ls;
    int epfd;
} combined_ctx_t;

static void *combined_worker(void *arg)
{
    combined_ctx_t *ctx = (combined_ctx_t *)arg;
    run_epoll_loop(ctx->epfd, &ctx->ls, 1 /*use_pool*/);
    close_listen_set(&ctx->ls);
    close(ctx->epfd);
    free(ctx);
    return NULL;
}

int server_run(struct server_config *cfg)
{
    signal(SIGINT, sig_handler);
    signal(SIGTERM, sig_handler);
    signal(SIGPIPE, SIG_IGN);
    signal(SIGCHLD, SIG_IGN);

    const char *mode_str =
        cfg->io_mode == IO_MODE_EPOLL ? "epoll" : cfg->io_mode == IO_MODE_THREADPOOL ? "threadpool"
                                                                                     : "combined";

    printf("sysinfo_nfs: io_mode=%s threads=%d\n", mode_str, cfg->num_threads);
    printf("NFS     %s:%d (UDP+TCP)\n", cfg->bind_addr, cfg->nfs_port);
    printf("MOUNT   %s:%d (UDP+TCP)\n", cfg->bind_addr, cfg->mount_port);
    printf("PORTMAP %s:%d (UDP+TCP)\n", cfg->bind_addr, cfg->portmap_port);
    fflush(stdout);

    if (cfg->io_mode == IO_MODE_COMBINED)
    {
        int n = cfg->num_threads > 0 ? cfg->num_threads : 4;

        if (threadpool_init(&g_pool, n) != 0)
        {
            fprintf(stderr, "threadpool_init failed\n");
            return -1;
        }

        pthread_t *threads = malloc((size_t)n * sizeof(pthread_t));
        for (int t = 0; t < n; t++)
        {
            combined_ctx_t *ctx = malloc(sizeof(*ctx));
            if (make_listen_set(cfg, &ctx->ls) != 0)
            {
                fprintf(stderr, "socket creation failed for worker %d "
                                "(need root for ports < 1024?)\n",
                        t);
                close_listen_set(&ctx->ls);
                free(ctx);
                free(threads);
                return -1;
            }
            ctx->epfd = epoll_create1(0);
            epoll_add_listen_set(ctx->epfd, &ctx->ls);
            pthread_create(&threads[t], NULL, combined_worker, ctx);
        }

        while (g_running)
            pause();

        for (int t = 0; t < n; t++)
            pthread_join(threads[t], NULL);
        free(threads);
        threadpool_destroy(&g_pool);
        return 0;
    }

    /* ── THREADPOOL / EPOLL: single socket set, main thread drives epoll ── */
    listen_set_t ls;
    if (make_listen_set(cfg, &ls) != 0)
    {
        fprintf(stderr, "Failed to create sockets (need root for ports < 1024?)\n");
        close_listen_set(&ls);
        return -1;
    }

    int use_pool = (cfg->io_mode == IO_MODE_THREADPOOL);
    if (use_pool && threadpool_init(&g_pool, cfg->num_threads) != 0)
    {
        fprintf(stderr, "threadpool_init failed\n");
        return -1;
    }

    int epfd = epoll_create1(0);
    epoll_add_listen_set(epfd, &ls);

    run_epoll_loop(epfd, &ls, use_pool);

    close(epfd);
    close_listen_set(&ls);
    if (use_pool)
        threadpool_destroy(&g_pool);
    return 0;
}
