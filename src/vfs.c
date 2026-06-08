#include "vfs.h"
#include "config.h"
#include <string.h>
#include <stdio.h>
#include <stdlib.h>

/* таблица дескрипторов /fs */
fs_node_t      g_fs_table[FS_TABLE_SIZE];
uint32_t       g_fs_next_id = 10000;
int            g_fs_mutex_init = 0;
pthread_mutex_t g_fs_table_lock;
static int     g_fs_victim = 0;   /* указатель вытеснения (round-robin) */

static void slot_set(int i, const char *relpath) {
    g_fs_table[i].valid  = 1;
    g_fs_table[i].fileid = g_fs_next_id++;
    strncpy(g_fs_table[i].path, relpath, sizeof(g_fs_table[i].path) - 1);
    g_fs_table[i].path[sizeof(g_fs_table[i].path) - 1] = '\0';
}

uint32_t fs_table_alloc(const char *relpath) {
    pthread_mutex_lock(&g_fs_table_lock);
    /* может, путь уже есть в таблице */
    for (int i = 0; i < FS_TABLE_SIZE; i++) {
        if (g_fs_table[i].valid && strcmp(g_fs_table[i].path, relpath) == 0) {
            uint32_t id = g_fs_table[i].fileid;
            pthread_mutex_unlock(&g_fs_table_lock);
            return id;
        }
    }
    /* свободный слот */
    for (int i = 0; i < FS_TABLE_SIZE; i++) {
        if (!g_fs_table[i].valid) {
            slot_set(i, relpath);
            uint32_t id = g_fs_table[i].fileid;
            pthread_mutex_unlock(&g_fs_table_lock);
            return id;
        }
    }
    /* таблица полна — вытесняем самую старую запись по кругу (round-robin),
     * чтобы /fs не падал с ENOSPC при обходе большого дерева; старый handle
     * вытесненной записи станет ESTALE, и клиент перезапросит путь заново */
    int v = g_fs_victim;
    g_fs_victim = (g_fs_victim + 1) % FS_TABLE_SIZE;
    slot_set(v, relpath);
    uint32_t id = g_fs_table[v].fileid;
    pthread_mutex_unlock(&g_fs_table_lock);
    return id;
}

/* Копирует путь по fileid в буфер вызывающего ПОД МЬЮТЕКСОМ (иначе другой
 * поток мог бы переписать запись прямо во время чтения). 1 — нашли, 0 — нет. */
int fs_table_path(uint32_t fileid, char *out, size_t cap) {
    pthread_mutex_lock(&g_fs_table_lock);
    for (int i = 0; i < FS_TABLE_SIZE; i++) {
        if (g_fs_table[i].valid && g_fs_table[i].fileid == fileid) {
            strncpy(out, g_fs_table[i].path, cap - 1);
            out[cap - 1] = '\0';
            pthread_mutex_unlock(&g_fs_table_lock);
            return 1;
        }
    }
    pthread_mutex_unlock(&g_fs_table_lock);
    return 0;
}

/* Переименование в таблице путей. File handle у нас кодирует путь, а клиент
 * после rename продолжает использовать СТАРЫЙ handle (NFS handle обязан быть
 * стабильным). Поэтому переписываем путь у существующих записей: и у самого
 * объекта, и у всего, что лежало под ним (если переименовали каталог), —
 * тогда старые handle'ы продолжают указывать на актуальный путь. */
void fs_table_rename(const char *old_rel, const char *new_rel) {
    pthread_mutex_lock(&g_fs_table_lock);
    size_t oldlen = strlen(old_rel);
    for (int i = 0; i < FS_TABLE_SIZE; i++) {
        if (!g_fs_table[i].valid) continue;
        char *p = g_fs_table[i].path;
        /* если по новому пути уже была запись — она теперь устарела */
        if (strcmp(p, new_rel) == 0) { g_fs_table[i].valid = 0; continue; }
        if (strcmp(p, old_rel) == 0) {
            /* сам переименованный объект */
            strncpy(p, new_rel, sizeof(g_fs_table[i].path) - 1);
            p[sizeof(g_fs_table[i].path) - 1] = '\0';
        } else if (strncmp(p, old_rel, oldlen) == 0 && p[oldlen] == '/') {
            /* объект внутри переименованного каталога: меняем префикс пути */
            char buf[4096];
            snprintf(buf, sizeof(buf), "%s%s", new_rel, p + oldlen);
            strncpy(p, buf, sizeof(g_fs_table[i].path) - 1);
            p[sizeof(g_fs_table[i].path) - 1] = '\0';
        }
    }
    pthread_mutex_unlock(&g_fs_table_lock);
}

