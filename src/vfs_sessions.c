#include "vfs.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <fcntl.h>
#include <unistd.h>
#include <utmp.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include "getdents.h"
#include <ctype.h>
#include <errno.h>
#include <time.h>
#include <dirent.h>

#define SESS_DIR_INODE  5u
#define SESS_FILE_SIZE  16384u

typedef struct {
    char     user[UT_NAMESIZE + 1];
    char     tty [UT_LINESIZE + 1];
    char     host[UT_HOSTSIZE + 1];
    time_t   login_time;
    pid_t    login_pid;
} session_t;

/* собрать активные сессии из /run/utmp */
static int read_sessions(session_t *sess, int max_sess) {
    int fd = open("/run/utmp", O_RDONLY);
    if (fd < 0) fd = open("/var/run/utmp", O_RDONLY);
    if (fd < 0) return 0;

    struct utmp entry;
    int count = 0;
    while (count < max_sess) {
        ssize_t n = read(fd, &entry, sizeof(entry));
        if (n <= 0) break;
        if ((size_t)n < sizeof(entry)) break;
        if (entry.ut_type != USER_PROCESS) continue;
        if (!entry.ut_user[0]) continue;

        /* пропускаем дубли по имени пользователя */
        int found = 0;
        for (int i = 0; i < count; i++) {
            if (strncmp(sess[i].user, entry.ut_user, UT_NAMESIZE) == 0) {
                found = 1;
                break;
            }
        }
        if (!found) {
            strncpy(sess[count].user, entry.ut_user, UT_NAMESIZE);
            sess[count].user[UT_NAMESIZE] = '\0';
            strncpy(sess[count].tty,  entry.ut_line, UT_LINESIZE);
            sess[count].tty[UT_LINESIZE] = '\0';
            strncpy(sess[count].host, entry.ut_host, UT_HOSTSIZE);
            sess[count].host[UT_HOSTSIZE] = '\0';
            sess[count].login_time = (time_t)entry.ut_tv.tv_sec;
            sess[count].login_pid  = entry.ut_pid;
            count++;
        }
    }
    close(fd);
    return count;
}

/* найти процессы, принадлежащие пользователю (по /proc/<pid>/status) */
static int find_user_pids(const char *username, pid_t *pids, int max_pids) {
    /* сперва по /etc/passwd получаем uid пользователя */
    int fd = open("/etc/passwd", O_RDONLY);
    if (fd < 0) return 0;
    char buf[65536];
    ssize_t n = read(fd, buf, sizeof(buf) - 1);
    close(fd);
    if (n <= 0) return 0;
    buf[n] = '\0';

    uint32_t target_uid = (uint32_t)-1;
    char *line = buf;
    while (*line) {
        char *nl = strchr(line, '\n');
        if (nl) *nl = '\0';
        char copy[512];
        strncpy(copy, line, sizeof(copy) - 1);
        copy[sizeof(copy) - 1] = '\0';
        /* формат: имя:пароль:uid:... */
        char *f0 = copy;
        char *c1 = strchr(f0, ':');
        if (c1) {
            *c1 = '\0';
            if (strcmp(f0, username) == 0) {
                char *c2 = strchr(c1 + 1, ':');
                if (c2) target_uid = (uint32_t)atoi(c2 + 1);
                break;
            }
        }
        if (!nl) break;
        line = nl + 1;
    }
    if (target_uid == (uint32_t)-1) return 0;

    /* проходим по /proc */
    int dfd = open("/proc", O_RDONLY | O_DIRECTORY);
    if (dfd < 0) return 0;
    char dbuf[65536];
    ssize_t gn;
    int count = 0;
    while ((gn = syscall(SYS_getdents64, dfd, dbuf, sizeof(dbuf))) > 0 && count < max_pids) {
        for (ssize_t off = 0; off < gn && count < max_pids; ) {
            struct lnx_dirent64 *de = (struct lnx_dirent64*)(dbuf + off);
            off += de->d_reclen;
            if (de->d_type != DT_DIR) continue;
            int is_pid = 1;
            for (const char *p = de->d_name; *p; p++)
                if (!isdigit((unsigned char)*p)) { is_pid = 0; break; }
            if (!is_pid || !de->d_name[0]) continue;

            char spath[64];
            snprintf(spath, sizeof(spath), "/proc/%s/status", de->d_name);
            int sfd = open(spath, O_RDONLY);
            if (sfd < 0) continue;
            char sbuf[4096];
            ssize_t sr = read(sfd, sbuf, sizeof(sbuf) - 1);
            close(sfd);
            if (sr <= 0) continue;
            sbuf[sr] = '\0';

            /* ищем строку "Uid:\t<uid>\t..." */
            char *ul = strstr(sbuf, "\nUid:");
            if (!ul) ul = strstr(sbuf, "Uid:");
            else ul++;
            if (!ul) continue;
            uint32_t uid;
            if (sscanf(ul + 4, " %u", &uid) == 1 && uid == target_uid) {
                pids[count++] = (pid_t)atoi(de->d_name);
            }
        }
    }
    close(dfd);
    return count;
}

