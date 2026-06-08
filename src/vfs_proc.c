#include "vfs.h"
#include "config.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <fcntl.h>
#include <unistd.h>
#include <dirent.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include "getdents.h"
#include <errno.h>
#include <signal.h>
#include <ctype.h>
#include <time.h>

#define PROC_FILE_SIZE  65536u
#define PROC_DIR_INODE  3u

/* управляющий файл /processes/spawn: пишем сюда команду - порождается процесс */
#define PROC_SPAWN_NAME    "spawn"
#define PROC_SPAWN_FILEID  199999u
static const char SPAWN_HELP[] =
    "Запишите сюда командную строку, чтобы запустить процесс, например:\n"
    "  echo 'sleep 600' > /mnt/processes/spawn\n";

static int is_pid_dir(const char *name) {
    if (!name || !*name) return 0;
    for (const char *p = name; *p; p++)
        if (!isdigit((unsigned char)*p)) return 0;
    return 1;
}

/* найти имя пользователя по uid в /etc/passwd; если нет - оставляем "" */
static void uid_to_name(uint32_t uid, char *out, size_t cap) {
    out[0] = '\0';
    int fd = open("/etc/passwd", O_RDONLY);
    if (fd < 0) return;
    char buf[65536];
    ssize_t n = read(fd, buf, sizeof(buf) - 1);
    close(fd);
    if (n <= 0) return;
    buf[n] = '\0';
    char *line = buf;
    while (*line) {
        char *nl = strchr(line, '\n');
        if (nl) *nl = '\0';
        /* формат строки: имя:пароль:uid:... */
        char *c1 = strchr(line, ':');
        if (c1) {
            char *c2 = strchr(c1 + 1, ':');
            if (c2) {
                if ((uint32_t)atoi(c2 + 1) == uid) {
                    size_t nlen = (size_t)(c1 - line);
                    if (nlen >= cap) nlen = cap - 1;
                    memcpy(out, line, nlen);
                    out[nlen] = '\0';
                    return;
                }
            }
        }
        if (!nl) break;
        line = nl + 1;
    }
}

/* getattr */
int vfs_proc_getattr(const vfs_fh_t *fh, vfs_attrs_t *a) {
    memset(a, 0, sizeof(*a));
    if (fh->type == VFS_PROC_DIR) {
        a->ftype  = 2; /* каталог */
        a->mode   = 0040555u;
        a->nlink  = 2;
        a->size   = 4096;
        a->fileid = PROC_DIR_INODE;
        return VFS_OK;
    }
    /* обычный файл процесса */
    if (strcmp(fh->name, PROC_SPAWN_NAME) == 0) {
        a->ftype  = 1;
        a->mode   = 0100666u;            /* управляющий файл, доступен всем на запись */
        a->nlink  = 1;
        a->size   = sizeof(SPAWN_HELP) - 1;
        a->fileid = PROC_SPAWN_FILEID;
        return VFS_OK;
    }
    a->ftype  = 1; /* reg */
    a->mode   = 0100644u;
    a->nlink  = 1;
    a->size   = PROC_FILE_SIZE;
    a->fileid = fh->fileid;
    /* время берём из самого /proc/<pid> */
    char path[64];
    snprintf(path, sizeof(path), "/proc/%s", fh->name);
    struct stat st;
    if (stat(path, &st) == 0) {
        a->mtime_sec = (uint32_t)st.st_mtime;
        a->ctime_sec = (uint32_t)st.st_ctime;
        a->atime_sec = (uint32_t)st.st_atime;
    }
    return VFS_OK;
}