void vfs_init(void) {
    memset(g_fs_table, 0, sizeof(g_fs_table));
    pthread_mutex_init(&g_fs_table_lock, NULL);
    g_fs_mutex_init = 1;
    /* заранее заводим корень /fs */
    fs_table_alloc("/");
}

/* атрибуты для статичных каталогов */
static void fill_dir_attrs(vfs_attrs_t *a, uint32_t fileid, uint32_t mode) {
    a->ftype      = 2; /* каталог */
    a->mode       = 0040000u | mode;
    a->nlink      = 2;
    a->uid        = 0;
    a->gid        = 0;
    a->size       = 4096;
    a->fileid     = fileid;
    a->atime_sec  = a->mtime_sec = a->ctime_sec = 0;
    a->atime_usec = a->mtime_usec = a->ctime_usec = 0;
}

/* корневой каталог "/" */
static int root_getattr(vfs_attrs_t *a) {
    fill_dir_attrs(a, 1, 0555);
    return VFS_OK;
}

static int root_lookup(const char *name, vfs_fh_t *out, vfs_attrs_t *a) {
    if (strcmp(name, "fs") == 0) {
        vfs_fh_set(out, VFS_FS_DIR, 2, "fs");
        fill_dir_attrs(a, 2, 0755);
        return VFS_OK;
    }
    if (strcmp(name, "processes") == 0) {
        vfs_fh_set(out, VFS_PROC_DIR, 3, "processes");
        fill_dir_attrs(a, 3, 0555);
        return VFS_OK;
    }
    if (strcmp(name, "users") == 0) {
        vfs_fh_set(out, VFS_USER_DIR, 4, "users");
        fill_dir_attrs(a, 4, 0555);
        return VFS_OK;
    }
    if (strcmp(name, "sessions") == 0) {
        vfs_fh_set(out, VFS_SESS_DIR, 5, "sessions");
        fill_dir_attrs(a, 5, 0555);
        return VFS_OK;
    }
    return VFS_ENOENT;
}

static const char *root_names[] = { "fs", "processes", "users", "sessions" };
static const uint32_t root_ids[] = { 2, 3, 4, 5 };

static int root_readdir(uint32_t cookie, vfs_dirent_t *ents,
                        int max, int *num, int *eof) {
    const int total = 4;
    *num = 0;
    for (int i = (int)cookie; i < total && *num < max; i++) {
        strncpy(ents[*num].name, root_names[i], VFS_NAMELEN - 1);
        ents[*num].name[VFS_NAMELEN - 1] = '\0';
        ents[*num].fileid = root_ids[i];
        (*num)++;
    }
    *eof = ((int)cookie + *num >= total);
    return VFS_OK;
}

/* верхнеуровневая маршрутизация по типу дескриптора */

int vfs_getattr(const vfs_fh_t *fh, vfs_attrs_t *a) {
    switch (fh->type) {
    case VFS_ROOT:
        return root_getattr(a);
    case VFS_FS_DIR:
    case VFS_FS_NODE:
        return vfs_fs_getattr(fh, a);
    case VFS_PROC_DIR:
    case VFS_PROC_FILE:
        return vfs_proc_getattr(fh, a);
    case VFS_USER_DIR:
    case VFS_USER_FILE:
        return vfs_users_getattr(fh, a);
    case VFS_SESS_DIR:
    case VFS_SESS_FILE:
        return vfs_sess_getattr(fh, a);
    default:
        return VFS_ESTALE;
    }
}

int vfs_lookup(const vfs_fh_t *dir, const char *name,
               vfs_fh_t *out_fh, vfs_attrs_t *out_attrs) {
    switch (dir->type) {
    case VFS_ROOT:      return root_lookup(name, out_fh, out_attrs);
    case VFS_FS_DIR:
    case VFS_FS_NODE:   return vfs_fs_lookup(dir, name, out_fh, out_attrs);
    case VFS_PROC_DIR:  return vfs_proc_lookup(name, out_fh, out_attrs);
    case VFS_USER_DIR:  return vfs_users_lookup(name, out_fh, out_attrs);
    case VFS_SESS_DIR:  return vfs_sess_lookup(name, out_fh, out_attrs);
    default:            return VFS_ENOTDIR;
    }
}

