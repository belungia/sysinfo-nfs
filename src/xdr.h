#pragma once
#include <stdint.h>
#include <string.h>
#include <netinet/in.h>

/* буфер для XDR: всё в big-endian, выравнивание по 4 байта, без выделения памяти */
typedef struct
{
    uint8_t *data;
    uint32_t pos;
    uint32_t cap;
    int err;
} xbuf_t;

static inline void xbuf_init_r(xbuf_t *x, uint8_t *buf, uint32_t len)
{
    x->data = buf;
    x->pos = 0;
    x->cap = len;
    x->err = 0;
}
static inline void xbuf_init_w(xbuf_t *x, uint8_t *buf, uint32_t cap)
{
    x->data = buf;
    x->pos = 0;
    x->cap = cap;
    x->err = 0;
}
static inline int xbuf_ok(const xbuf_t *x)
{
    return x->err == 0;
}

static inline uint32_t xb_r32(xbuf_t *x)
{
    if (x->pos + 4 > x->cap)
    {
        x->err = 1;
        return 0;
    }
    uint32_t v;
    memcpy(&v, x->data + x->pos, 4);
    x->pos += 4;
    return ntohl(v);
}
static inline void xb_w32(xbuf_t *x, uint32_t v)
{
    if (x->pos + 4 > x->cap)
    {
        x->err = 1;
        return;
    }
    uint32_t n = htonl(v);
    memcpy(x->data + x->pos, &n, 4);
    x->pos += 4;
}
/* прочитать opaque переменной длины (длина + данные + добивка до 4 байт) */
static inline uint32_t xb_r_opaque(xbuf_t *x, void *out, uint32_t maxlen)
{
    uint32_t len = xb_r32(x);
    uint32_t padded = (len + 3u) & ~3u;
    if (x->pos + padded > x->cap)
    {
        x->err = 1;
        return 0;
    }
    if (out)
    {
        uint32_t cp = len < maxlen ? len : maxlen;
        memcpy(out, x->data + x->pos, cp);
    }
    x->pos += padded;
    return len;
}
/* записать opaque переменной длины */
static inline void xb_w_opaque(xbuf_t *x, const void *data, uint32_t len)
{
    uint32_t padded = (len + 3u) & ~3u;
    xb_w32(x, len);
    if (x->pos + padded > x->cap)
    {
        x->err = 1;
        return;
    }
    memcpy(x->data + x->pos, data, len);
    if (padded > len)
        memset(x->data + x->pos + len, 0, padded - len);
    x->pos += padded;
}
/* прочитать opaque фиксированной длины (без префикса длины - только данные + добивка) */
static inline void xb_r_fixed(xbuf_t *x, void *out, uint32_t len)
{
    uint32_t padded = (len + 3u) & ~3u;
    if (x->pos + padded > x->cap)
    {
        x->err = 1;
        return;
    }
    if (out)
        memcpy(out, x->data + x->pos, len);
    x->pos += padded;
}
/* записать opaque фиксированной длины */
static inline void xb_w_fixed(xbuf_t *x, const void *data, uint32_t len)
{
    uint32_t padded = (len + 3u) & ~3u;
    if (x->pos + padded > x->cap)
    {
        x->err = 1;
        return;
    }
    memcpy(x->data + x->pos, data, len);
    if (padded > len)
        memset(x->data + x->pos + len, 0, padded - len);
    x->pos += padded;
}
/* прочитать строку (с префиксом длины), в out кладём с завершающим нулём */
static inline uint32_t xb_r_str(xbuf_t *x, char *out, uint32_t maxout)
{
    uint32_t len = xb_r32(x);
    uint32_t padded = (len + 3u) & ~3u;
    if (x->pos + padded > x->cap)
    {
        x->err = 1;
        return 0;
    }
    if (out)
    {
        uint32_t cp = len < (maxout - 1) ? len : (maxout - 1);
        memcpy(out, x->data + x->pos, cp);
        out[cp] = '\0';
    }
    x->pos += padded;
    return len;
}
/* записать строку (с префиксом длины) */
static inline void xb_w_str(xbuf_t *x, const char *s)
{
    uint32_t len = (uint32_t)strlen(s);
    xb_w_opaque(x, s, len);
}
/* uint64 как два uint32 в big-endian, сначала старшее слово */
static inline void xb_w64(xbuf_t *x, uint64_t v)
{
    xb_w32(x, (uint32_t)(v >> 32));
    xb_w32(x, (uint32_t)(v & 0xffffffffu));
}
static inline uint64_t xb_r64(xbuf_t *x)
{
    uint64_t hi = xb_r32(x);
    uint64_t lo = xb_r32(x);
    return (hi << 32) | lo;
}

/* пропустить opaque: читаем длину и проматываем */
static inline void xb_skip_opaque(xbuf_t *x)
{
    uint32_t len = xb_r32(x);
    uint32_t padded = (len + 3u) & ~3u;
    if (x->pos + padded > x->cap)
    {
        x->err = 1;
        return;
    }
    x->pos += padded;
}