/* getattr */
int vfs_sess_getattr(const vfs_fh_t *fh, vfs_attrs_t *a) {
    memset(a, 0, sizeof(*a));
    if (fh->type == VFS_SESS_DIR) {
        a->ftype  = 2;
        a->mode   = 0040555u;
        a->nlink  = 2;
        a->size   = 4096;
        a->fileid = SESS_DIR_INODE;
        return VFS_OK;
    }
    a->ftype  = 1;
    a->mode   = 0100444u;
    a->nlink  = 1;
    a->size   = SESS_FILE_SIZE;
    a->fileid = fh->fileid;
    return VFS_OK;
}

/* lookup */
int vfs_sess_lookup(const char *name, vfs_fh_t *out, vfs_attrs_t *a) {
    session_t sess[256];
    int n = read_sessions(sess, 256);
    for (int i = 0; i < n; i++) {
        if (strcmp(sess[i].user, name) == 0) {
            uint32_t fid = 300000u + (vfs_hash(name) % 50000u);
            vfs_fh_set(out, VFS_SESS_FILE, fid, name);
            memset(a, 0, sizeof(*a));
            a->ftype  = 1;
            a->mode   = 0100444u;
            a->nlink  = 1;
            a->size   = SESS_FILE_SIZE;
            a->fileid = fid;
            return VFS_OK;
        }
    }
    return VFS_ENOENT;
}

/* readdir */
int vfs_sess_readdir(uint32_t cookie, vfs_dirent_t *ents,
                     int max, int *num, int *eof) {
    *num = 0;
    *eof = 1;
    session_t sess[256];
    int total = read_sessions(sess, 256);

    for (int i = (int)cookie; i < total && *num < max; i++) {
        uint32_t fid = 300000u + (vfs_hash(sess[i].user) % 50000u);
        strncpy(ents[*num].name, sess[i].user, VFS_NAMELEN - 1);
        ents[*num].name[VFS_NAMELEN - 1] = '\0';
        ents[*num].fileid = fid;
        (*num)++;
    }
    *eof = ((int)cookie + *num >= total);
    return VFS_OK;
}

/* read */
int vfs_sess_read(const vfs_fh_t *fh, uint64_t offset, uint32_t count,
                  uint8_t *buf, uint32_t *rd) {
    session_t sess[256];
    int n = read_sessions(sess, 256);
    session_t *s = NULL;
    for (int i = 0; i < n; i++) {
        if (strcmp(sess[i].user, fh->name) == 0) { s = &sess[i]; break; }
    }
    if (!s) return VFS_ENOENT;

    char content[SESS_FILE_SIZE];
    int len = 0;
    char timebuf[64];
    struct tm *tm_info = localtime(&s->login_time);
    strftime(timebuf, sizeof(timebuf), "%Y-%m-%d %H:%M:%S", tm_info);

    len += snprintf(content + len, sizeof(content) - (size_t)len,
        "User: %s\nTTY: %s\nHost: %s\nLoginTime: %s\nLoginPID: %d\n",
        s->user, s->tty, s->host[0] ? s->host : "(local)", timebuf,
        (int)s->login_pid);

    /* перечисляем все процессы этого пользователя */
    pid_t pids[1024];
    int np = find_user_pids(s->user, pids, 1024);
    if (np > 0) {
        len += snprintf(content + len, sizeof(content) - (size_t)len,
                        "Processes:");
        for (int i = 0; i < np && len < (int)sizeof(content) - 16; i++)
            len += snprintf(content + len, sizeof(content) - (size_t)len,
                            " %d", (int)pids[i]);
        len += snprintf(content + len, sizeof(content) - (size_t)len, "\n");
    }

    *rd = 0;
    if (len > 0 && offset < (uint64_t)len) {
        uint32_t avail = (uint32_t)len - (uint32_t)offset;
        *rd = avail < count ? avail : count;
        memcpy(buf, content + offset, *rd);
    }
    return VFS_OK;
}