int vfs_read(const vfs_fh_t *fh, uint64_t offset, uint32_t count,
             uint8_t *buf, uint32_t *bytes_read) {
    switch (fh->type) {
    case VFS_FS_NODE:    return vfs_fs_read(fh, offset, count, buf, bytes_read);
    case VFS_PROC_FILE:  return vfs_proc_read(fh, offset, count, buf, bytes_read);
    case VFS_USER_FILE:  return vfs_users_read(fh, offset, count, buf, bytes_read);
    case VFS_SESS_FILE:  return vfs_sess_read(fh, offset, count, buf, bytes_read);
    default:             return VFS_EISDIR;
    }
}

int vfs_readlink(const vfs_fh_t *fh, char *buf, uint32_t cap) {
    if (fh->type == VFS_FS_NODE)
        return vfs_fs_readlink(fh, buf, cap);
    return VFS_EINVAL;
}

int vfs_readdir(const vfs_fh_t *dir, uint32_t cookie,
                vfs_dirent_t *ents, int max, int *num, int *eof) {
    switch (dir->type) {
    case VFS_ROOT:      return root_readdir(cookie, ents, max, num, eof);
    case VFS_FS_DIR:
    case VFS_FS_NODE:   return vfs_fs_readdir(dir, cookie, ents, max, num, eof);
    case VFS_PROC_DIR:  return vfs_proc_readdir(cookie, ents, max, num, eof);
    case VFS_USER_DIR:  return vfs_users_readdir(cookie, ents, max, num, eof);
    case VFS_SESS_DIR:  return vfs_sess_readdir(cookie, ents, max, num, eof);
    default:            return VFS_ENOTDIR;
    }
}

int vfs_write(const vfs_fh_t *fh, uint64_t offset,
              const uint8_t *buf, uint32_t count, uint32_t *written) {
    if (fh->type == VFS_FS_NODE)
        return vfs_fs_write(fh, offset, buf, count, written);
    if (fh->type == VFS_PROC_FILE) {
        int r = vfs_proc_write(fh, (const char*)buf, count);
        /* говорим, что записали весь буфер - иначе клиент увидит "короткую
         * запись" и сочтёт это ошибкой ввода-вывода */
        if (r == VFS_OK) *written = count;
        return r;
    }
    return VFS_EROFS;
}

int vfs_create(const vfs_fh_t *dir, const char *name, uint32_t mode,
               vfs_fh_t *out_fh, vfs_attrs_t *out_attrs) {
    if (dir->type == VFS_FS_DIR || dir->type == VFS_FS_NODE)
        return vfs_fs_create(dir, name, mode, out_fh, out_attrs);
    if (dir->type == VFS_PROC_DIR)
        return vfs_proc_create(name, mode, out_fh, out_attrs);
    return VFS_EROFS;
}

int vfs_remove(const vfs_fh_t *dir, const char *name) {
    if (dir->type == VFS_FS_DIR || dir->type == VFS_FS_NODE)
        return vfs_fs_remove(dir, name);
    return VFS_EROFS;
}

int vfs_mkdir(const vfs_fh_t *dir, const char *name, uint32_t mode,
              vfs_fh_t *out_fh, vfs_attrs_t *out_attrs) {
    if (dir->type == VFS_FS_DIR || dir->type == VFS_FS_NODE)
        return vfs_fs_mkdir(dir, name, mode, out_fh, out_attrs);
    return VFS_EROFS;
}

int vfs_rmdir(const vfs_fh_t *dir, const char *name) {
    if (dir->type == VFS_FS_DIR || dir->type == VFS_FS_NODE)
        return vfs_fs_rmdir(dir, name);
    return VFS_EROFS;
}

int vfs_rename(const vfs_fh_t *from_dir, const char *from_name,
               const vfs_fh_t *to_dir, const char *to_name) {
    int from_fs = (from_dir->type == VFS_FS_DIR || from_dir->type == VFS_FS_NODE);
    int to_fs   = (to_dir->type   == VFS_FS_DIR || to_dir->type   == VFS_FS_NODE);
    if (from_fs && to_fs)
        return vfs_fs_rename(from_dir, from_name, to_dir, to_name);
    return VFS_EROFS;
}

int vfs_setattr(const vfs_fh_t *fh, const vfs_attrs_t *attrs, uint32_t mask) {
    if (fh->type == VFS_FS_NODE || fh->type == VFS_FS_DIR)
        return vfs_fs_setattr(fh, attrs, mask);
    /* управляющие файлы /processes: молча принимаем усечение при открытии,
     * чтобы запись команды (например "kill") через O_WRONLY|O_TRUNC работала */
    if (fh->type == VFS_PROC_FILE)
        return VFS_OK;
    return VFS_EROFS;
}