/* lookup */
int vfs_proc_lookup(const char *name, vfs_fh_t *out, vfs_attrs_t *a) {
    if (strcmp(name, PROC_SPAWN_NAME) == 0) {
        vfs_fh_set(out, VFS_PROC_FILE, PROC_SPAWN_FILEID, PROC_SPAWN_NAME);
        memset(a, 0, sizeof(*a));
        a->ftype  = 1;
        a->mode   = 0100666u;
        a->nlink  = 1;
        a->size   = sizeof(SPAWN_HELP) - 1;
        a->fileid = PROC_SPAWN_FILEID;
        return VFS_OK;
    }
    if (!is_pid_dir(name)) return VFS_ENOENT;
    char path[64];
    snprintf(path, sizeof(path), "/proc/%s", name);
    struct stat st;
    if (stat(path, &st) != 0) return VFS_ENOENT;

    uint32_t pid = (uint32_t)atoi(name);
    vfs_fh_set(out, VFS_PROC_FILE, 100000u + pid, name);

    memset(a, 0, sizeof(*a));
    a->ftype     = 1;
    a->mode      = 0100644u;
    a->nlink     = 1;
    a->size      = PROC_FILE_SIZE;
    a->fileid    = 100000u + pid;
    a->mtime_sec = (uint32_t)st.st_mtime;
    a->ctime_sec = (uint32_t)st.st_ctime;
    a->atime_sec = (uint32_t)st.st_atime;
    return VFS_OK;
}

/* readdir */
int vfs_proc_readdir(uint32_t cookie, vfs_dirent_t *ents,
                     int max, int *num, int *eof) {
    *num = 0;
    *eof = 1;

    int fd = open("/proc", O_RDONLY | O_DIRECTORY);
    if (fd < 0) return VFS_EIO;

    /* собираем список PID'ов */
    char pids[4096][16];
    int  cnt = 0;

    /* читаем каталог напрямую через getdents64 */
    char buf[65536];
    ssize_t nread;
    while ((nread = syscall(SYS_getdents64, fd, buf, sizeof(buf))) > 0) {
        for (ssize_t off = 0; off < nread; ) {
            struct lnx_dirent64 *d = (struct lnx_dirent64*)(buf + off);
            off += d->d_reclen;
            if (d->d_type != DT_DIR) continue;
            if (!is_pid_dir(d->d_name)) continue;
            if (cnt < 4096) {
                strncpy(pids[cnt], d->d_name, 15);
                pids[cnt][15] = '\0';
                cnt++;
            }
        }
    }
    close(fd);

    /* в листинге: индекс 0 - управляющий файл "spawn", дальше PID'ы */
    int total = cnt + 1;
    for (int i = (int)cookie; i < total && *num < max; i++) {
        if (i == 0) {
            strncpy(ents[*num].name, PROC_SPAWN_NAME, VFS_NAMELEN - 1);
            ents[*num].name[VFS_NAMELEN - 1] = '\0';
            ents[*num].fileid = PROC_SPAWN_FILEID;
        } else {
            uint32_t pid = (uint32_t)atoi(pids[i - 1]);
            strncpy(ents[*num].name, pids[i - 1], VFS_NAMELEN - 1);
            ents[*num].name[VFS_NAMELEN - 1] = '\0';
            ents[*num].fileid = 100000u + pid;
        }
        (*num)++;
    }
    *eof = ((int)cookie + *num >= total);
    return VFS_OK;
}

