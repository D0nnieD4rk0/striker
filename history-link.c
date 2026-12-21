#define _GNU_SOURCE
#include "history-link.h"
#include <errno.h>
#include <fcntl.h>
#include <inttypes.h>
#include <limits.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/random.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>

bool hist_sibling(char *path, const char *name)
{
    ssize_t n = readlink("/proc/self/exe", path, PATH_MAX);
    if (n <= 0 || n == PATH_MAX) return false;
    while (n > 0 && path[n-1] != '/') --n;
    size_t size = strlen(name)+1;
    if (!n || (size_t)n+size > PATH_MAX) return false;
    memcpy(path+n, name, size);
    return true;
}

bool hist_pair(int pair[2])
{
    int on = 1;
    if (socketpair(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC | SOCK_NONBLOCK, 0, pair) < 0) return false;
    if (setsockopt(pair[0], SOL_SOCKET, SO_PASSCRED, &on, sizeof on) == 0) return true;
    close(pair[0]); close(pair[1]);
    pair[0] = pair[1] = -1;
    return false;
}

int hist_shell_fd(void)
{
    const char *s = getenv(ST_HIST_FD);
    if (!s || !*s) return -1;
    char *end;
    long fd = strtol(s, &end, 10);
    return !*end && fd >= 10 && fd <= 1023 ? (int)fd : -1;
}

uint64_t hist_ticket(int fd)
{
    uint64_t ticket = 0, next;
    // A cancelled or unbound key may have left a ticket queued. Use only the newest.
    for (int i = 0; i < 64; ++i) {
        if (recv(fd, &next, sizeof next, MSG_DONTWAIT | MSG_TRUNC) != sizeof next) break;
        ticket = next;
    }
    return ticket;
}

int hist_exchange(int fd, uint64_t ticket, char kind, const char *bytes, size_t len,
                  char answer[ST_HIST_ENTRY+1])
{
    int pair[2];
    if (!ticket || len >= ST_HIST_BYTES ||
        socketpair(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC | SOCK_NONBLOCK, 0, pair) < 0) return 0;
    struct iovec iov[] = {{&kind, 1}, {&ticket, sizeof ticket}, {(void *)bytes, len}};
    union { struct cmsghdr align; char bytes[CMSG_SPACE(sizeof(int))]; } ancillary = {0};
    struct msghdr msg = {.msg_iov = iov, .msg_iovlen = 3,
                         .msg_control = ancillary.bytes, .msg_controllen = sizeof ancillary.bytes};
    struct cmsghdr *c = CMSG_FIRSTHDR(&msg);
    c->cmsg_level = SOL_SOCKET; c->cmsg_type = SCM_RIGHTS; c->cmsg_len = CMSG_LEN(sizeof(int));
    memcpy(CMSG_DATA(c), &pair[1], sizeof pair[1]);
    ssize_t sent = sendmsg(fd, &msg, MSG_DONTWAIT | MSG_NOSIGNAL);
    close(pair[1]);
    int n = 0;
    if (sent == (ssize_t)(1+sizeof ticket+len)) {
        struct pollfd p = {.fd = pair[0], .events = POLLIN};
        char ack;
        // If cancellation raced with the snapshot, no UI will acknowledge it.
        // Do not hold the shell for the full modal lifetime in that case.
        if (poll(&p, 1, 2000) > 0 && recv(pair[0], &ack, 1, MSG_DONTWAIT) == 1 && ack == 'A' &&
            poll(&p, 1, 120000) > 0) {
            ssize_t got = recv(pair[0], answer, ST_HIST_ENTRY, MSG_DONTWAIT | MSG_TRUNC);
            if (got > 0 && got <= ST_HIST_ENTRY) { n = (int)got; answer[n] = 0; }
        }
    }
    close(pair[0]);
    return n;
}

