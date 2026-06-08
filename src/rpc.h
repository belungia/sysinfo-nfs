#pragma once
#include <stdint.h>
#include "xdr.h"

/* Тип RPC-сообщения */
#define RPC_CALL   0
#define RPC_REPLY  1

/* Статус ответа */
#define MSG_ACCEPTED  0
#define MSG_DENIED    1

/* Если ответ принят - детальный статус */
#define SUCCESS        0
#define PROG_UNAVAIL   1
#define PROG_MISMATCH  2
#define PROC_UNAVAIL   3
#define GARBAGE_ARGS   4
#define SYSTEM_ERR     5

/* Типы аутентификации */
#define AUTH_NONE  0
#define AUTH_SYS   1

/* Номера программ и версии */
#define MOUNT_PROGRAM  100005u
#define MOUNT_VERSION  1u
#define NFS_PROGRAM    100003u
#define NFS_VERSION    2u

/* Разобранный RPC-вызов */
typedef struct {
    uint32_t xid;
    uint32_t prog;
    uint32_t vers;
    uint32_t proc;
    uint32_t cred_flavor;
    uint32_t uid;      /* из AUTH_SYS */
    uint32_t gid;
    uint32_t args_off; /* смещение в исходном буфере, откуда идут аргументы */
} rpc_call_t;

/* разобрать входящий RPC CALL из буфера: 0 - успех, -1 - битый пакет */
int rpc_parse_call(const uint8_t *buf, uint32_t len, rpc_call_t *call);

/* записать шапку успешного ответа (MSG_ACCEPTED + SUCCESS) в x;
 * дальше вызывающий дописывает результат самой процедуры */
void rpc_reply_accepted(xbuf_t *x, uint32_t xid);

/* Ответы с ошибкой */
void rpc_reply_prog_unavail(xbuf_t *x, uint32_t xid);
void rpc_reply_prog_mismatch(xbuf_t *x, uint32_t xid, uint32_t lo, uint32_t hi);
void rpc_reply_proc_unavail(xbuf_t *x, uint32_t xid);
void rpc_reply_garbage(xbuf_t *x, uint32_t xid);
