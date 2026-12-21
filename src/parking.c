#define _GNU_SOURCE
#include "native.h"
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <inttypes.h>
#include <linux/fs.h>
#include <poll.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/pidfd.h>
#include <sys/random.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <termios.h>
#include <time.h>
#include <unistd.h>

struct Park { int dir, fd; uint64_t id; };
_Static_assert(sizeof(struct JobWire) == 208, "JobWire ABI");
_Static_assert(sizeof(struct JobArgv) == 4360, "JobArgv ABI");

static bool private_dir(int fd)
{
    struct stat st;
    return fd >= 0 && fstat(fd, &st) == 0 && S_ISDIR(st.st_mode) &&
           st.st_uid == geteuid() && (st.st_mode & 0777) == 0700;
}

static int registry(bool create)
{
    const char *path = getenv("XDG_RUNTIME_DIR");
    if (!path || path[0] != '/') return -1;
    int base = open(path, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    if (!private_dir(base)) { st_close_fd(base); return -1; }
    if (create && mkdirat(base, "striker-jobs", 0700) < 0 && errno != EEXIST) { close(base); return -1; }
    int dir = openat(base, "striker-jobs", O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    close(base);
    if (!private_dir(dir)) { st_close_fd(dir); return -1; }
    return dir;
}

int st_jobs_available(void)
{
    // WAYLAND_SOCKET is a single inherited connection, not a reconnectable display.
    if (getenv("WAYLAND_SOCKET")) return 0;
    int fd = registry(true);
    st_close_fd(fd);
    return fd >= 0;
}

static void name_for(char name[19], uint64_t id) { snprintf(name, 19, "j-%016" PRIx64, id); }

/* Refer to our own already-validated directory FD. This pins the directory
   and avoids sun_path depending on the length of XDG_RUNTIME_DIR. */
static struct sockaddr_un address(int dir, const char *name)
{
    struct sockaddr_un addr = {.sun_family = AF_UNIX};
    snprintf(addr.sun_path, sizeof addr.sun_path, "/proc/self/fd/%d/%s", dir, name);
    return addr;
}

static bool ours(int fd)
{
    struct ucred peer;
    socklen_t len = sizeof peer;
    return getsockopt(fd, SOL_SOCKET, SO_PEERCRED, &peer, &len) == 0 &&
           len == sizeof peer && peer.uid == geteuid();
}

static bool is_entry(int dir, const char *name)
{
    struct stat st;
    return fstatat(dir, name, &st, AT_SYMLINK_NOFOLLOW) == 0 && S_ISSOCK(st.st_mode) &&
           st.st_uid == geteuid() && (st.st_mode & 0777) == 0600;
}

static int connect_entry(int dir, const char *name)
{
    if (!is_entry(dir, name)) return -1;
    int fd = socket(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
    if (fd < 0) return -1;
    struct sockaddr_un addr = address(dir, name);
    if (connect(fd, (struct sockaddr *)&addr, sizeof addr) == 0) {
        if (ours(fd)) return fd;
    } else if (errno == ECONNREFUSED) {
        // Published only after listen(), and names are never reused.
        (void)unlinkat(dir, name, 0);
    } else if (errno == EAGAIN) {
        close(fd);
        return -2; // Listener backlog full, not stale.
    }
    close(fd);
    return -1;
}

static uint64_t parse_name(const char *name)
{
    if (strlen(name) != 18 || name[0] != 'j' || name[1] != '-') return 0;
    uint64_t id = 0;
    for (int i = 2; i < 18; ++i) {
        unsigned d = (unsigned)(name[i]-'0');
        if (d > 9) {
            d = (unsigned)(name[i]-'a');
            if (d > 5) return 0;
            d += 10;
        }
        id = (id << 4) | d;
    }
    return id;
}

int st_jobs_list(struct JobWire *list, int cap, int timeout_ms)
{
    if (getenv("WAYLAND_SOCKET") || cap < 1 || cap > ST_JOB_LIMIT) return -1;
    int dir = registry(true);
    if (dir < 0) return -1;
    DIR *scan = fdopendir(dir);
    if (!scan) { close(dir); return -1; }
    struct pollfd pending[ST_JOB_LIMIT];
    int count = 0, open_count = 0;
    struct dirent *ent;
    for (int seen = 0; seen < 8*ST_JOB_LIMIT && count < cap && (ent = readdir(scan)); ++seen) {
        uint64_t id = parse_name(ent->d_name);
        if (!id) continue;
        int fd = connect_entry(dir, ent->d_name);
        if (fd == -1) continue;
        if (fd >= 0 && send(fd, "L", 1, MSG_NOSIGNAL | MSG_DONTWAIT) != 1) {
            close(fd);
            fd = -1;
        }
        open_count += fd >= 0;
        pending[count] = (struct pollfd){fd, POLLIN, 0};
        list[count].id = id;
        list[count++].len = 0;
    }
    closedir(scan);
    struct timespec time;
    clock_gettime(CLOCK_MONOTONIC, &time);
    int64_t deadline = time.tv_sec*1000LL+time.tv_nsec/1000000+timeout_ms;
    while (open_count > 0) {
        clock_gettime(CLOCK_MONOTONIC, &time);
        int64_t left = deadline-time.tv_sec*1000LL-time.tv_nsec/1000000;
        if (left <= 0 || poll(pending, (nfds_t)count, (int)left) <= 0) break;
        for (int i = 0; i < count; ++i) {
            if (!pending[i].revents) continue;
            uint8_t packet[ST_JOB_LABEL+1];
            ssize_t n = recv(pending[i].fd, packet, sizeof packet, MSG_DONTWAIT | MSG_TRUNC);
            if (n >= 1 && n <= (ssize_t)sizeof packet && packet[0] == 'L') {
                list[i].len = (int32_t)n-1;
                memcpy(list[i].bytes, packet+1, (size_t)n-1);
            }
            close(pending[i].fd);
            pending[i].fd = -1;
            --open_count;
        }
    }
    for (int i = 0; i < count; ++i) st_close_fd(pending[i].fd);
    return count;
}

static bool target_live(int life, int master, int session, int group)
{
    struct pollfd exited = {life, POLLIN, 0};
    return getsid(group) == session && getpgid(group) == group && tcgetpgrp(master) == group &&
           poll(&exited, 1, 0) == 0;
}

void st_jobs_snapshot(int master, int session, int group, int with_args, struct JobArgv *out)
{
    int life = -1, dir = -1, status = -1, args = -1, exe = -1;
    out->exe_len = out->args_len = 0;
    if (group <= 0 || session <= 0 || fcntl(master, F_GETFD) < 0) goto finish;
    life = pidfd_open(group, 0);
    if (life < 0 || !target_live(life, master, session, group)) goto finish;
    char path[32];
    snprintf(path, sizeof path, "/proc/%d", group);
    dir = open(path, O_PATH | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW);
    struct stat st;
    if (dir < 0 || fstat(dir, &st) < 0 || st.st_uid != geteuid()) goto finish;
    status = openat(dir, "status", O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK);
    char info[2049];
    ssize_t len = status < 0 ? -1 : read(status, info, sizeof info-1);
    if (len <= 0) goto finish;
    info[len] = '\0';
    char *uid_line = strstr(info, "\nUid:\t");
    unsigned real, effective, saved, fs;
    if (!uid_line || sscanf(uid_line+6, "%u%u%u%u", &real, &effective, &saved, &fs) != 4 ||
        real != geteuid() || effective != real || saved != real || fs != real ||
        !target_live(life, master, session, group)) goto finish;
    exe = openat(dir, "exe", O_PATH | O_CLOEXEC);
    if (exe < 0) goto finish;
    snprintf(path, sizeof path, "/proc/self/fd/%d", exe);
    char full[4096];
    len = readlink(path, full, sizeof full);
    if (len <= 0 || len == (ssize_t)sizeof full) goto finish;
    const char *slash = memrchr(full, '/', (size_t)len);
    const char *base = slash ? slash+1 : full;
    len -= base-full;
    if (len <= 0 || len > ST_JOB_EXE) goto finish;
    if (with_args) args = openat(dir, "cmdline", O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK);
    if (args >= 0) {
        ssize_t n = read(args, out->args, sizeof out->args);
        if (n > 0) out->args_len = (int32_t)n;
    }
    struct stat seen, current;
    if (fstat(exe, &seen) < 0 || fstatat(dir, "exe", &current, 0) < 0 ||
        seen.st_dev != current.st_dev || seen.st_ino != current.st_ino ||
        fstat(dir, &st) < 0 || st.st_uid != geteuid() || !target_live(life, master, session, group)) goto finish;
    memcpy(out->exe, base, (size_t)len);
    out->exe_len = (int32_t)len;
 finish:
    if (!out->exe_len) { explicit_bzero(out->args, sizeof out->args); out->args_len = 0; }
    st_close_fd(exe);
    st_close_fd(args);
    st_close_fd(status);
    st_close_fd(dir);
    st_close_fd(life);
    st_close_fd(master);
}

void st_jobs_unpublish(uintptr_t lease)
{
    struct Park *p = (void *)lease;
    if (!p) return;
    char name[19];
    name_for(name, p->id);
    (void)unlinkat(p->dir, name, 0);
    close(p->fd);
    close(p->dir);
    free(p);
}

uintptr_t st_jobs_publish(void)
{
    if (getenv("WAYLAND_SOCKET")) return 0;
    int dir = registry(true);
    if (dir < 0) return 0;
    struct Park *p = malloc(sizeof *p);
    int fd = socket(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
    if (!p || fd < 0) goto fail;
    uint64_t id;
    if (getrandom(&id, sizeof id, GRND_NONBLOCK) != (ssize_t)sizeof id || !id) goto fail;
    char name[19], temporary[19];
    name_for(name, id);
    memcpy(temporary, name, sizeof temporary);
    temporary[0] = 't';
    struct sockaddr_un addr = address(dir, temporary);
    if (bind(fd, (struct sockaddr *)&addr, sizeof addr) < 0) goto fail;
    if (fchmodat(dir, temporary, 0600, 0) < 0 || listen(fd, 16) < 0 ||
        renameat2(dir, temporary, dir, name, RENAME_NOREPLACE) < 0) {
        (void)unlinkat(dir, temporary, 0);
        goto fail;
    }
    *p = (struct Park){dir, fd, id};
    return (uintptr_t)p;
 fail:
    st_close_fd(fd);
    close(dir);
    free(p);
    return 0;
}

int st_jobs_fd(uintptr_t lease) { return ((struct Park *)lease)->fd; }

int st_jobs_signal(int fd)
{
    return send(fd, "J", 1, MSG_NOSIGNAL | MSG_DONTWAIT) == 1;
}

int st_jobs_response(int fd)
{
    char byte[2];
    ssize_t n = recv(fd, byte, sizeof byte, MSG_DONTWAIT | MSG_TRUNC);
    if (n < 0 && (errno == EAGAIN || errno == EINTR)) return 0;
    return n == 1 && byte[0] == 'J' ? 1 : -1;
}

int st_jobs_request(uint64_t id)
{
    int dir = registry(false);
    if (dir < 0 || getenv("WAYLAND_SOCKET")) { st_close_fd(dir); return -1; }
    char name[19];
    name_for(name, id);
    int fd = connect_entry(dir, name);
    close(dir);
    if (fd >= 0 && !st_jobs_signal(fd)) { close(fd); return -1; }
    return fd;
}

int st_jobs_accept(uintptr_t lease)
{
    int fd = accept4(st_jobs_fd(lease), NULL, NULL, SOCK_CLOEXEC | SOCK_NONBLOCK);
    if (fd < 0 || ours(fd)) return fd;
    close(fd);
    return -1;
}

int st_jobs_read_request(int fd)
{
    char byte;
    ssize_t n = recv(fd, &byte, 1, MSG_DONTWAIT | MSG_TRUNC);
    if (n < 0 && (errno == EAGAIN || errno == EINTR)) return 0;
    return n == 1 && (byte == 'J' || byte == 'L') ? byte : -1;
}

void st_jobs_send_label(int fd, const uint8_t *label, int len)
{
    if (len < 0 || len > ST_JOB_LABEL) return;
    struct iovec iov[] = {{(void *)"L", 1}, {(void *)label, (size_t)len}};
    struct msghdr msg = {.msg_iov = iov, .msg_iovlen = 2};
    (void)sendmsg(fd, &msg, MSG_NOSIGNAL | MSG_DONTWAIT);
}

static bool enter_directory(int fd)
{
    struct stat info;
    return fd >= 0 && fstat(fd, &info) == 0 && info.st_nlink && fchdir(fd) == 0;
}

/* Private socketpair for the fresh shell's first-frame handshake. Double-fork
   so a replacement can outlive this window, without accumulating children to
   reap. Only async-signal-safe operations on the fork side (render is threaded). */
extern char **environ;
int st_jobs_spawn(const char *config, uintptr_t term, int shell_group)
{
    if (getenv("WAYLAND_SOCKET")) return -1;
    int shell_dir = shell_group > 0 ? st_pty_shell_cwd(term, shell_group) : -1;
    const char *cwd = st_pty_cwd(term);
    int osc_dir = *cwd ? open(cwd, O_PATH | O_DIRECTORY | O_CLOEXEC) : -1;
    char *absolute = NULL;
    if ((shell_dir >= 0 || osc_dir >= 0) && *config && *config != '/') {
        char *start = getcwd(NULL, 0);
        if (!start || asprintf(&absolute, "%s/%s", start, config) < 0) {
            free(start);
            st_close_fd(shell_dir);
            st_close_fd(osc_dir);
            return -1;
        }
        free(start);
    }
    char *argv[] = {"striker", "--park-replacement", NULL, NULL, NULL};
    if (*config) { argv[2] = "--config-file"; argv[3] = absolute ? absolute : (char *)config; }
    int sides[2];
    if (socketpair(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC | SOCK_NONBLOCK, 0, sides) < 0) {
        free(absolute);
        st_close_fd(shell_dir);
        st_close_fd(osc_dir);
        return -1;
    }
    pid_t pid = _Fork();
    if (pid == 0) {
        pid_t detached = _Fork();
        if (detached != 0) _exit(detached > 0 ? 0 : 1);
        if (setsid() < 0) _exit(1);
        if (!enter_directory(shell_dir)) (void)enter_directory(osc_dir);
        close(sides[0]);
        if (dup2(sides[1], 3) < 0 || fcntl(3, F_SETFD, 0) < 0 || close_range(4, ~0U, 0) < 0) _exit(1);
        execve("/proc/self/exe", argv, environ);
        _exit(127);
    }
    close(sides[1]);
    st_close_fd(shell_dir);
    st_close_fd(osc_dir);
    free(absolute);
    int status;
    pid_t got = -1;
    if (pid > 0) do got = waitpid(pid, &status, 0); while (got < 0 && errno == EINTR);
    if (got != pid || pid < 0 || !WIFEXITED(status) || WEXITSTATUS(status) != 0) {
        close(sides[0]);
        return -1;
    }
    return sides[0];
}

int st_jobs_spawn_channel(void)
{
    int type;
    socklen_t len = sizeof type;
    if (getsockopt(3, SOL_SOCKET, SO_TYPE, &type, &len) < 0 || type != SOCK_SEQPACKET || !ours(3) ||
        fcntl(3, F_SETFD, FD_CLOEXEC) < 0) return -1;
    return 3;
}
