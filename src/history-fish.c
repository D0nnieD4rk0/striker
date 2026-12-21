#define _GNU_SOURCE
#include "history-link.h"
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

int main(int argc, char **argv)
{
    const char *pid = getenv(ST_HIST_PID);
    int fd = hist_shell_fd();
    if (fd < 0 || !pid || atoi(pid) != getppid()) return 1;
    if (argc == 2 && !strcmp(argv[1], "arm")) {
        uint64_t ticket = hist_ticket(fd);
        if (!ticket) return 1;
        printf("%" PRIx64 "\n", ticket);
        return 0;
    }
    if (argc != 3) return 1;
    char *end;
    uint64_t ticket = strtoumax(argv[2], &end, 16);
    if (!ticket || *end) return 1;
    char bytes[ST_HIST_BYTES-1], answer[ST_HIST_ENTRY+1];
    if (!strcmp(argv[1], "disabled")) {
        (void)hist_exchange(fd, ticket, 'X', NULL, 0, answer);
        return 0;
    }
    if (strcmp(argv[1], "select")) return 1;
    size_t used = 0;
    while (used < sizeof bytes) {
        ssize_t n = read(STDIN_FILENO, bytes+used, sizeof bytes-used);
        if (n <= 0) break;
        used += n;
    }
    close(STDIN_FILENO); // Never drain unbounded output. Keep only complete records.
    while (used && bytes[used-1] != 0) --used;
    int n = hist_exchange(fd, ticket, 'D', bytes, used, answer);
    if (n > 0 && fwrite(answer, 1, (size_t)n+1, stdout) != (size_t)n+1) return 1;
    return 0;
}