static bool fish_sender(pid_t child, pid_t shell)
{
    // Fish cannot pass SCM_RIGHTS from a builtin. Accept only the bundled
    // helper, as a live direct child of this shell, not any inherited-fd client.
    char proc[64], self[PATH_MAX];
    if (!hist_sibling(self, "striker-history-fish")) return false;
    snprintf(proc, sizeof proc, "/proc/%d/exe", child);
    struct stat expected, actual;
    if (stat(self, &expected) || stat(proc, &actual) ||
        expected.st_dev != actual.st_dev || expected.st_ino != actual.st_ino) return false;
    snprintf(proc, sizeof proc, "/proc/%d/stat", child);
    int fd = open(proc, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return false;
    ssize_t n = read(fd, self, sizeof self-1);
    close(fd);
    if (n <= 0) return false;
    self[n] = 0;
    char *end = strrchr(self, ')');
    int parent;
    return end && sscanf(end+1, " %*c %d", &parent) == 1 && parent == shell;
}

int hist_receive(struct HistLink *link, pid_t shell, bool fish, char *out)
{
    // 0: still waiting; -1: disabled; -2: closed; -3: no entries.
    // Registration is shell-only and contains no history.
    for (int i = 0; i < 16; ++i) {
        char kind;
        uint64_t ticket;
        struct iovec iov[] = {{&kind, 1}, {&ticket, sizeof ticket}, {out, out ? ST_HIST_BYTES-1 : 0}};
        union { struct cmsghdr align; char bytes[CMSG_SPACE(sizeof(struct ucred))+CMSG_SPACE(sizeof(int))]; } ctl;
        struct msghdr msg = {.msg_iov = iov, .msg_iovlen = 3,
                             .msg_control = ctl.bytes, .msg_controllen = sizeof ctl.bytes};
        ssize_t n = recvmsg(link->control, &msg, MSG_DONTWAIT | MSG_CMSG_CLOEXEC);
        if (n < 0) return errno == EAGAIN || errno == EINTR ? 0 : -2;
        struct ucred peer = {0};
        int reply = -1;
        bool extra = false;
        for (struct cmsghdr *c = CMSG_FIRSTHDR(&msg); c; c = CMSG_NXTHDR(&msg, c)) {
            if (c->cmsg_level != SOL_SOCKET) continue;
            if (c->cmsg_type == SCM_CREDENTIALS && c->cmsg_len == CMSG_LEN(sizeof peer))
                memcpy(&peer, CMSG_DATA(c), sizeof peer);
            if (c->cmsg_type == SCM_RIGHTS) {
                size_t count = c->cmsg_len < CMSG_LEN(0) ? 0 : (c->cmsg_len-CMSG_LEN(0))/sizeof(int);
                for (size_t j = 0; j < count; ++j) {
                    int fd;
                    memcpy(&fd, CMSG_DATA(c)+j*sizeof fd, sizeof fd);
                    if (reply < 0) reply = fd;
                    else { close(fd); extra = true; }
                }
            }
        }
        if (!(msg.msg_flags & (MSG_TRUNC | MSG_CTRUNC)) && !extra && peer.uid == geteuid()) {
            if (n == 1 && kind == 'R' && reply < 0 && peer.pid == shell) link->registered = true;
            // Only the fish editor binding can authorize its helper for this
            // request. An inherited rendezvous fd is not that authorization.
            if (fish && out && kind == 'A' && n >= 2 && n <= 17 && reply < 0 && peer.pid == shell) {
                char hex[17] = {0}, *end;
                size_t size = (size_t)n-1;
                size_t first = size < sizeof ticket ? size : sizeof ticket;
                memcpy(hex, &ticket, first);
                memcpy(hex+first, out, size-first);
                if (strtoumax(hex, &end, 16) == link->ticket && end == hex+size) link->armed = true;
            }
            if (out && link->ticket && n >= (ssize_t)(1+sizeof ticket) && ticket == link->ticket &&
                (kind == 'D' || (kind == 'X' && n == (ssize_t)(1+sizeof ticket))) && reply >= 0 &&
                (fish ? link->armed && fish_sender(peer.pid, shell) : peer.pid == shell)) {
                link->ticket = 0;
                if (kind == 'D' && n > (ssize_t)(1+sizeof ticket) &&
                    send(reply, "A", 1, MSG_DONTWAIT | MSG_NOSIGNAL) == 1) {
                    link->reply = reply;
                    return (int)(n-1-sizeof ticket);
                }
                close(reply);
                return kind == 'X' ? -1 : -3;
            }
        }
        if (reply >= 0) close(reply);
        if (n == 0) return -2;
    }
    return 0;
}

int hist_request(struct HistLink *link, pid_t shell)
{
    (void)hist_receive(link, shell, false, NULL); // Drop late replies from cancelled requests.
    if (!link->registered) return 0;
    uint64_t ticket;
    if (getrandom(&ticket, sizeof ticket, GRND_NONBLOCK) != sizeof ticket || !ticket ||
        send(link->control, &ticket, sizeof ticket, MSG_DONTWAIT | MSG_NOSIGNAL) != sizeof ticket) return 0;
    link->ticket = ticket;
    link->armed = false;
    return 1;
}
