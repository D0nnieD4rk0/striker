#ifndef STRIKER_HISTORY_LINK_H
#define STRIKER_HISTORY_LINK_H
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <sys/types.h>

/* A per-shell SOCK_SEQPACKET rendezvous, not a PTY output protocol. */
enum { ST_HIST_BYTES = 64*1024, ST_HIST_ITEMS = 256, ST_HIST_ENTRY = 4096 };
#define ST_HIST_KEY "\033[104;6u"
#define ST_HIST_FD "STRIKER_HISTORY_FD"
#define ST_HIST_PID "STRIKER_HISTORY_PID"
#define ST_HIST_HELPER "STRIKER_HISTORY_HELPER"
struct HistLink { int control, reply; uint64_t ticket; bool registered, armed; };

bool hist_sibling(char *path, const char *name);
bool hist_pair(int pair[2]);
int hist_shell_fd(void);
uint64_t hist_ticket(int fd);
int hist_exchange(int fd, uint64_t ticket, char kind, const char *bytes, size_t len,
                  char answer[ST_HIST_ENTRY+1]);
int hist_request(struct HistLink *link, pid_t shell);
int hist_receive(struct HistLink *link, pid_t shell, bool fish, char *out);
#endif
