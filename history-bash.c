#include <config.h>
#include "history-link.h"
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>
#include <shell.h>
#include <builtins.h>
#include <execute_cmd.h>
#include <readline/readline.h>
#include <readline/history.h>

extern void initialize_readline(void);
extern int enable_history_list, remember_on_history, running_trap, parse_and_execute_level;
extern char *current_readline_line;
static int control = -1;
static pid_t owner;

static bool timestamp(const char *s, size_t len, char comment)
{
    if (len < 2 || s[0] != comment) return false;
    for (size_t i = 1; i < len; ++i) if (s[i] < '0' || s[i] > '9') return false;
    return true;
}

/* Bash doesn't rebase its Readline list when HISTFILE changes. Take a bounded
   snapshot of the current, explicit file instead: ordinary lines or Bash's
   timestamp-delimited records. Never history -r into the interactive list. */
static int snapshot(const char *path, char *out)
{
    enum { SCAN = 128*1024 };
    char input[SCAN], head[64];
    int fd = open(path, O_RDONLY | O_CLOEXEC | O_NONBLOCK);
    if (fd < 0) return -1;
    struct stat st;
    if (fstat(fd, &st) || !S_ISREG(st.st_mode) || st.st_uid != geteuid()) { close(fd); return -1; }
    off_t offset = st.st_size > SCAN ? st.st_size-SCAN : 0;
    ssize_t got = pread(fd, input, sizeof input, offset);
    ssize_t first = offset ? pread(fd, head, sizeof head, 0) : got;
    close(fd);
    if (got <= 0 || first <= 0) return got == 0 ? 0 : -1;
    char comment = history_comment_char ? history_comment_char : '#';
    const char *base = offset ? head : input;
    const char *nl = memchr(base, '\n', first);
    bool stamped = nl && timestamp(base, (size_t)(nl-base), comment);
    const char *end = input+got;
    const char *at = input;
    if (offset) {
        nl = memchr(at, '\n', (size_t)(end-at));
        if (!nl) return 0;
        at = nl+1; // The first line may be a fragment.
    }
    struct Record { const char *text; size_t len; } records[ST_HIST_ITEMS];
    unsigned items = 0;
    const char *entry = NULL;
    bool boundary = false;
    for (; at < end; at = nl+1) {
        nl = memchr(at, '\n', (size_t)(end-at));
        if (!nl) break; // Do not expose an incomplete append / short read.
        if (stamped && !timestamp(at, (size_t)(nl-at), comment)) {
            if (boundary && !entry) entry = at;
            continue;
        }
        if (!stamped) entry = at;
        const char *stop = stamped ? at : nl;
        if (stamped && entry && stop > entry) --stop; // Strip only the record separator.
        if (entry && stop > entry && stop-entry <= ST_HIST_ENTRY && !memchr(entry, 0, (size_t)(stop-entry)))
            records[items++ % ST_HIST_ITEMS] = (struct Record){entry, (size_t)(stop-entry)};
        entry = NULL;
        boundary = true;
    }
    if (stamped && entry && at == end && end-entry > 1 && end-entry-1 <= ST_HIST_ENTRY &&
        !memchr(entry, 0, (size_t)(end-entry-1)))
        records[items++ % ST_HIST_ITEMS] = (struct Record){entry, (size_t)(end-entry-1)};
    size_t size = 0;
    for (unsigned i = 0; i < items && i < ST_HIST_ITEMS; ++i) {
        struct Record r = records[(items-i-1) % ST_HIST_ITEMS];
        if (size+r.len+1 >= ST_HIST_BYTES) break;
        memcpy(out+size, r.text, r.len);
        size += r.len;
        out[size++] = 0;
    }
    return (int)size;
}

static int browse(int repeat, int key)
{
    (void)repeat; (void)key;
    if (getpid() != owner || !interactive_shell || executing_builtin || running_trap ||
        subshell_environment || parse_and_execute_level || current_readline_line || !rl_dispatching) return 0;
    uint64_t ticket = hist_ticket(control);
    if (!ticket) return 0;
    char bytes[ST_HIST_BYTES], answer[ST_HIST_ENTRY+1];
    const char *path = get_string_value("HISTFILE");
    bool enabled = enable_history_list == 1 && remember_on_history && path && *path;
    int len = enabled ? snapshot(path, bytes) : -1;
    int n = hist_exchange(control, ticket, len >= 0 ? 'D' : 'X', bytes, len > 0 ? (size_t)len : 0, answer);
    if (n > 0 && !memchr(answer, 0, (size_t)n)) rl_insert_text(answer);
    return 0;
}

static int install(WORD_LIST *args)
{
    const char *pid = getenv(ST_HIST_PID);
    int fd = hist_shell_fd();
    if (args || !interactive_shell || fd < 0 || !pid || atoi(pid) != getpid() ||
        fcntl(fd, F_SETFD, FD_CLOEXEC) < 0 || send(fd, "R", 1, MSG_NOSIGNAL | MSG_DONTWAIT) != 1)
        return 1;
    control = fd;
    owner = getpid();
    initialize_readline();
    const char *maps[] = {"emacs-standard", "vi-insertion", "vi-movement"};
    for (unsigned i = 0; i < sizeof maps/sizeof *maps; ++i) {
        Keymap map = rl_get_keymap_by_name(maps[i]);
        if (map) rl_bind_keyseq_in_map(ST_HIST_KEY, browse, map);
    }
    return 0;
}

void striker_history_builtin_unload(char *name)
{
    (void)name;
    if (owner != getpid()) return;
    const char *maps[] = {"emacs-standard", "vi-insertion", "vi-movement"};
    for (unsigned i = 0; i < sizeof maps/sizeof *maps; ++i) {
        Keymap map = rl_get_keymap_by_name(maps[i]);
        int type;
        if (map && rl_function_of_keyseq(ST_HIST_KEY, map, &type) == browse && type == ISFUNC)
            rl_bind_keyseq_in_map(ST_HIST_KEY, NULL, map);
    }
    close(control);
    control = -1;
    owner = 0;
}

static char *docs[] = {"Enable the Striker history panel in this Bash session.", NULL};
struct builtin striker_history_struct = {"striker_history", install, BUILTIN_ENABLED, docs, "striker_history", 0};