/* read: формируем текст с информацией о процессе */
static uint32_t generate_proc_content(const char *pid_str, char *out, uint32_t cap) {
    uint32_t pos = 0;
#define APPEND(fmt, ...) \
    do { int _n = snprintf(out + pos, cap - pos, fmt, ##__VA_ARGS__); \
         if (_n > 0) pos += (uint32_t)_n; } while(0)

    APPEND("PID: %s\n", pid_str);

    /* владелец: каталог /proc/<pid> принадлежит владельцу процесса */
    {
        char ppath[64];
        struct stat pst;
        snprintf(ppath, sizeof(ppath), "/proc/%s", pid_str);
        if (stat(ppath, &pst) == 0) {
            char uname[64];
            uid_to_name(pst.st_uid, uname, sizeof(uname));
            APPEND("User: %s (uid=%u)\n", uname[0] ? uname : "?", pst.st_uid);
        }
    }

    /* путь к исполняемому файлу */
    char link_path[64], exe[4096];
    snprintf(link_path, sizeof(link_path), "/proc/%s/exe", pid_str);
    ssize_t rlen = readlink(link_path, exe, sizeof(exe) - 1);
    if (rlen > 0) { exe[rlen] = '\0'; APPEND("Exe: %s\n", exe); }
    else            APPEND("Exe: (unknown)\n");

    /* аргументы командной строки */
    char cpath[64];
    snprintf(cpath, sizeof(cpath), "/proc/%s/cmdline", pid_str);
    int cfd = open(cpath, O_RDONLY);
    if (cfd >= 0) {
        char cbuf[4096];
        ssize_t cr = read(cfd, cbuf, sizeof(cbuf) - 1);
        close(cfd);
        if (cr > 0) {
            cbuf[cr] = '\0';
            /* в cmdline аргументы разделены нулями - меняем их на пробелы */
            for (ssize_t i = 0; i < cr - 1; i++)
                if (cbuf[i] == '\0') cbuf[i] = ' ';
            APPEND("Cmdline: %s\n", cbuf);
        }
    }

    /* из status берём только нужные поля */
    char spath[64];
    snprintf(spath, sizeof(spath), "/proc/%s/status", pid_str);
    int sfd = open(spath, O_RDONLY);
    if (sfd >= 0) {
        char sbuf[8192];
        ssize_t sr = read(sfd, sbuf, sizeof(sbuf) - 1);
        close(sfd);
        if (sr > 0) {
            sbuf[sr] = '\0';
            const char *want[] = {"Name:", "State:", "Uid:", "Gid:",
                                  "PPid:", "Threads:", "VmRSS:", NULL};
            char *line = sbuf;
            while (*line) {
                char *nl = strchr(line, '\n');
                if (nl) *nl = '\0';
                for (int i = 0; want[i]; i++) {
                    if (strncmp(line, want[i], strlen(want[i])) == 0) {
                        APPEND("%s\n", line);
                        break;
                    }
                }
                if (!nl) break;
                line = nl + 1;
            }
        }
    }

    /* открытые файловые дескрипторы */
    char fdpath[64];
    snprintf(fdpath, sizeof(fdpath), "/proc/%s/fd", pid_str);
    int dfd = open(fdpath, O_RDONLY | O_DIRECTORY);
    if (dfd >= 0) {
        APPEND("FDs:\n");
        char gbuf[32768];
        ssize_t gn;
        while ((gn = syscall(SYS_getdents64, dfd, gbuf, sizeof(gbuf))) > 0) {
            for (ssize_t off = 0; off < gn; ) {
                struct lnx_dirent64 *de = (struct lnx_dirent64*)(gbuf + off);
                off += de->d_reclen;
                if (de->d_name[0] == '.') continue;
                char fdlpath[128], target[4096];
                snprintf(fdlpath, sizeof(fdlpath), "/proc/%s/fd/%s",
                         pid_str, de->d_name);
                ssize_t tl = readlink(fdlpath, target, sizeof(target) - 1);
                if (tl > 0) {
                    target[tl] = '\0';
                    APPEND("  %s -> %s\n", de->d_name, target);
                } else {
                    APPEND("  %s\n", de->d_name);
                }
                if (pos + 64 >= cap) goto done;
            }
        }
        close(dfd);
    }
done:
#undef APPEND
    return pos;
}

int vfs_proc_read(const vfs_fh_t *fh, uint64_t offset, uint32_t count,
                  uint8_t *buf, uint32_t *rd) {
    if (strcmp(fh->name, PROC_SPAWN_NAME) == 0) {
        uint32_t len = sizeof(SPAWN_HELP) - 1;
        *rd = 0;
        if (offset < len) {
            uint32_t avail = len - (uint32_t)offset;
            *rd = avail < count ? avail : count;
            memcpy(buf, SPAWN_HELP + offset, *rd);
        }
        return VFS_OK;
    }

    char *content = malloc(PROC_FILE_SIZE);
    if (!content) return VFS_EIO;

    uint32_t len = generate_proc_content(fh->name, content, PROC_FILE_SIZE);
    *rd = 0;
    if (offset < len) {
        uint32_t avail = len - (uint32_t)offset;
        *rd = avail < count ? avail : count;
        memcpy(buf, content + offset, *rd);
    }
    free(content);
    return VFS_OK;
}

/* fork + exec команды через шелл; возвращает pid потомка или -1 при ошибке */
static pid_t spawn_command(const char *cmd) {
    pid_t pid = fork();
    if (pid < 0) return -1;
    if (pid == 0) {
        setsid();
        execl("/bin/sh", "sh", "-c", cmd, (char*)NULL);
        _exit(127);
    }
    return pid;
}

/* write: kill / spawn */
int vfs_proc_write(const vfs_fh_t *fh, const char *data, uint32_t len) {
    char buf[4096];
    uint32_t cp = len < (uint32_t)(sizeof(buf) - 1) ? len : (uint32_t)(sizeof(buf) - 1);
    memcpy(buf, data, cp);
    buf[cp] = '\0';
    /* убираем пробелы по краям */
    char *p = buf;
    while (*p == ' ' || *p == '\n' || *p == '\r' || *p == '\t') p++;
    if (*p) {
        char *e = p + strlen(p) - 1;
        while (e > p && (*e == ' ' || *e == '\n' || *e == '\r' || *e == '\t'))
            *e-- = '\0';
    }

    /* файл /processes/spawn: записанная строка - это команда для запуска */
    if (strcmp(fh->name, PROC_SPAWN_NAME) == 0) {
        if (!*p) return VFS_EINVAL;
        return spawn_command(p) > 0 ? VFS_OK : VFS_EIO;
    }

    /* /processes/<pid>: "kill" посылает SIGTERM */
    if (strcmp(p, "kill") == 0) {
        int pid = atoi(fh->name);
        if (pid <= 1) return VFS_EPERM;
        /* наши spawn-процессы — лидеры своей группы (мы делали setsid),
         * поэтому шлём сигнал всей группе, чтобы заодно убить и потомков
         * (например sh + порождённый им sleep) */
        if (getpgid(pid) == pid)
            kill(-pid, SIGTERM);
        if (kill(pid, SIGTERM) == 0) return VFS_OK;
        return VFS_EPERM;
    }
    return VFS_EPERM;
}

/* create: запуск процесса / открытие существующего для управления */
int vfs_proc_create(const char *name, uint32_t mode,
                    vfs_fh_t *out, vfs_attrs_t *a) {
    (void)mode;

    /* файл "spawn" или существующий PID: при открытии с O_CREAT клиент шлёт
     * NFS CREATE; возвращаем уже существующий объект, чтобы следующий WRITE
     * прошёл успешно */
    if (strcmp(name, PROC_SPAWN_NAME) == 0 || is_pid_dir(name))
        return vfs_proc_lookup(name, out, a);

    /* "exec:<cmd>" - запуск нового процесса (альтернатива записи в spawn) */
    if (strncmp(name, "exec:", 5) != 0) return VFS_EPERM;
    const char *cmd = name + 5;

    pid_t pid = spawn_command(cmd);
    if (pid < 0) return VFS_EIO;
    /* возвращаем дескриптор только что созданного процесса */
    char pid_str[16];
    snprintf(pid_str, sizeof(pid_str), "%d", (int)pid);
    vfs_fh_set(out, VFS_PROC_FILE, 100000u + (uint32_t)pid, pid_str);
    memset(a, 0, sizeof(*a));
    a->ftype  = 1;
    a->mode   = 0100644u;
    a->nlink  = 1;
    a->size   = PROC_FILE_SIZE;
    a->fileid = 100000u + (uint32_t)pid;
    return VFS_OK;
}
