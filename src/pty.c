#define _GNU_SOURCE
#include "native.h"
#include "history-link.h"
#include <sys/socket.h>
#include <errno.h>
#include <fcntl.h>
#include <glib.h>
#include <limits.h>
#include <locale.h>
#include <pty.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <poll.h>
#include <sys/pidfd.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <xkbcommon/xkbcommon-keysyms.h>
#include <termios.h>
#include <time.h>
#include <unistd.h>
#include <vterm.h>

enum { OUTPUT_LIMIT = 1024*1024, SYNC_MS = 200 };
enum { STATUS_WIRE_LIMIT = 8192, STATUS_APP_LIMIT = 48, STATUS_TITLE_LIMIT = 192,
       STATUS_BASE64_LIMIT = 4*((STATUS_TITLE_LIMIT+2)/3) };
enum StatusField { STATUS_KEY, STATUS_STATE, STATUS_APP, STATUS_TITLE, STATUS_KIND, STATUS_ID, STATUS_MSG };
struct StatusReport {
    bool collecting;
    enum StatusField field;
    unsigned seen;
    size_t wire, used;
    uint64_t next;
    const char *state;
    char value[STATUS_BASE64_LIMIT+1], app[STATUS_APP_LIMIT+1], title[STATUS_TITLE_LIMIT+1];
};
_Static_assert(STATUS_APP_LIMIT + sizeof " — "-1 + STATUS_TITLE_LIMIT + sizeof " [working]"-1 <= TITLE_LIMIT,
               "OSC 7501 title exceeds the title ABI");
_Static_assert(MARKS + 1 == VTERM_MAX_CHARS_PER_CELL, "libvterm cell capacity changed");
struct Line { int used; VTermLineInfo info; unsigned char data[]; };
struct Screen { VTermScreenCell *cells; unsigned char *protected; VTermLineInfo *info; };
struct Term {
    int fd, child_fd, status, rows, cols, cursor_visible, output_failed;
    pid_t child;
    VTerm *vt, *parser;
    VTermState *vstate;
    struct Screen screens[2];
    VTermScreenCell pen;
    bool reverse, hard_break, clear_below, switch_main, restore_main;
    VTermPos main_cursor, resize_cursor;
    int history_limit, resize_count;
    VTermPos prepared_cursor;
    int64_t prepared_end;
    struct Line **prepared_overflow;
    int prepared_overflow_count, prepared_history_count;
    int64_t *resize_anchors;
    VTermLineInfo *resize_info[2];
    struct Screen resize_screens[2];
    struct Line **resize_history, **overflow;
    int overflow_count;
    uint32_t extended_palette[256-16];
    VTermColor baseline_fg, baseline_bg, baseline_palette[16];
    VTermPos saved_pos[2];
    unsigned saved_cursor;
    unsigned char last_significant;
    bool lrmm;
    char cursor_command;
    int cursor_default;
    bool cursor_reset, cursor_overridden, saved_cursor_override;
    char cursor_action;
    bool sync_query;
    int64_t sync_deadline;
    bool sync_released;
    size_t input_at, input_end;
    char input[8192];
    bool notices, notice_ready;
    bool title_collecting, title_ready, title_reset;
    size_t title_used;
    char title[TITLE_LIMIT+1], title_candidate[TITLE_LIMIT+1];
    char ordinary_titles[2][TITLE_LIMIT+1], status_title[TITLE_LIMIT+1];
    struct StatusReport report;
    const char *screen_bytes;
    size_t screen_len, screen_prev_len;
    uint64_t screen_at;
    char screen_prev[sizeof "\x1b]7501;"];
    char cwd[4096], cwd_candidate[4096];
    int cwd_used;
    int osc_used;
    struct Notice notice;
    char osc[sizeof(struct Notice)+6]; // "notify;" + title + ';' + body (no NULs)
    const char *parse_bytes;
    size_t parse_len, prev_len;
    char prev[8];
    char *output;
    size_t head, tail, cap;
    size_t paste_start, paste_end; // Zero end means no paste in the write queue.
    struct PasteTarget paste_target;
    struct Terminal state;
    struct HistLink hist;
    int history_shell;
    uint32_t history_epoch;
    int oldest;
    unsigned mouse_buttons;
    bool quiet_mouse, probing_paste, bracketed;
    uint32_t paste_epoch;
    struct Line *lines[HISTORY_MAX];
};

static bool reserve_output(struct Term *t, size_t len)
{
    if (len > OUTPUT_LIMIT-(t->tail-t->head)) return false;
    if (len > t->cap-t->tail && t->head) {
        t->tail -= t->head;
        if (t->paste_end) {
            t->paste_start = t->paste_start > t->head ? t->paste_start-t->head : 0;
            t->paste_end -= t->head;
        }
        memmove(t->output, t->output+t->head, t->tail);
        t->head = 0;
    }
    if (len > t->cap-t->tail) {
        size_t cap = t->cap ? 2*t->cap : 256;
        while (cap < t->tail+len) cap *= 2;
        char *p = realloc(t->output, cap);
        if (!p) return false;
        t->output = p;
        t->cap = cap;
    }
    return true;
}

/* Keys, paste and libvterm replies share one ordered nonblocking write stream. */
static void enqueue(const char *bytes, size_t len, void *user)
{
    struct Term *t = user;
    // libvterm has no bracketed-mode getter. During a probe only observe
    // whether its paste API emitted a wrapper; don't touch the output queue.
    if (t->probing_paste) { t->bracketed |= len != 0; return; }
    if (!len || t->output_failed || t->quiet_mouse) return;
    if (!reserve_output(t, len)) { t->output_failed = 1; return; }
    memcpy(t->output+t->tail, bytes, len);
    t->tail += len;
}

static void set_title(struct Term *t, const char *title)
{
    if (!strcmp(t->title, title)) return;
    strcpy(t->title, title);
    t->title_ready = true;
}

static void update_title(struct Term *t)
{
    set_title(t, *t->status_title ? t->status_title : t->ordinary_titles[!!t->state.alternate]);
}

static bool title_char_safe(gunichar c)
{
    return !g_unichar_iscntrl(c) && g_unichar_type(c) != G_UNICODE_FORMAT && c != 0x2028 && c != 0x2029;
}

static void title_fragment(struct Term *t, VTermStringFragment frag)
{
    if (frag.initial) {
        t->title_used = 0;
        t->title_collecting = true;
    }
    if (!t->title_collecting) return;
    size_t n = TITLE_LIMIT-t->title_used;
    if (n > frag.len) n = frag.len;
    if (n) memcpy(t->title_candidate+t->title_used, frag.str, n);
    t->title_used += n;
    if (!frag.final) return;
    t->title_collecting = false;
    char *p = t->title_candidate, *out = p, *end = p+t->title_used;
    while (p < end) {
        if (!*p) { ++p; continue; }
        gunichar c = g_utf8_get_char_validated(p, end-p);
        if (c == (gunichar)-2) break;
        if (c == (gunichar)-1) { ++p; continue; }
        size_t len = g_utf8_next_char(p)-p;
        if (title_char_safe(c)) {
            memmove(out, p, len);
            out += len;
        }
        p += len;
    }
    *out = 0;
    strcpy(t->ordinary_titles[!!t->state.alternate], t->title_candidate);
    update_title(t);
}

int st_pty_take_title(uintptr_t term, char out[TITLE_LIMIT+1], int force)
{
    struct Term *t = (void *)term;
    if (!force && !t->title_ready) return 0;
    strcpy(out, t->title);
    t->title_ready = false;
    return 1;
}

static int term_prop(VTermProp prop, VTermValue *value, void *user)
{
    struct Term *t = user;
    if (prop == VTERM_PROP_TITLE) title_fragment(t, value->string);
    if (prop == VTERM_PROP_CURSORVISIBLE) t->cursor_visible = value->boolean;
    if (prop == VTERM_PROP_CURSORSHAPE) {
        int shape = value->number == VTERM_PROP_CURSORSHAPE_BLOCK ? CURSOR_BLOCK :
                    value->number == VTERM_PROP_CURSORSHAPE_BAR_LEFT ? CURSOR_BEAM :
                    value->number == VTERM_PROP_CURSORSHAPE_UNDERLINE ? CURSOR_UNDERLINE : t->cursor_default;
        if (t->state.cursor_shape != shape) {
            t->state.cursor_shape = shape;
            ++t->state.cursor_epoch;
        }
    }
    if (prop == VTERM_PROP_REVERSE) t->reverse = value->boolean;
    if (prop == VTERM_PROP_ALTSCREEN && t->state.alternate != value->boolean) {
        if (value->boolean) {
            vterm_state_get_cursorpos(t->vstate, &t->main_cursor);
            t->restore_main = false;
        }
        t->state.alternate = value->boolean;
        ++t->state.epoch;
        t->ordinary_titles[1][0] = 0;
        if (!t->state.alternate) t->status_title[0] = 0;
        t->report.collecting = false;
        t->title_collecting = false;
        update_title(t);
        t->title_ready = true;
    }
    if (prop == VTERM_PROP_MOUSE) {
        if (!!t->state.mouse != !!value->number) t->title_ready = true;
        t->state.mouse = value->number;
        // Don't carry libvterm's held buttons across a disabled reporting mode.
        if (!t->state.mouse) {
            ++t->state.mouse_epoch;
            t->quiet_mouse = true;
            st_pty_mouse_reset((uintptr_t)t);
            t->quiet_mouse = false;
        }
    }
    return 1;
}

static int smaller(int a, int b) { return a < b ? a : b; }
static int larger(int a, int b) { return a > b ? a : b; }

static VTermScreenCell blank_cell(struct Term *t)
{
    VTermScreenCell c = {.width = 1};
    vterm_state_get_default_colors(t->vstate, &c.fg, &c.bg);
    return c;
}

static VTermScreenCell erase_cell(struct Term *t, VTermLineInfo info)
{
    return (VTermScreenCell){.width = 1, .fg = t->pen.fg, .bg = t->pen.bg,
                            .attrs = {.dwl = info.doublewidth, .dhl = info.doubleheight}};
}

static int row_used(const VTermScreenCell *cells, int cols)
{
    while (cols && !cells[cols-1].chars[0]) --cols;
    return cols;
}

static int row_extent(const VTermScreenCell *cells, int cols)
{
    while (cols && !cells[cols-1].chars[0] && VTERM_COLOR_IS_DEFAULT_BG(&cells[cols-1].bg) &&
           !cells[cols-1].attrs.reverse) --cols;
    return cols;
}

static VTermScreenCell *line_cells(struct Line *line) { return (void *)line->data; }
static unsigned char *line_protected(struct Line *line) { return line->data + (size_t)line->used*sizeof(VTermScreenCell); }

static struct Line *history_line(struct Term *t, int index)
{
    return t->lines[(t->oldest + index) % HISTORY_MAX];
}

static void drop_oldest(struct Term *t)
{
    free(history_line(t, 0));
    t->oldest = (t->oldest + 1) % HISTORY_MAX;
    --t->state.history;
}

static void trim_overflow(struct Term *t, int limit)
{
    while (t->overflow_count > limit) free(t->overflow[--t->overflow_count]);
    if (!t->overflow_count) {
        free(t->overflow);
        t->overflow = NULL;
    }
}

int st_pty_set_history_limit(uintptr_t term, int limit)
{
    struct Term *t = (void *)term;
    if (limit < 0 || limit > HISTORY_MAX) return 0;
    t->history_limit = limit;
    trim_overflow(t, limit);
    while (t->state.history > limit-t->overflow_count) drop_oldest(t);
    return 1;
}

static struct Line *make_line(int count, const VTermScreenCell *cells,
                              const unsigned char *protected, VTermLineInfo info)
{
    struct Line *line = malloc(sizeof *line + (size_t)count*(sizeof *cells + 1));
    if (!line) return NULL;
    line->used = count;
    line->info = info;
    memcpy(line_cells(line), cells, (size_t)count*sizeof *cells);
    memcpy(line_protected(line), protected, count);
    return line;
}

static void save_line(struct Term *t, int count, const VTermScreenCell *cells,
                      const unsigned char *protected, VTermLineInfo info)
{
    ++t->state.end;
    int limit = t->history_limit-t->overflow_count;
    if (!limit) return;
    struct Line *line = make_line(count, cells, protected, info);
    if (!line) { t->output_failed = 1; return; }
    if (t->state.history == limit) drop_oldest(t);
    t->lines[(t->oldest + t->state.history++) % HISTORY_MAX] = line;
}

static int clear_lines(void *user)
{
    struct Term *t = user;
    while (t->state.history) drop_oldest(t);
    trim_overflow(t, 0);
    ++t->state.epoch;
    return 1;
}

static struct Screen *active_screen(struct Term *t) { return &t->screens[t->state.alternate]; }

static bool allocate_screen(struct Screen *s, int rows, int cols)
{
    size_t n = (size_t)rows*cols;
    s->cells = calloc(n, sizeof *s->cells);
    s->protected = calloc(n, 1);
    s->info = calloc(rows, sizeof *s->info);
    return s->cells && s->protected && s->info;
}

static void free_screen(struct Screen *s)
{
    free(s->cells);
    free(s->protected);
    free(s->info);
}

static int set_pen(VTermAttr attr, VTermValue *value, void *user)
{
    struct Term *t = user;
    switch (attr) {
    case VTERM_ATTR_FOREGROUND: t->pen.fg = value->color; break;
    case VTERM_ATTR_BACKGROUND: t->pen.bg = value->color; break;
    case VTERM_ATTR_BOLD: t->pen.attrs.bold = value->boolean; break;
    case VTERM_ATTR_ITALIC: t->pen.attrs.italic = value->boolean; break;
    case VTERM_ATTR_REVERSE: t->pen.attrs.reverse = value->boolean; break;
    case VTERM_ATTR_CONCEAL: t->pen.attrs.conceal = value->boolean; break;
    default: break;
    }
    return 1;
}

static void blank_at(struct Screen *s, size_t at, VTermScreenCell blank)
{
    s->cells[at] = blank;
    s->protected[at] = 0;
}

static void erase_wide(struct Screen *s, size_t offset, int col, int cols, VTermScreenCell blank)
{
    size_t at = offset+col;
    if (s->cells[at].chars[0] == UINT32_MAX && col > 0 && s->cells[at-1].width == 2)
        blank_at(s, at-1, blank);
    if (s->cells[at].width == 2 && col+1 < cols) blank_at(s, at+1, blank);
}

static void fix_wide(struct Screen *s, size_t offset, int col, int cols, VTermScreenCell blank)
{
    size_t at = offset+col;
    if ((s->cells[at].width == 2 && (col+1 == cols || s->cells[at+1].chars[0] != UINT32_MAX)) ||
        (s->cells[at].chars[0] == UINT32_MAX && (!col || s->cells[at-1].width != 2))) blank_at(s, at, blank);
}

static int put_glyph(VTermGlyphInfo *glyph, VTermPos pos, void *user)
{
    struct Term *t = user;
    struct Screen *s = active_screen(t);
    const VTermLineInfo *info = vterm_state_get_lineinfo(t->vstate, pos.row);
    s->info[pos.row].continuation = info->continuation;
    size_t offset = (size_t)pos.row*t->cols;
    if (pos.col < 0 || glyph->width < 1 || glyph->width > 2 || pos.col+glyph->width > t->cols) return 1;
    VTermScreenCell blank = erase_cell(t, *info);
    for (int c = pos.col; c < pos.col+glyph->width; ++c) erase_wide(s, offset, c, t->cols, blank);
    size_t at = offset+pos.col;
    VTermScreenCell cell = t->pen;
    cell.attrs.dwl = glyph->dwl;
    cell.attrs.dhl = glyph->dhl;
    cell.width = glyph->width;
    for (int i = 0; i < VTERM_MAX_CHARS_PER_CELL && glyph->chars[i]; ++i) cell.chars[i] = glyph->chars[i];
    s->cells[at] = cell;
    s->protected[at] = glyph->protected_cell;
    for (int c = 1; c < glyph->width; ++c) {
        s->cells[at+c] = (VTermScreenCell){.chars = {UINT32_MAX}};
        s->protected[at+c] = glyph->protected_cell;
    }
    return 1;
}

static int erase_rect(VTermRect rect, int selective, void *user)
{
    struct Term *t = user;
    struct Screen *s = active_screen(t);
    for (int r = rect.start_row; r < rect.end_row; ++r) {
        size_t offset = (size_t)r*t->cols;
        VTermScreenCell blank = erase_cell(t, s->info[r]);
        bool full = rect.start_col == 0 && rect.end_col == t->cols;
        for (int c = rect.start_col; c < rect.end_col; ++c) {
            if (selective && s->protected[offset+c]) { full = false; continue; }
            erase_wide(s, offset, c, t->cols, blank);
            blank_at(s, offset+c, blank);
        }
        if (full) {
            s->info[r].continuation = 0;
            VTermLineInfo *info = (VTermLineInfo *)vterm_state_get_lineinfo(t->vstate, r);
            info->continuation = 0;
        }
    }
    return 1;
}

static int move_rect(VTermRect dest, VTermRect src, void *user)
{
    struct Term *t = user;
    struct Screen *s = active_screen(t);
    int rows = dest.end_row-dest.start_row, cols = dest.end_col-dest.start_col;
    for (int i = 0; i < rows; ++i) {
        int r = dest.start_row < src.start_row ? i : rows-1-i;
        size_t to = (size_t)(dest.start_row+r)*t->cols + dest.start_col;
        size_t from = (size_t)(src.start_row+r)*t->cols + src.start_col;
        memmove(s->cells+to, s->cells+from, (size_t)cols*sizeof *s->cells);
        memmove(s->protected+to, s->protected+from, cols);
    }
    return 1;
}

static int scroll_rect(VTermRect rect, int down, int right, void *user)
{
    struct Term *t = user;
    struct Screen *s = active_screen(t);
    int rows = rect.end_row-rect.start_row;
    if (down && rect.end_row == t->rows && !t->state.alternate) trim_overflow(t, 0);
    bool full = rect.start_col == 0 && rect.end_col == t->cols && !right;
    if (down && abs(down) < rows) ++t->state.edit_epoch;
    if (full && down > 0 && rect.start_row == 0 && !t->state.alternate) {
        for (int r = 0; r < smaller(down, rows); ++r) {
            size_t at = (size_t)r*t->cols;
            save_line(t, row_extent(s->cells+at, t->cols), s->cells+at, s->protected+at, s->info[r]);
        }
    }
    if (full && down) {
        VTermLineInfo *info = s->info+rect.start_row;
        int n = smaller(abs(down), rows);
        if (down > 0) {
            memmove(info, info+n, (size_t)(rows-n)*sizeof *info);
            memset(info+rows-n, 0, (size_t)n*sizeof *info);
            if (rect.start_row || t->state.alternate) info[0].continuation = 0;
        } else {
            memmove(info+n, info, (size_t)(rows-n)*sizeof *info);
            memset(info, 0, (size_t)n*sizeof *info);
            if (n < rows) info[n].continuation = 0;
        }
    }
    vterm_scroll_rect(rect, down, right, move_rect, erase_rect, t);
    if (full && down && rect.end_row < t->rows) s->info[rect.end_row].continuation = 0;
    if (!full) for (int r = rect.start_row; r < rect.end_row; ++r) {
        VTermScreenCell blank = erase_cell(t, s->info[r]);
        for (int col = larger(0, rect.start_col-1); col < smaller(t->cols, rect.end_col+1); ++col)
            fix_wide(s, (size_t)r*t->cols, col, t->cols, blank);
    }
    return 1;
}

static int line_info(int row, const VTermLineInfo *info, const VTermLineInfo *old, void *user)
{
    struct Term *t = user;
    struct Screen *s = active_screen(t);
    s->info[row].doublewidth = info->doublewidth;
    s->info[row].doubleheight = info->doubleheight;
    if (info->doublewidth != old->doublewidth || info->doubleheight != old->doubleheight) {
        size_t offset = (size_t)row*t->cols;
        int width = info->doublewidth ? t->cols/2 : t->cols;
        VTermScreenCell blank = erase_cell(t, *info);
        for (int c = 0; c < width; ++c) {
            s->cells[offset+c].attrs.dwl = info->doublewidth;
            s->cells[offset+c].attrs.dhl = info->doubleheight;
        }
        for (int c = width; c < t->cols; ++c) blank_at(s, offset+c, blank);
        if (width) fix_wide(s, offset, width-1, width, blank);
    }
    return 1;
}

struct RowSource {
    const VTermScreenCell *cells;
    const unsigned char *protected;
    VTermLineInfo info;
    int extent;
};

static struct RowSource main_row(struct Term *t, int row)
{
    if (row < 0 || row >= t->rows) {
        struct Line *line = row < 0 ? history_line(t, t->state.history+row) : t->overflow[row-t->rows];
        return (struct RowSource){line_cells(line), line_protected(line), line->info, line->used};
    }
    struct Screen *s = &t->screens[0];
    size_t offset = (size_t)row*t->cols;
    return (struct RowSource){s->cells+offset, s->protected+offset, s->info[row],
                              row_extent(s->cells+offset, t->cols)};
}

struct Flow {
    struct Term *term;
    int cols, col, overflow_limit, overflow_count;
    bool failed;
    int64_t row, cursor, history_begin, begin, end, mapped[32];
    struct Line **overflow;
    VTermLineInfo info;
    VTermScreenCell blank, *cells;
    unsigned char *protected;
};

static void flow_row(struct Flow *f, VTermLineInfo next)
{
    struct Term *t = f->term;
    if (f->cells) {
        if (f->row >= f->begin && f->row < f->end) {
            struct Screen *s = &t->resize_screens[0];
            int y = (int)(f->row-f->begin);
            size_t at = (size_t)y*f->cols;
            memcpy(s->cells+at, f->cells, (size_t)f->cols*sizeof *f->cells);
            memcpy(s->protected+at, f->protected, f->cols);
            s->info[y] = f->info;
        } else if (f->row >= f->history_begin && f->row < f->begin) {
            int i = (int)(f->row-f->history_begin);
            t->resize_history[i] = make_line(row_extent(f->cells, f->cols), f->cells, f->protected, f->info);
            if (!t->resize_history[i]) f->failed = true;
        } else if (f->row == f->end+f->overflow_count && f->overflow_count < f->overflow_limit) {
            struct Line *line = make_line(row_extent(f->cells, f->cols), f->cells, f->protected, f->info);
            if (line) f->overflow[f->overflow_count++] = line;
            else f->failed = true;
        }
        for (int c = 0; c < f->cols; ++c) f->cells[c] = f->blank;
        memset(f->protected, 0, f->cols);
    }
    ++f->row;
    f->col = 0;
    f->info = next;
}

static void layout_main(struct Flow *f, VTermPos cursor, int last, int history)
{
    struct Term *t = f->term;
    for (int r = -history; r <= last; ++r) {
        struct RowSource src = main_row(t, r);
        bool fixed = src.info.doublewidth;
        bool join = r > -history && f->cols != t->cols && src.info.continuation && !fixed &&
                    !main_row(t, r-1).info.doublewidth;
        if (fixed) src.info.continuation = 0;
        if (r == -history) f->info = src.info;
        else if (!join) flow_row(f, src.info);
        int limit = fixed ? f->cols/2 : f->cols;
        int used = smaller(src.extent, t->cols);
        if (f->cols != t->cols && !fixed) used = row_used(src.cells, used);
        if (fixed) used = smaller(used, limit);
        if (fixed && used && src.cells[used-1].width == 2) --used;
        int cursor_col = fixed ? smaller(cursor.col, limit-1) : cursor.col;
        int length = r == cursor.row ? larger(used, cursor_col+1) : used;
        int64_t old = (t->state.end+r)*t->cols;
        VTermLineInfo continuation = {.continuation = 1};
        for (int c = 0; c < length;) {
            int width = c < used && src.cells[c].width == 2 ? 2 : 1;
            if (f->col+width > f->cols) flow_row(f, continuation);
            if (!f->cells) {
                int64_t next = f->row*f->cols+f->col;
                if (r < t->rows) for (int i = 0; i < t->resize_count; ++i) {
                    int64_t a = t->resize_anchors[i];
                    if (a >= old+c && a < old+c+width) f->mapped[i] = next+(a-old-c);
                }
                if (r == cursor.row && cursor_col >= c && cursor_col < c+width) f->cursor = next+(cursor_col-c);
            } else if (c < used) {
                memcpy(f->cells+f->col, src.cells+c, (size_t)width*sizeof *f->cells);
                memcpy(f->protected+f->col, src.protected+c, width);
            }
            f->col += width;
            c += width;
        }
        if (f->cells) {
            int start = used;
            int col = f->col;
            if (!used && !join && f->col == length) col = 0;
            for (int c = start; c < src.extent && col+c-start < limit; ++c) {
                if (!src.cells[c].chars[0]) f->cells[col+c-start] = src.cells[c];
            }
            int paper = smaller(limit, col+src.extent-start);
            if (src.extent == t->cols && paper > f->col && paper < limit) {
                for (int c = paper; c < limit; ++c) f->cells[c] = f->cells[paper-1];
            }
        }
        if (!f->cells && r < t->rows) for (int i = 0; i < t->resize_count; ++i) {
            int64_t a = t->resize_anchors[i];
            if (a >= old+length && a < old+t->cols && (!fixed || a-old < limit)) {
                int col = smaller(f->cols-1, f->col+(int)(a-old-length));
                if (join && !length) col = smaller(f->cols-1, f->col);
                f->mapped[i] = f->row*f->cols+col;
            }
        }
    }
    flow_row(f, (VTermLineInfo){0});
}

static bool flow_main(struct Term *t, int rows, int cols, VTermPos cursor, int history_limit)
{
    struct Screen *scratch = &t->resize_screens[1];
    int history = t->state.history;
    int64_t first = t->state.end-history;
    int last = t->rows+t->overflow_count-1;
    while (last > cursor.row && !main_row(t, last).extent &&
           !main_row(t, last).info.continuation && !main_row(t, last).info.doublewidth) --last;
    struct Flow f = {.term = t, .cols = cols, .blank = blank_cell(t)};
    for (int i = 0; i < t->resize_count; ++i) f.mapped[i] = -1;
    layout_main(&f, cursor, last, history);
    int64_t visible = f.row > rows ? f.row-rows : 0;
    int64_t cursor_row = f.cursor/cols;
    if (cols == t->cols && visible < history+(int64_t)t->rows-rows) visible = history+(int64_t)t->rows-rows;
    if (visible > cursor_row) visible = cursor_row;
    f.begin = visible;
    f.end = visible+rows;
    if (f.row > f.end && history_limit) {
        f.overflow_limit = f.row-f.end < history_limit ? (int)(f.row-f.end) : history_limit;
        f.overflow = calloc(f.overflow_limit, sizeof *f.overflow);
        if (!f.overflow) return false;
    }
    int limit = history_limit-f.overflow_limit;
    f.history_begin = visible > limit ? visible-limit : 0;
    for (int i = 0; i < t->resize_count; ++i) {
        int64_t a = f.mapped[i];
        t->resize_anchors[i] = a >= f.history_begin*cols && a < f.end*cols ? first*cols+a : -1;
    }
    f.cells = scratch->cells;
    f.protected = scratch->protected;
    f.row = 0;
    for (int c = 0; c < cols; ++c) f.cells[c] = f.blank;
    layout_main(&f, cursor, last, history);
    f.blank = erase_cell(t, (VTermLineInfo){0});
    for (int c = 0; c < cols; ++c) f.cells[c] = f.blank;
    while (f.row < f.end) flow_row(&f, (VTermLineInfo){0});
    t->prepared_overflow = f.overflow;
    t->prepared_overflow_count = f.overflow_count;
    t->prepared_history_count = (int)(visible-f.history_begin);
    t->prepared_end = first+visible;
    t->prepared_cursor = (VTermPos){(int)(cursor_row-visible), (int)(f.cursor % cols)};
    return !f.failed;
}

static int resize_screen(int rows, int cols, VTermStateFields *fields, void *user)
{
    struct Term *t = user;
    int alt = t->state.alternate;
    VTermPos cursor = t->prepared_cursor;
    while (t->state.history) drop_oldest(t);
    t->oldest = 0;
    for (int i = 0; i < t->prepared_history_count; ++i) {
        t->lines[t->state.history++] = t->resize_history[i];
        t->resize_history[i] = NULL;
    }
    trim_overflow(t, 0);
    t->overflow = t->prepared_overflow;
    t->overflow_count = t->prepared_overflow_count;
    t->prepared_overflow = NULL;
    t->prepared_overflow_count = 0;
    t->state.end = t->prepared_end;
    struct Screen *out = &t->resize_screens[1], *old = &t->screens[1];
    VTermScreenCell blank = erase_cell(t, (VTermLineInfo){0});
    int skip = alt ? larger(0, fields->pos.row-rows+1) : 0;
    int width = smaller(cols, t->cols);
    for (int r = 0; r < rows; ++r) {
        size_t at = (size_t)r*cols;
        for (int c = 0; c < cols; ++c) blank_at(out, at+c, blank);
        if (r+skip >= t->rows) continue;
        size_t from = (size_t)(r+skip)*t->cols;
        memcpy(out->cells+at, old->cells+from, (size_t)width*sizeof *out->cells);
        memcpy(out->protected+at, old->protected+from, width);
        out->info[r] = old->info[r+skip];
        if (cols != t->cols || (!r && skip)) out->info[r].continuation = 0;
        if (width < t->cols && out->cells[at+width-1].width == 2) blank_at(out, at+width-1, blank);
    }
    if (alt) {
        t->main_cursor = cursor;
        t->restore_main = true;
        int limit = out->info[fields->pos.row-skip].doublewidth ? cols/2 : cols;
        cursor = (VTermPos){fields->pos.row-skip, smaller(fields->pos.col, limit-1)};
    }
    for (int i = 0; i < 2; ++i) {
        free_screen(&t->screens[i]);
        t->screens[i] = t->resize_screens[i];
        if (fields->lineinfos[i]) {
            free(fields->lineinfos[i]);
            fields->lineinfos[i] = t->resize_info[i];
            memcpy(fields->lineinfos[i], t->screens[i].info, (size_t)rows*sizeof *fields->lineinfos[i]);
            t->resize_info[i] = NULL;
        }
    }
    fields->pos = cursor;
    t->resize_cursor = cursor;
    t->rows = rows;
    t->cols = cols;
    return 1;
}

static const VTermStateCallbacks state_callbacks = {
    .putglyph = put_glyph, .scrollrect = scroll_rect, .moverect = move_rect, .erase = erase_rect,
    .setpenattr = set_pen, .settermprop = term_prop, .resize = resize_screen,
    .setlineinfo = line_info, .sb_clear = clear_lines
};

static void use_cursor_default(struct Term *t)
{
    static const int shapes[] = {VTERM_PROP_CURSORSHAPE_UNDERLINE, VTERM_PROP_CURSORSHAPE_BLOCK, VTERM_PROP_CURSORSHAPE_BAR_LEFT};
    VTermValue value = {.number = shapes[t->cursor_default]};
    vterm_state_set_termprop(t->vstate, VTERM_PROP_CURSORSHAPE, &value);
    value.boolean = false;
    vterm_state_set_termprop(t->vstate, VTERM_PROP_CURSORBLINK, &value);
}

static void reset_cursor_shape(struct Term *t)
{
    t->cursor_overridden = false;
    use_cursor_default(t);
    ++t->state.cursor_epoch;
}

void st_pty_set_cursor_default(uintptr_t term, int shape)
{
    struct Term *t = (void *)term;
    if (t->cursor_default == shape) return;
    t->cursor_default = shape;
    if (!t->cursor_overridden) use_cursor_default(t);
}

static void cursor_action(struct Term *t, char action)
{
    t->cursor_action = action;
}

static void begin_sync(struct Term *t)
{
    if (t->sync_deadline) return; // DECSET is idempotent, including the deadline.
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    t->sync_deadline = (int64_t)now.tv_sec*1000000000 + now.tv_nsec + SYNC_MS*1000000;
}

static void end_sync(struct Term *t, bool interrupted)
{
    if (!t->sync_deadline) return;
    t->sync_deadline = 0;
    t->sync_released = true;
    if (interrupted) {
        t->state.edit_placed = 0;
        ++t->state.edit_epoch;
    }
}

/* Use libvterm's parser without a screen to recognize the exact same atoms.
   The state fallback can't intercept CSI s: libvterm handles it as DECSLRM. */
static int parser_text(const char *bytes, size_t len, void *user)
{
    struct Term *t = user;
    t->state.edit_placed = 0;
    size_t i = 0;
    while (i < len && (unsigned char)bytes[i] >= 0x20 && bytes[i] != 0x7f) ++i;
    return (int)i;
}

static int parser_escape(const char *bytes, size_t len, void *user)
{
    struct Term *t = user;
    t->state.edit_placed = 0;
    if (len == 1 && (bytes[0] == 'D' || bytes[0] == 'E')) t->hard_break = true;
    if (len == 1 && (bytes[0] == '7' || bytes[0] == '8')) cursor_action(t, bytes[0]);
    if (len == 1 && bytes[0] == 'c') { // RIS
        end_sync(t, false);
        t->title_reset = t->cursor_reset = true;
        ++t->state.edit_epoch;
        t->lrmm = false;
        t->saved_cursor = 0;
        ++t->paste_epoch;
    }
    return 1;
}

static int parser_csi(const char *leader, const long *args, int count,
                      const char *intermed, char command, void *user)
{
    struct Term *t = user;
    bool dec = leader && !strcmp(leader, "?");
    if (command == 'J' && (!leader || dec) && !intermed && count) {
        long mode = CSI_ARG_OR(args[0], 0);
        if (mode == 0 || mode == 2) t->clear_below = true;
    }
    if (dec && intermed && !strcmp(intermed, "$") && command == 'p' && count == 1 && args[0] == 2026) {
        t->sync_query = true;
        return 1;
    }
    if (dec && !intermed && (command == 'h' || command == 'l')) {
        for (int i = 0; i < count; ++i) {
            long mode = CSI_ARG(args[i]);
            if (mode == 2026 && !CSI_ARG_HAS_MORE(args[i]) && !(i && CSI_ARG_HAS_MORE(args[i-1]))) {
                if (command == 'h') { begin_sync(t); t->state.edit_placed = 0; }
                else end_sync(t, false);
            } else if (mode != 25) t->state.edit_placed = 0;
            if (mode == 69) t->lrmm = command == 'h';
            if ((mode == 1048 || mode == 1049) && !CSI_ARG_HAS_MORE(args[i]) && !(i && CSI_ARG_HAS_MORE(args[i-1])))
                cursor_action(t, command == 'h' ? '7' : '8');
            if (command == 'l' && (mode == 47 || mode == 1047 || mode == 1049)) t->switch_main = true;
            // Invalidate even a disable/re-enable within the same PTY read.
            if (mode == 2004) ++t->paste_epoch;
        }
    } else {
        // A hidden TUI cursor is useful only when the repaint explicitly
        // places it after writing text, not where an arbitrary draw ends.
        if (!leader && !intermed && (command == 'H' || command == 'f'))
            t->state.edit_placed = t->sync_deadline != 0;
        else if (command != 'm') t->state.edit_placed = 0;
        // Full-height scrolls need not have a nonempty move rectangle.
        if (!leader && !intermed && (strchr("STLM", command) ||
            (command == 'J' && count == 1 && CSI_ARG(args[0]) == 2))) ++t->state.edit_epoch;
    }
    if (!leader && intermed && !strcmp(intermed, "!") && command == 'p') {
        end_sync(t, true); // DECSTR
        t->cursor_reset = true;
        t->lrmm = false;
        t->saved_cursor = 0;
        ++t->paste_epoch;
    } else if (!leader && !intermed && count == 1 && args[0] == CSI_ARG_MISSING &&
               (command == 'u' || (command == 's' && !t->lrmm))) {
        t->cursor_command = command;
    } else if (!leader && intermed && !strcmp(intermed, " ") && command == 'q' && count == 1) {
        if (args[0] == 0 || args[0] == CSI_ARG_MISSING) t->cursor_command = 'q';
        else if (args[0] >= 1 && args[0] <= 6) cursor_action(t, 'q');
    }
    return 1;
}

/* libvterm normalizes the numeric command and tolerates a missing ';'.
   Confirm the exact wire header at the callback's payload boundary, including
   when it spans inputs. All OSC recognition/framing is still libvterm's. */
static int parser_byte_before(struct Term *t, size_t at, size_t back)
{
    if (back <= at) return (unsigned char)t->parse_bytes[at-back];
    if (back-at <= t->prev_len) return (unsigned char)t->prev[t->prev_len-(back-at)];
    return -1;
}

static bool parser_prefix(struct Term *t, size_t at, const char *prefix)
{
    size_t len = strlen(prefix);
    for (size_t i = 0; i < len; ++i)
        if (parser_byte_before(t, at, len-i) != (unsigned char)prefix[i]) return false;
    return parser_byte_before(t, at, len+1) != 0x1b;
}

static enum StatusField status_field(const char *key)
{
    if (!strcmp(key, "state")) return STATUS_STATE;
    if (!strcmp(key, "app")) return STATUS_APP;
    if (!strcmp(key, "title")) return STATUS_TITLE;
    if (!strcmp(key, "kind")) return STATUS_KIND;
    if (!strcmp(key, "id")) return STATUS_ID;
    if (!strcmp(key, "msg")) return STATUS_MSG;
    return STATUS_KEY;
}

static bool status_value(struct StatusReport *r)
{
    r->value[r->used] = 0;
    if (r->field == STATUS_STATE) {
        static const char *const states[] = {"idle", "working", "blocked", "done", "error", "clear"};
        for (size_t i = 0; i < G_N_ELEMENTS(states); ++i) {
            if (!strcmp(r->value, states[i])) { r->state = states[i]; return true; }
        }
        return false;
    }
    if (r->field == STATUS_APP) {
        if (!r->used || r->used > STATUS_APP_LIMIT) return false;
        for (size_t i = 0; i < r->used; ++i) {
            unsigned char c = r->value[i];
            if (!g_ascii_isalnum(c) && c != '-' && c != '_' && c != '.') return false;
        }
        strcpy(r->app, r->value);
    }
    if (r->field == STATUS_TITLE) {
        if (!r->used) return true;
        if (r->used % 4) return false;
        guchar bytes[STATUS_TITLE_LIMIT+1];
        int step = 0;
        guint save = 0;
        size_t len = g_base64_decode_step(r->value, r->used, bytes, &step, &save);
        if (len > STATUS_TITLE_LIMIT || !g_utf8_validate((const char *)bytes, len, NULL)) return false;
        char canonical[STATUS_BASE64_LIMIT+1];
        step = 0;
        int pending = 0;
        size_t n = g_base64_encode_step(bytes, len, false, canonical, &step, &pending);
        n += g_base64_encode_close(false, canonical+n, &step, &pending);
        if (n != r->used || memcmp(r->value, canonical, n)) return false;
        const char *text = (const char *)bytes;
        for (const char *p = text; p < text+len; p = g_utf8_next_char(p)) {
            if (!title_char_safe(g_utf8_get_char(p))) return false;
        }
        memcpy(r->title, bytes, len);
        r->title[len] = 0;
    }
    return true;
}

static bool status_bytes(struct StatusReport *r, const char *bytes, size_t len)
{
    if (len > STATUS_WIRE_LIMIT-r->wire) return false;
    r->wire += len;
    for (size_t i = 0; i < len; ++i) {
        unsigned char c = bytes[i];
        if (c < 0x20 || c > 0x7e) return false;
        if (r->field == STATUS_KEY && c == '=') {
            r->value[r->used] = 0;
            enum StatusField field = status_field(r->value);
            if (field == STATUS_KEY || (r->seen & (1u << field))) return false;
            r->seen |= 1u << field;
            r->field = field;
            r->used = 0;
        } else if (c == ':') {
            if (r->field == STATUS_KEY || !status_value(r)) return false;
            r->field = STATUS_KEY;
            r->used = 0;
        } else if (r->field < STATUS_KIND) {
            if (r->used == sizeof r->value-1) return false;
            r->value[r->used++] = c;
        }
    }
    return true;
}

static int screen_byte_before(struct Term *t, size_t at, size_t back)
{
    if (back <= at) return (unsigned char)t->screen_bytes[at-back];
    if (back-at <= t->screen_prev_len) return (unsigned char)t->screen_prev[t->screen_prev_len-(back-at)];
    return -1;
}

static bool status_prefix(struct Term *t, size_t at)
{
    static const char prefix[] = "\x1b]7501;";
    size_t len = sizeof prefix-1;
    for (size_t i = 0; i < len; ++i) {
        if (screen_byte_before(t, at, len-i) != prefix[i]) return false;
    }
    return screen_byte_before(t, at, len+1) != '\x1b';
}

static int status_osc(int command, VTermStringFragment frag, void *user)
{
    if (command != 7501) return 0;
    struct Term *t = user;
    struct StatusReport *r = &t->report;
    size_t at = (uintptr_t)frag.str - (uintptr_t)t->screen_bytes;
    if (at > t->screen_len || frag.len > t->screen_len-at) { r->collecting = false; return 1; }
    if (frag.initial) {
        *r = (struct StatusReport){.collecting = status_prefix(t, at), .next = t->screen_at+at};
    }
    if (!r->collecting) return 1;
    size_t end = at+frag.len;
    uint64_t start = t->screen_at+at;
    bool split_st = frag.final && at == 0 && end == 0 && t->screen_len &&
                    t->screen_bytes[0] == '\\' && screen_byte_before(t, 0, 1) == '\x1b';
    if (start != r->next+(unsigned)split_st || !status_bytes(r, frag.str, frag.len)) {
        r->collecting = false;
        return 1;
    }
    r->next = t->screen_at+end;
    if (!frag.final) return 1;
    r->collecting = false;
    if (!split_st && (end >= t->screen_len ||
        (t->screen_bytes[end] != '\a' && !(t->screen_bytes[end] == '\x1b' &&
          end+1 < t->screen_len && t->screen_bytes[end+1] == '\\')))) return 1;
    if (r->field == STATUS_KEY || !status_value(r) || !r->state) return 1;
    char title[TITLE_LIMIT+1] = "";
    if (strcmp(r->state, "clear")) {
        if (!*r->app) return 1;
        snprintf(title, sizeof title, "%s%s%s [%s]", r->app, *r->title ? " — " : "", r->title, r->state);
    }
    strcpy(t->status_title, title);
    update_title(t);
    return 1;
}

static const VTermStateFallbacks state_fallbacks = {.osc = status_osc};

static int parser_control(unsigned char control, void *user)
{
    /* libvterm executes/ignores C0 and DEL between string fragments. Reject
       the entire request rather than joining text on either side of them. */
    struct Term *t = user;
    t->osc_used = -1;
    t->state.edit_placed = 0;
    if (control == '\n' || control == '\v' || control == '\f') t->hard_break = true;
    return 1;
}

static bool notice_text(const char *str, size_t len)
{
    if (!g_utf8_validate(str, len, NULL)) return false;
    for (const char *p = str; p < str+len; p = g_utf8_next_char(p)) {
        gunichar c = g_utf8_get_char(p);
        if (g_unichar_iscntrl(c) || c == 0x061c || c == 0x200e || c == 0x200f ||
            (c >= 0x202a && c <= 0x202e) || (c >= 0x2066 && c <= 0x2069)) return false;
    }
    return true;
}

/* OSC 7 is an explicit shell/application cwd report, not process inspection.
   Only accept an absolute local file URI, and keep it in memory. */
static void report_cwd(struct Term *t, VTermStringFragment frag)
{
    if (frag.initial) t->cwd_used = 0;
    if (t->cwd_used < 0 || frag.len >= sizeof t->cwd_candidate-(size_t)t->cwd_used) {
        t->cwd_used = -1;
        return;
    }
    memcpy(t->cwd_candidate+t->cwd_used, frag.str, frag.len);
    t->cwd_used += (int)frag.len;
    if (!frag.final) return;
    t->cwd_candidate[t->cwd_used] = 0;
    t->cwd_used = -1;
    if (!g_str_has_prefix(t->cwd_candidate, "file:///") && !g_str_has_prefix(t->cwd_candidate, "file://localhost/")) return;
    char *path = g_filename_from_uri(t->cwd_candidate, NULL, NULL);
    if (!path) return;
    size_t len = strlen(path);
    if (path[0] == '/' && len < sizeof t->cwd && !strpbrk(path, "\r\n")) memcpy(t->cwd, path, len+1);
    g_free(path);
}

static int parser_osc(int command, VTermStringFragment frag, void *user)
{
    struct Term *t = user;
    if (command == 7) { report_cwd(t, frag); return 1; }
    if (!t->notices || t->notice_ready || (command != 9 && command != 777)) return 1;
    size_t start = (uintptr_t)frag.str - (uintptr_t)t->parse_bytes;
    if (frag.initial) {
        t->osc_used = -1;
        if (start <= t->parse_len && parser_prefix(t, start, command == 9 ? "\x1b]9;" : "\x1b]777;"))
            t->osc_used = 0;
    }
    if (t->osc_used < 0) return 1;
    if (start > t->parse_len || frag.len > t->parse_len-start || frag.len > sizeof t->osc-t->osc_used) {
        t->osc_used = -1;
        return 1;
    }
    memcpy(t->osc+t->osc_used, frag.str, frag.len);
    t->osc_used += frag.len;
    if (!frag.final) return 1;
    size_t len = t->osc_used, end = start+frag.len;
    t->osc_used = -1;
    /* Split ESC \\ reports '\\' instead of ESC at the fragment end. Reject
       repeated ESCs (including ones libvterm skipped at an input boundary). */
    if (end == t->parse_len || ((t->parse_bytes[end] != '\a' ||
        parser_byte_before(t, end, 1) == 0x1b) &&
        !(t->parse_bytes[end] == '\x1b' && end+1 < t->parse_len && t->parse_bytes[end+1] == '\\' &&
          parser_byte_before(t, end, 1) != 0x1b) &&
        !(t->parse_bytes[end] == '\\' && parser_byte_before(t, end, 1) == 0x1b &&
          parser_byte_before(t, end, 2) != 0x1b))) return 1;

    const char *title = "Striker", *body = t->osc;
    size_t title_len = strlen(title), body_len = len;
    if (command == 9) {
        /* ConEmu/Windows Terminal use numeric OSC 9 subcommands. In that
           ambiguous namespace, reserve a numeric first field before ';',
           plus ConEmu's no-argument 5, 10, and 12 forms. */
        size_t digits = 0;
        while (digits < len && t->osc[digits] >= '0' && t->osc[digits] <= '9') ++digits;
        if (digits && ((digits < len && t->osc[digits] == ';') || (digits == len &&
            ((len == 1 && t->osc[0] == '5') || (len == 2 && t->osc[0] == '1' &&
              (t->osc[1] == '0' || t->osc[1] == '2')))))) return 1;
        if (!body_len) return 1;
    } else {
        if (len < 7 || memcmp(t->osc, "notify;", 7)) return 1;
        title = t->osc+7;
        const char *sep = memchr(title, ';', len-7);
        if (!sep || sep == title) return 1;
        title_len = sep-title;
        body = sep+1;
        body_len = t->osc+len-body;
    }
    if (title_len >= sizeof t->notice.title || body_len >= sizeof t->notice.body ||
        !notice_text(title, title_len) || !notice_text(body, body_len)) return 1;
    memcpy(t->notice.title, title, title_len);
    t->notice.title[title_len] = 0;
    memcpy(t->notice.body, body, body_len);
    t->notice.body[body_len] = 0;
    t->notice_ready = true;
    return 1;
}

static const VTermParserCallbacks parser_callbacks = {
    .text = parser_text, .control = parser_control, .escape = parser_escape,
    .csi = parser_csi, .osc = parser_osc
};

static void parser_feed(struct Term *t, const char *bytes, size_t len)
{
    if (!len) return;
    t->parse_bytes = bytes;
    t->parse_len = len;
    vterm_input_write(t->parser, bytes, len);
    if (!t->notices) return;
    if (len >= sizeof t->prev) {
        memcpy(t->prev, bytes+len-sizeof t->prev, sizeof t->prev);
        t->prev_len = sizeof t->prev;
    } else {
        size_t keep = sizeof t->prev-len;
        if (keep > t->prev_len) keep = t->prev_len;
        memmove(t->prev, t->prev+t->prev_len-keep, keep);
        memcpy(t->prev+keep, bytes, len);
        t->prev_len = keep+len;
    }
}

void st_pty_set_notifications(uintptr_t term, int enabled)
{
    struct Term *t = (void *)term;
    if (t->notices == !!enabled) return;
    t->notices = enabled != 0;
    t->notice_ready = false;
    t->osc_used = -1;
    t->prev_len = 0;
    vterm_parser_set_emit_nul(t->parser, t->notices);
}

int st_pty_take_notice(uintptr_t term, struct Notice *out)
{
    struct Term *t = (void *)term;
    if (!t->notice_ready) return 0;
    *out = t->notice;
    t->notice_ready = false;
    return 1;
}

static void move_cursor(VTerm *vt, int delta, char negative, char positive)
{
    if (!delta) return;
    char seq[32];
    int n = snprintf(seq, sizeof seq, "\x1b[%d%c", abs(delta), delta < 0 ? negative : positive);
    vterm_input_write(vt, seq, (size_t)n);
}

static void ansi_cursor(struct Term *t, char command)
{
    unsigned screen = t->state.alternate != 0;
    VTermState *state = vterm_obtain_state(t->vt);
    if (command == 's') {
        vterm_state_get_cursorpos(state, &t->saved_pos[screen]);
        t->saved_cursor |= 1U << screen;
    } else if (t->saved_cursor & (1U << screen)) {
        /* Position only. ESC 7/8 also touch libvterm's DEC save slot, pen,
           and cursor style/visibility. Relative movement obeys current margins
           without changing origin mode; moving rows can clamp the column. */
        VTermPos pos, saved = t->saved_pos[screen];
        vterm_state_get_cursorpos(state, &pos);
        move_cursor(t->vt, saved.row-pos.row, 'A', 'B');
        vterm_state_get_cursorpos(state, &pos);
        move_cursor(t->vt, saved.col-pos.col, 'D', 'C');
    }
}

static void break_line(struct Term *t)
{
    VTermPos pos;
    vterm_state_get_cursorpos(t->vstate, &pos);
    if (pos.row < 0 || pos.row >= t->rows) return;
    active_screen(t)->info[pos.row].continuation = 0;
    VTermLineInfo *info = (VTermLineInfo *)vterm_state_get_lineinfo(t->vstate, pos.row);
    info->continuation = 0;
}

static void restore_main_cursor(struct Term *t)
{
    VTermPos pos;
    vterm_state_get_cursorpos(t->vstate, &pos);
    move_cursor(t->vt, t->main_cursor.row-pos.row, 'A', 'B');
    vterm_state_get_cursorpos(t->vstate, &pos);
    move_cursor(t->vt, t->main_cursor.col-pos.col, 'D', 'C');
    t->restore_main = false;
}

static size_t screen_write(struct Term *t, const char *bytes, size_t len)
{
    if (!len) return 0;
    t->screen_bytes = bytes;
    t->screen_len = len;
    size_t written = vterm_input_write(t->vt, bytes, len);
    if (written >= sizeof t->screen_prev) {
        memcpy(t->screen_prev, bytes+written-sizeof t->screen_prev, sizeof t->screen_prev);
        t->screen_prev_len = sizeof t->screen_prev;
    } else {
        size_t keep = sizeof t->screen_prev-written;
        if (keep > t->screen_prev_len) keep = t->screen_prev_len;
        memmove(t->screen_prev, t->screen_prev+t->screen_prev_len-keep, keep);
        memcpy(t->screen_prev+keep, bytes, written);
        t->screen_prev_len = keep+written;
    }
    t->screen_at += written;
    return written;
}

static int term_input(struct Term *t, const char *bytes, size_t len)
{
    size_t parsed = 0, forwarded = 0;
    for (size_t i = 0; i < len; ++i) {
        unsigned char c = bytes[i], prev = t->last_significant;
        if (c == 0x1b || (c >= 0x20 && c != 0x7f)) t->last_significant = c;
        /* This only selects where to consult the real parser, not what to
           recognize. Ignored/executed C0s and DEL can occur inside an atom. */
        if (((c == 's' || c == 'u') && prev == '[') ||
            ((c == 'h' || c == 'l') && ((prev >= '0' && prev <= '9') || prev == ';' || prev == ':' || prev == '?')) ||
            (c == 'q' && prev == ' ') || (c == 'p' && (prev == '!' || prev == '$')) ||
            ((c == 'c' || c == 'D' || c == 'E' || c == '7' || c == '8') && prev == 0x1b) || (c == 'J' && t->overflow_count) ||
            c == '\n' || c == '\v' || c == '\f') {
            parser_feed(t, bytes+parsed, i-parsed);
            t->cursor_command = 0;
            t->cursor_action = 0;
            t->sync_query = false;
            t->hard_break = t->clear_below = t->switch_main = false;
            parser_feed(t, bytes+i, 1);
            parsed = i+1;
            if (t->cursor_command || t->sync_query) {
                /* Execute the prefix, but suppress the screen parser's own
                   handling (including any unsupported-mode DECRQM reply). */
                if (screen_write(t, bytes+forwarded, i-forwarded) != i-forwarded) return -1;
                screen_write(t, "\x18", 1); // CAN
                if (t->cursor_command == 'q') reset_cursor_shape(t);
                else if (t->cursor_command) ansi_cursor(t, t->cursor_command);
                else enqueue(t->sync_deadline ? "\x1b[?2026;1$y" : "\x1b[?2026;2$y", sizeof "\x1b[?2026;1$y"-1, t);
                forwarded = i+1;
            } else if (t->cursor_reset) {
                size_t n = i+1-forwarded;
                if (screen_write(t, bytes+forwarded, n) != n) return -1;
                forwarded = i+1;
                reset_cursor_shape(t);
                t->saved_cursor_override = false;
                t->cursor_reset = false;
                t->status_title[0] = 0;
                t->report.collecting = false;
                if (t->title_reset) {
                    VTermValue reset = {.number = 0};
                    if (t->state.alternate) vterm_state_set_termprop(t->vstate, VTERM_PROP_ALTSCREEN, &reset);
                    if (t->state.mouse) vterm_state_set_termprop(t->vstate, VTERM_PROP_MOUSE, &reset);
                    trim_overflow(t, 0);
                    t->title_collecting = t->title_reset = false;
                    t->ordinary_titles[0][0] = t->ordinary_titles[1][0] = 0;
                }
                update_title(t);
                t->title_ready = true;
            }
            if (t->cursor_action || t->hard_break || t->clear_below || (t->restore_main && t->switch_main)) {
                size_t n = i+1-forwarded;
                if (n && screen_write(t, bytes+forwarded, n) != n) return -1;
                forwarded = i+1;
                if (t->cursor_action == 'q') t->cursor_overridden = true;
                else if (t->cursor_action == '7') t->saved_cursor_override = t->cursor_overridden;
                else if (t->cursor_action == '8') {
                    t->cursor_overridden = t->saved_cursor_override;
                    if (!t->cursor_overridden) use_cursor_default(t);
                }
                if (t->hard_break) break_line(t);
                if (t->clear_below && !t->state.alternate) trim_overflow(t, 0);
                if ((t->hard_break || t->switch_main) && t->restore_main && !t->state.alternate) restore_main_cursor(t);
            }
            if (t->sync_released) {
                // Publish here, not at the end of a read that might contain
                // another SET followed by a partial repaint.
                len = i+1;
                break;
            }
        }
    }
    parser_feed(t, bytes+parsed, len-parsed);
    return forwarded == len || screen_write(t, bytes+forwarded, len-forwarded) == len-forwarded ? (int)len : -1;
}

static struct winsize tty_size(const struct Grid *grid)
{
    return (struct winsize){.ws_row = grid->rows, .ws_col = grid->cols,
                            .ws_xpixel = grid->size.width, .ws_ypixel = grid->size.height};
}

static bool history_startup(int shell, char *const argv[], char *startup, char *module)
{
    const char *name = strrchr(argv[0], '/');
    name = name ? name+1 : argv[0];
    bool fish = shell == 2;
    if (strcmp(name, fish ? "fish" : "bash")) return false;
    for (size_t i = 1; argv[i]; ++i) {
        const char *arg = argv[i];
        if (!strcmp(arg, "-i") || (!strcmp(arg, "--") && !argv[i+1])) continue;
        if (fish && (!strcmp(arg, "--interactive") || !strcmp(arg, "--login") ||
                     !strcmp(arg, "-l") || !strcmp(arg, "-li") || !strcmp(arg, "-il"))) continue;
        if (!fish && !strcmp(arg, "--noprofile")) continue;
        return false;
    }
    if (!fish && (getenv("POSIXLY_CORRECT") || getenv("POSIX_PEDANTIC") ||
                  getuid() != geteuid() || getgid() != getegid())) return false;
    const char *rc = fish ? "history.fish" : "history-bash.rc";
    if (!hist_sibling(startup, rc) || access(startup, R_OK) < 0 ||
        !hist_sibling(module, fish ? "striker-history-fish" : "striker-history-bash.so") ||
        access(module, fish ? X_OK : R_OK) < 0) return false;
    if (fish) {
        char path[PATH_MAX];
        strcpy(path, startup);
        char *out = stpcpy(startup, "builtin source '");
        for (const char *p = path; *p; ++p) {
            if (*p == '\\' || *p == '\'') *out++ = '\\';
            *out++ = *p;
        }
        strcpy(out, "'");
    }
    return true;
}

static VTermColor vterm_rgb(uint32_t rgb)
{
    VTermColor color;
    vterm_color_rgb(&color, rgb >> 16, rgb >> 8, rgb);
    return color;
}

void st_pty_set_theme(uintptr_t term, const struct Theme *theme)
{
    struct Term *t = (void *)term;
    VTermColor fg = theme->fg ? vterm_rgb(theme->fg) : t->baseline_fg;
    VTermColor bg = theme->bg ? vterm_rgb(theme->bg) : t->baseline_bg;
    vterm_state_set_default_colors(t->vstate, &fg, &bg);
    for (int i = 0; i < 16; ++i) {
        VTermColor color = theme->palette[i] ? vterm_rgb(theme->palette[i]) : t->baseline_palette[i];
        vterm_state_set_palette_color(t->vstate, i, &color);
    }
    memcpy(t->extended_palette, theme->palette+16, sizeof t->extended_palette);
}

uintptr_t st_pty_open_history(const char *packed, int len, const struct Grid *grid, int utf8_default,
                              int history_shell, const struct Theme *theme, int cursor_shape)
{
    int link[2] = {-1, -1};
    if (len <= 0 || !packed[0] || packed[len-1] || grid->cols < 2 || grid->rows < 1) return 0;
    struct Term *t = calloc(1, sizeof *t);
    if (!t) return 0;
    t->fd = t->child_fd = t->status = t->cwd_used = -1;
    t->hist.control = t->hist.reply = -1;
    t->rows = grid->rows;
    t->cols = grid->cols;
    t->cursor_visible = 1;
    t->cursor_default = cursor_shape;
    t->vt = vterm_new(t->rows, t->cols);
    t->parser = vterm_new(1, 1);
    if (!t->vt || !t->parser) goto fail;
    vterm_set_utf8(t->vt, 1);
    vterm_set_utf8(t->parser, 1);
    vterm_parser_set_callbacks(t->parser, &parser_callbacks, t);
    vterm_output_set_callback(t->vt, enqueue, t);
    t->vstate = vterm_obtain_state(t->vt);
    if (!t->vstate || !allocate_screen(&t->screens[0], t->rows, t->cols) ||
        !allocate_screen(&t->screens[1], t->rows, t->cols)) goto fail;
    t->history_limit = HISTORY_DEFAULT;
    vterm_state_set_callbacks(t->vstate, &state_callbacks, t);
    vterm_state_set_unrecognised_fallbacks(t->vstate, &state_fallbacks, t);
    vterm_state_get_default_colors(t->vstate, &t->baseline_fg, &t->baseline_bg);
    for (int i = 0; i < 16; ++i) vterm_state_get_palette_color(t->vstate, i, &t->baseline_palette[i]);
    if (theme) st_pty_set_theme((uintptr_t)t, theme);
    vterm_state_reset(t->vstate, 1);
    reset_cursor_shape(t);

    size_t argc = 0;
    for (int i = 0; i < len; ++i) if (!packed[i]) ++argc;
    char **argv = calloc(argc+3, sizeof *argv);
    if (!argv) goto fail;
    const char *arg = packed;
    for (size_t i = 0; i < argc; ++i) { argv[i] = (char *)arg; arg += strlen(arg)+1; }
    struct winsize ws = tty_size(grid);
    int report[2];
    if (pipe2(report, O_CLOEXEC) < 0) { perror("pipe2"); free(argv); goto fail; }
    /* Called before starting the render worker. The pipe distinguishes exec
       failure from a program that ran and chose the same exit status. */
    char startup[2*PATH_MAX+sizeof "builtin source ''"], module[PATH_MAX];
    if (history_shell && history_startup(history_shell, argv, startup, module) && hist_pair(link)) {
        t->hist.control = link[0];
        t->history_shell = history_shell;
    }
    t->child = forkpty(&t->fd, NULL, NULL, &ws);
    if (t->child == 0) {
        close(report[0]);
        unsetenv(ST_HIST_FD);
        unsetenv(ST_HIST_PID);
        unsetenv(ST_HIST_HELPER);
        if (link[0] >= 0) {
            close(link[0]);
            int channel = fcntl(link[1], F_DUPFD, 20);
            close(link[1]);
            if (channel >= 0 && channel <= 1023) {
                char fd[16], pid[16];
                snprintf(fd, sizeof fd, "%d", channel);
                snprintf(pid, sizeof pid, "%d", getpid());
                if (setenv(ST_HIST_FD, fd, 1) == 0 && setenv(ST_HIST_PID, pid, 1) == 0 &&
                    setenv(ST_HIST_HELPER, module, 1) == 0) {
                    memmove(argv+3, argv+1, argc*sizeof *argv);
                    argv[1] = history_shell == 2 ? "-C" : "--rcfile";
                    argv[2] = startup;
                } else {
                    unsetenv(ST_HIST_FD);
                    unsetenv(ST_HIST_PID);
                    close(channel);
                }
            } else st_close_fd(channel);
        }
        /* Linux canonical erase should remove one UTF-8 character, not one byte. */
        struct termios tty;
        if (tcgetattr(STDIN_FILENO, &tty) == 0) {
            tty.c_iflag |= IUTF8;
            (void)tcsetattr(STDIN_FILENO, TCSANOW, &tty);
        }
        if (utf8_default) {
            locale_t utf8 = newlocale(LC_CTYPE_MASK, "C.UTF-8", (locale_t)0);
            if (utf8) {
                freelocale(utf8);
                (void)setenv("LANG", "C.UTF-8", 1);
            }
        }
        if (setenv("TERM", "xterm-256color", 1) == 0 && setenv("COLORTERM", "truecolor", 1) == 0) {
            unsetenv("LINES");
            unsetenv("COLUMNS");
            execvp(argv[0], argv);
        }
        int error = errno;
        (void)write(report[1], &error, sizeof error);
        _exit(127);
    }
    st_close_fd(link[1]);
    close(report[1]);
    free(argv);
    if (t->child < 0) { perror("forkpty"); close(report[0]); goto fail; }
    int error;
    ssize_t n;
    do n = read(report[0], &error, sizeof error); while (n < 0 && errno == EINTR);
    close(report[0]);
    if (n != 0) {
        fprintf(stderr, "Striker: cannot exec %s: %s\n", packed, strerror(n == sizeof error ? error : EIO));
        goto fail;
    }
    t->child_fd = pidfd_open(t->child, 0);
    if (t->child_fd < 0) { perror("pidfd_open"); goto fail; }
    if (fcntl(t->fd, F_SETFL, O_NONBLOCK) < 0 || fcntl(t->fd, F_SETFD, FD_CLOEXEC) < 0) {
        perror("fcntl PTY"); goto fail;
    }
    return (uintptr_t)t;
fail:
    st_pty_close((uintptr_t)t);
    return 0;
}

#ifndef STRIKER_RELEASE
uintptr_t st_pty_open(const char *packed, int len, const struct Grid *grid, int utf8_default)
{
    return st_pty_open_history(packed, len, grid, utf8_default, 0, NULL, CURSOR_UNDERLINE);
}
#endif

int st_pty_status(uintptr_t term)
{
    struct Term *t = (void *)term;
    if (t->child > 0) {
        int result;
        pid_t pid;
        do pid = waitpid(t->child, &result, WNOHANG); while (pid < 0 && errno == EINTR);
        if (pid) {
            t->child = 0;
            t->status = pid < 0 ? 1 : WIFEXITED(result) ? WEXITSTATUS(result) : 128+WTERMSIG(result);
        }
    }
    return t->status;
}

/* Linux exposes the slave's foreground PGID through this PTY master. */
static int foreground_group(struct Term *t)
{
    if (st_pty_status((uintptr_t)t) >= 0) return -2; /* child already exited */
    pid_t fg;
    do fg = tcgetpgrp(t->fd); while (fg < 0 && errno == EINTR);
    if (st_pty_status((uintptr_t)t) >= 0) return -2;
    return fg > 0 ? fg : -1;
}

int st_pty_foreground(uintptr_t term)
{
    struct Term *t = (void *)term;
    int fg = foreground_group(t);
    // forkpty made the original shell a session and process-group leader.
    return fg < 0 ? fg : fg == t->child ? 0 : 1;
}

int st_pty_job_group(uintptr_t term, int is_shell)
{
    struct Term *t = (void *)term;
    int group = foreground_group(t);
    return is_shell && group == t->child ? 0 : group;
}

int st_pty_job_target(uintptr_t term, int group, int *session)
{
    struct Term *t = (void *)term;
    if (group <= 0 || foreground_group(t) != group) return -1;
    *session = t->child;
    return fcntl(t->fd, F_DUPFD_CLOEXEC, 3);
}

static bool shell_cwd_target(const struct Term *t, int group)
{
    struct pollfd life = {t->child_fd, POLLIN, 0};
    return t->child > 0 && t->child_fd >= 0 && group > 0 && group != t->child &&
           getsid(t->child) == t->child && tcgetsid(t->fd) == t->child && tcgetpgrp(t->fd) == group &&
           poll(&life, 1, 0) == 0;
}

int st_pty_shell_cwd(uintptr_t term, int group)
{
    struct Term *t = (void *)term;
    if (!shell_cwd_target(t, group)) return -1;
    char proc[64];
    snprintf(proc, sizeof proc, "/proc/%d/cwd", t->child);
    int fd = open(proc, O_PATH | O_DIRECTORY | O_CLOEXEC);
    if (fd < 0) return -1;
    struct stat info;
    if (!shell_cwd_target(t, group) || fstat(fd, &info) < 0 || !info.st_nlink) {
        close(fd);
        return -1;
    }
    return fd;
}

const char *st_pty_cwd(uintptr_t term) { return ((struct Term *)term)->cwd; }

int st_pty_paste_pending(uintptr_t term) { return ((struct Term *)term)->paste_end != 0; }

int st_history_width(uint32_t cp)
{
    if (cp >= 32 && g_unichar_iszerowidth(cp)) return 0;
    return g_unichar_iswide(cp) ? 2 : 1;
}

int st_pty_history_context(uintptr_t term)
{
    struct Term *t = (void *)term;
    if (t->hist.control < 0 || t->state.alternate || t->state.mouse || t->history_epoch != t->state.epoch)
        return 0;
    int fg = foreground_group(t);
    return fg > 0 && fg == t->child;
}

int st_pty_history_begin(uintptr_t term)
{
    struct Term *t = (void *)term;
    t->history_epoch = t->state.epoch;
    struct termios tty;
    struct pollfd pending = {t->fd, POLLIN, 0};
    if (!st_pty_history_context(term) || t->head != t->tail || t->paste_end || t->hist.reply >= 0 ||
        poll(&pending, 1, 0) != 0 || tcgetattr(t->fd, &tty) < 0 ||
        (tty.c_lflag & (ICANON | ECHO)) || (tty.c_iflag & ISTRIP) || !hist_request(&t->hist, t->child)) return 0;
    const char key[] = ST_HIST_KEY;
    // Send only a reserved editor key, never a command or history text on the PTY.
    if (st_pty_history_context(term) && write(t->fd, key, sizeof key-1) == sizeof key-1) return 1;
    t->hist.ticket = 0;
    return 0;
}

int st_pty_history_fd(uintptr_t term) { return ((struct Term *)term)->hist.control; }

int st_pty_history_read(uintptr_t term, char *out)
{
    struct Term *t = (void *)term;
    return hist_receive(&t->hist, t->child, t->history_shell == 2, out);
}

int st_pty_history_finish(uintptr_t term, const uint8_t *bytes, int len)
{
    struct Term *t = (void *)term;
    int fd = t->hist.reply;
    t->hist.reply = -1;
    t->hist.ticket = 0;
    int sent = fd >= 0 && len > 0 && len <= ST_HIST_ENTRY && st_pty_history_context(term) &&
               send(fd, bytes, (size_t)len, MSG_DONTWAIT | MSG_NOSIGNAL) == len;
    st_close_fd(fd);
    return sent;
}

static bool safe_plain_tty(const struct termios *tty)
{
    // ISTRIP could turn a UTF-8 continuation into CR/LF. Unusual termios
    // bindings could also make otherwise ordinary text submit or signal.
    if (tty->c_iflag & ISTRIP) return false;
    const unsigned actions[] = {VEOF, VEOL, VEOL2, VINTR, VQUIT, VSUSP};
    for (size_t i = 0; i < sizeof actions/sizeof *actions; ++i) {
        bool active = i < 3 ? tty->c_lflag & ICANON : tty->c_lflag & ISIG;
        cc_t ch = tty->c_cc[actions[i]];
        if (active && ch != _POSIX_VDISABLE && (ch == '\t' || (ch >= 0x20 && ch != 0x7f))) return false;
    }
    return true;
}

int st_pty_paste_target(uintptr_t term, struct PasteTarget *target)
{
    struct Term *t = (void *)term;
    int fg = foreground_group(t);
    struct termios tty;
    if (fg < 0 || tcgetattr(t->fd, &tty) < 0) return 0;
    t->probing_paste = true;
    t->bracketed = false;
    vterm_keyboard_start_paste(t->vt);
    t->probing_paste = false;
    if (!t->bracketed && !safe_plain_tty(&tty)) return 0;
    *target = (struct PasteTarget){fg, t->bracketed, t->state.epoch, t->paste_epoch,
                                   tty.c_iflag, tty.c_lflag};
    return 1;
}

static bool same_paste_target(uintptr_t term, const struct PasteTarget *target)
{
    struct PasteTarget now;
    return st_pty_paste_target(term, &now) && !memcmp(&now, target, sizeof now);
}

int st_pty_paste(uintptr_t term, const struct PasteTarget *target, const uint8_t *bytes, int len)
{
    struct Term *t = (void *)term;
    if (len <= 0 || len > PASTE_LIMIT || t->output_failed || t->paste_end) return 0;
    // A bounded pump may have left unread mode changes. Fail closed rather
    // than enqueue under a mode that has not caught up with the PTY.
    struct pollfd input = {t->fd, POLLIN, 0};
    if (poll(&input, 1, 0) != 0) return 0;
    if (!same_paste_target(term, target)) return 0;
    // Reserve room for both wrappers atomically and leave space for ordinary
    // keys/replies. Backpressure must not emit half a paste or fail the PTY.
    size_t need = (size_t)len+16;
    if (t->tail-t->head+need > OUTPUT_LIMIT/2 || !reserve_output(t, need)) return 0;
    t->paste_target = *target;
    t->paste_start = t->tail;
    vterm_keyboard_start_paste(t->vt);
    enqueue((const char *)bytes, (size_t)len, t);
    vterm_keyboard_end_paste(t->vt);
    t->paste_end = t->tail;
    return 1;
}

void st_pty_close(uintptr_t term)
{
    struct Term *t = (void *)term;
    st_close_fd(t->hist.reply);
    st_close_fd(t->hist.control);
    st_close_fd(t->fd); /* Hang up the controlling terminal/foreground group. */
    if (t->child > 0 && st_pty_status(term) < 0) {
        kill(t->child, SIGHUP);
        if (t->child_fd >= 0) {
            struct pollfd child = {t->child_fd, POLLIN, 0};
            (void)poll(&child, 1, 200);
        }
        if (st_pty_status(term) < 0) {
            kill(t->child, SIGKILL);
            while (waitpid(t->child, NULL, 0) < 0 && errno == EINTR) {}
        }
    }
    st_close_fd(t->child_fd);
    clear_lines(t);
    for (int i = 0; i < 2; ++i) free_screen(&t->screens[i]);
    if (t->parser) vterm_free(t->parser);
    if (t->vt) vterm_free(t->vt);
    free(t->output);
    free(t);
}

int st_pty_fd(uintptr_t term) { return ((struct Term *)term)->fd; }
int st_pty_child_fd(uintptr_t term) { return ((struct Term *)term)->child_fd; }
void st_close_fd(int fd) { if (fd >= 0) close(fd); }

int st_pty_resize(uintptr_t term, const struct Grid *grid, int64_t *anchors, int count, int history_limit)
{
    if (grid->cols < 2 || grid->rows < 1 || grid->cols > USHRT_MAX || grid->rows > USHRT_MAX || count < 0 || count > 32) return 0;
    struct Term *t = (void *)term;
    if (t->output_failed || history_limit < -1 || history_limit > HISTORY_MAX) return 0;
    if (history_limit < 0) history_limit = t->history_limit;
    struct winsize ws = tty_size(grid);
    bool reshape = t->rows != grid->rows || t->cols != grid->cols;
    int result = 0;
    if (reshape) {
        for (int i = 0; i < 2; ++i) {
            t->resize_info[i] = calloc(grid->rows, sizeof *t->resize_info[i]);
            if (!t->resize_info[i] || !allocate_screen(&t->resize_screens[i], grid->rows, grid->cols)) goto done;
        }
        if (history_limit) {
            t->resize_history = calloc(history_limit, sizeof *t->resize_history);
            if (!t->resize_history) goto done;
        }
        t->resize_anchors = anchors;
        t->resize_count = t->state.alternate ? 0 : count;
        VTermPos cursor;
        vterm_state_get_cursorpos(t->vstate, &cursor);
        if (t->state.alternate) cursor = t->main_cursor;
        if (!flow_main(t, grid->rows, grid->cols, cursor, history_limit)) goto done;
    }
    int rc;
    do rc = ioctl(t->fd, TIOCSWINSZ, &ws); while (rc < 0 && errno == EINTR);
    if (rc < 0) { perror("TIOCSWINSZ"); goto done; }
    end_sync(t, true);
    if (reshape) {
        if (t->state.alternate) for (int i = 0; i < count; ++i) anchors[i] = -1;
        vterm_set_size(t->vt, grid->rows, grid->cols);
        VTermPos pos;
        vterm_state_get_cursorpos(t->vstate, &pos);
        if (pos.row == t->resize_cursor.row && pos.col == t->resize_cursor.col+1) {
            struct Screen *s = active_screen(t);
            size_t at = (size_t)pos.row*t->cols+pos.col;
            if (!s->cells[at-1].chars[0] || s->cells[at-1].width == 2) move_cursor(t->vt, -1, 'D', 'C');
        }
        memset(t->resize_screens, 0, sizeof t->resize_screens);
    }
    if (t->history_limit != history_limit) st_pty_set_history_limit(term, history_limit);
    result = 1;
 done:
    t->resize_anchors = NULL;
    t->resize_count = 0;
    if (t->prepared_overflow) {
        for (int i = 0; i < t->prepared_overflow_count; ++i) free(t->prepared_overflow[i]);
        free(t->prepared_overflow);
        t->prepared_overflow = NULL;
        t->prepared_overflow_count = 0;
    }
    if (t->resize_history) {
        for (int i = 0; i < history_limit; ++i) free(t->resize_history[i]);
        free(t->resize_history);
        t->resize_history = NULL;
    }
    for (int i = 0; i < 2; ++i) {
        free_screen(&t->resize_screens[i]);
        t->resize_screens[i] = (struct Screen){0};
        free(t->resize_info[i]);
        t->resize_info[i] = NULL;
    }
    return result;
}

int64_t st_pty_sync_deadline(uintptr_t term) { return ((struct Term *)term)->sync_deadline; }

int st_pty_sync_expire(uintptr_t term, int64_t now)
{
    struct Term *t = (void *)term;
    if (!t->sync_deadline || now < t->sync_deadline) return 0;
    end_sync(t, true);
    return 1;
}

int st_pty_buffered(uintptr_t term)
{
    struct Term *t = (void *)term;
    return t->input_at < t->input_end;
}

/* One bounded nonblocking read (or the remainder after a release checkpoint).
   -1 is EOF (Linux PTYs report EIO when the last slave closes), -2 is error. */
int st_pty_read(uintptr_t term, int32_t *released)
{
    struct Term *t = (void *)term;
    t->sync_released = false;
    *released = 0;
    if (!st_pty_buffered(term)) {
        ssize_t n = read(t->fd, t->input, sizeof t->input);
        if (n < 0 && (errno == EINTR || errno == EAGAIN)) return 0;
        if (!n || (n < 0 && errno == EIO)) { end_sync(t, true); return -1; }
        if (n < 0) return -2;
        t->input_at = 0;
        t->input_end = (size_t)n;
    }
    int n = term_input(t, t->input+t->input_at, t->input_end-t->input_at);
    if (n < 0 || t->output_failed) return -2;
    t->input_at += (size_t)n;
    *released = t->sync_released;
    return n;
}

int st_pty_pending(uintptr_t term)
{
    struct Term *t = (void *)term;
    return t->tail > t->head;
}

int st_pty_flush(uintptr_t term)
{
    struct Term *t = (void *)term;
    if (t->head == t->tail) return 1;
    size_t end = t->tail;
    if (t->paste_end) {
        if (t->head < t->paste_start) end = t->paste_start;
        else {
            // The master may have been backpressured since enqueue. Read fresh
            // mode changes before sending any (remaining) bytes to the slave.
            struct pollfd input = {t->fd, POLLIN, 0};
            if (st_pty_buffered(term) || (poll(&input, 1, 0) > 0 && (input.revents & POLLIN))) return 1;
            if (!same_paste_target(term, &t->paste_target)) {
                t->head = t->paste_end;
                t->paste_end = 0;
                if (t->head == t->tail) { t->head = t->tail = 0; return 1; }
            } else end = t->paste_end;
        }
    }
    ssize_t n = write(t->fd, t->output+t->head, end-t->head);
    if (n < 0 && errno == EIO) return -1;
    if (n < 0) return errno == EINTR || errno == EAGAIN ? 1 : -2;
    t->head += (size_t)n;
    if (t->head == t->paste_end) t->paste_end = 0;
    if (t->head == t->tail) t->head = t->tail = 0;
    return 1;
}

#ifndef STRIKER_RELEASE
int st_pty_byte(uintptr_t term, int byte)
{
    struct Term *t = (void *)term;
    char ch = (char)byte;
    enqueue(&ch, 1, t);
    return !t->output_failed;
}
#endif

int st_pty_key(uintptr_t term, const struct Key *key)
{
    struct Term *t = (void *)term;
    VTermKey k = VTERM_KEY_NONE;
    switch (key->sym) {
    case XKB_KEY_Return: k = VTERM_KEY_ENTER; break;
    case XKB_KEY_Tab: case XKB_KEY_ISO_Left_Tab: k = VTERM_KEY_TAB; break;
    case XKB_KEY_BackSpace: k = VTERM_KEY_BACKSPACE; break;
    case XKB_KEY_Escape: k = VTERM_KEY_ESCAPE; break;
    case XKB_KEY_Up: case XKB_KEY_KP_Up: k = VTERM_KEY_UP; break;
    case XKB_KEY_Down: case XKB_KEY_KP_Down: k = VTERM_KEY_DOWN; break;
    case XKB_KEY_Left: case XKB_KEY_KP_Left: k = VTERM_KEY_LEFT; break;
    case XKB_KEY_Right: case XKB_KEY_KP_Right: k = VTERM_KEY_RIGHT; break;
    case XKB_KEY_Insert: case XKB_KEY_KP_Insert: k = VTERM_KEY_INS; break;
    case XKB_KEY_Delete: case XKB_KEY_KP_Delete: k = VTERM_KEY_DEL; break;
    case XKB_KEY_Home: case XKB_KEY_KP_Home: k = VTERM_KEY_HOME; break;
    case XKB_KEY_End: case XKB_KEY_KP_End: k = VTERM_KEY_END; break;
    case XKB_KEY_Page_Up: case XKB_KEY_KP_Page_Up: k = VTERM_KEY_PAGEUP; break;
    case XKB_KEY_Page_Down: case XKB_KEY_KP_Page_Down: k = VTERM_KEY_PAGEDOWN; break;
    case XKB_KEY_KP_Enter: k = VTERM_KEY_KP_ENTER; break;
    case XKB_KEY_KP_Add: k = VTERM_KEY_KP_PLUS; break;
    case XKB_KEY_KP_Subtract: k = VTERM_KEY_KP_MINUS; break;
    case XKB_KEY_KP_Multiply: k = VTERM_KEY_KP_MULT; break;
    case XKB_KEY_KP_Divide: k = VTERM_KEY_KP_DIVIDE; break;
    case XKB_KEY_KP_Decimal: k = VTERM_KEY_KP_PERIOD; break;
    case XKB_KEY_KP_Separator: k = VTERM_KEY_KP_COMMA; break;
    case XKB_KEY_KP_Equal: k = VTERM_KEY_KP_EQUAL; break;
    default:
        if (key->sym >= XKB_KEY_F1 && key->sym <= XKB_KEY_F12)
            k = VTERM_KEY_FUNCTION(key->sym-XKB_KEY_F1+1);
        else if (key->sym >= XKB_KEY_KP_0 && key->sym <= XKB_KEY_KP_9)
            k = VTERM_KEY_KP_0+key->sym-XKB_KEY_KP_0;
        break;
    }
    VTermModifier mod = key->mods;
    if (key->sym == XKB_KEY_ISO_Left_Tab) mod |= VTERM_MOD_SHIFT;
    if (k != VTERM_KEY_NONE) vterm_keyboard_key(t->vt, k, mod);
    else if (key->ch >= 32 && key->ch != 127 && key->ch <= 0x10ffff &&
             !(key->ch >= 0xd800 && key->ch <= 0xdfff)) {
        /* libvterm 0.3 emits ESC + a truncated byte for Alt alone.
           Prefix the unmodified Unicode encoding instead. */
        mod &= ~VTERM_MOD_SHIFT;
        if (key->ch >= 128 && mod == VTERM_MOD_ALT) {
            enqueue("\x1b", 1, t);
            mod = VTERM_MOD_NONE;
        }
        vterm_keyboard_unichar(t->vt, key->ch, mod);
    } else return 0; /* Not terminal input (e.g. a bare modifier). */
    return t->output_failed ? -1 : 1;
}

// Position a non-motion event without synthesizing a hover/drag report.
static void mouse_position(struct Term *t, int row, int col, unsigned mods)
{
    t->quiet_mouse = true;
    vterm_mouse_move(t->vt, row, col, mods);
    t->quiet_mouse = false;
}

int st_pty_mouse(uintptr_t term, int row, int col, int button, int down, unsigned mods)
{
    struct Term *t = (void *)term;
    if (!t->state.mouse || button < 0 || button > 3) return 1;
    if (!button) vterm_mouse_move(t->vt, row, col, mods);
    else {
        unsigned bit = 1u << (button-1);
        if (down || (t->mouse_buttons & bit)) {
            mouse_position(t, row, col, mods);
            vterm_mouse_button(t->vt, button, down, mods);
            if (down) t->mouse_buttons |= bit;
            else t->mouse_buttons &= ~bit;
        }
    }
    return !t->output_failed;
}

int st_pty_mouse_reset(uintptr_t term)
{
    struct Term *t = (void *)term;
    for (int i = 0; i < 3; ++i)
        if (t->mouse_buttons & (1u << i)) vterm_mouse_button(t->vt, i+1, false, VTERM_MOD_NONE);
    t->mouse_buttons = 0;
    return !t->output_failed;
}

int st_pty_wheel(uintptr_t term, int row, int col, int down, unsigned mods, int steps)
{
    struct Term *t = (void *)term;
    if (!t->state.mouse || row < 0 || row >= t->rows || col < 0 || col >= t->cols) return 1;
    mouse_position(t, row, col, mods);
    for (int i = 0; i < steps; ++i) vterm_mouse_button(t->vt, down ? 5 : 4, true, mods);
    return !t->output_failed;
}

static uint32_t rgb(const struct Term *t, VTermColor c)
{
    if (VTERM_COLOR_IS_DEFAULT_FG(&c) || VTERM_COLOR_IS_DEFAULT_BG(&c)) {
        VTermColor fg, bg;
        vterm_state_get_default_colors(t->vstate, &fg, &bg);
        c = VTERM_COLOR_IS_DEFAULT_FG(&c) ? fg : bg;
    }
    if (VTERM_COLOR_IS_INDEXED(&c) && c.indexed.idx >= 16) {
        uint32_t color = t->extended_palette[c.indexed.idx-16];
        if (color) return color & 0xffffff;
    }
    vterm_state_convert_color_to_rgb(t->vstate, &c);
    return ((uint32_t)c.rgb.red << 16) | ((uint32_t)c.rgb.green << 8) | c.rgb.blue;
}

void st_pty_state(uintptr_t term, struct Terminal *state) { *state = ((struct Term *)term)->state; }

/* Row zero starts the live grid, negative rows name history. */
void st_pty_row(uintptr_t term, int row, struct Cell *cells)
{
    struct Term *t = (void *)term;
    VTermScreenCell blank = blank_cell(t);
    struct Screen *s = active_screen(t);
    struct Line *line = NULL;
    if (row < 0 && !t->state.alternate && row >= -t->state.history) line = history_line(t, t->state.history+row);
    struct Cell lead = {.flags = 1};
    for (int col = 0; col < t->cols; ++col) {
        VTermScreenCell c = blank;
        if (line && col < line->used) c = line_cells(line)[col];
        else if (row >= 0 && row < t->rows) c = s->cells[(size_t)row*t->cols+col];
        if (c.chars[0] == UINT32_MAX) {
            // libvterm only updates the sentinel, not the trail's pen.
            // Paint both columns with the lead's style, not stale paper.
            *cells++ = (struct Cell){.fg = lead.fg, .bg = lead.bg, .flags = lead.flags};
            lead = (struct Cell){.flags = 1};
            continue;
        }
        // A history lead at the viewport edge keeps paper but no ink.
        int clipped = c.width == 2 && col + 1 == t->cols;
        *cells = (struct Cell){
            .fg = rgb(t, c.fg), .bg = rgb(t, c.bg),
            .flags = (VTERM_COLOR_IS_DEFAULT_BG(&c.bg) ? 1u : 0u) | ((c.attrs.reverse != t->reverse) ? 2u : 0u) |
                     (c.attrs.conceal ? 4u : 0u) |
                     (((c.attrs.bold ? FONT_BOLD : 0u) | (c.attrs.italic ? FONT_ITALIC : 0u)) << CELL_FONT_SHIFT),
            .width = clipped || !c.chars[0] ? 1 : c.width,
        };
        lead = cells->width == 2 ? *cells : (struct Cell){.flags = 1};
        if (!clipped && !c.attrs.conceal && c.chars[0]) {
            cells->glyph = c.chars[0];
            for (int i = 0; i < MARKS && c.chars[i+1]; ++i) cells->marks[i] = c.chars[i+1];
        }
        ++cells;
    }
}

int st_pty_row_info(uintptr_t term, int row, int *continuation)
{
    struct Term *t = (void *)term;
    *continuation = 0;
    if (row < 0) {
        if (t->state.alternate || row < -t->state.history) return 0;
        struct Line *line = history_line(t, t->state.history+row);
        *continuation = line->info.continuation;
        return row_used(line_cells(line), line->used);
    }
    if (row >= t->rows) return 0;
    struct Screen *s = active_screen(t);
    *continuation = s->info[row].continuation;
    return row_used(s->cells+(size_t)row*t->cols, t->cols);
}

int st_pty_cells(uintptr_t term, int first_row, struct Cell *cells)
{
    struct Term *t = (void *)term;
    for (int y = 0; y < t->rows; ++y) st_pty_row(term, first_row+y, cells+y*t->cols);
    return first_row == 0 && t->cursor_visible ? st_pty_cursor(term) : -1;
}

int st_pty_cursor(uintptr_t term)
{
    struct Term *t = (void *)term;
    VTermPos pos;
    vterm_state_get_cursorpos(vterm_obtain_state(t->vt), &pos);
    return pos.row >= 0 && pos.row < t->rows && pos.col >= 0 && pos.col < t->cols
        ? pos.row*t->cols+pos.col : -1;
}

int st_pty_echo_allowed(uintptr_t term)
{
    struct Term *t = (void *)term;
    struct termios tty;
    // Never correlate input in a canonical no-echo prompt. Raw editors often
    // disable kernel echo and draw their own visible text via PTY output.
    return tcgetattr(t->fd, &tty) == 0 && (!(tty.c_lflag & ICANON) || (tty.c_lflag & ECHO));
}

uint32_t st_unicode_lower(uint32_t cp)
{
    return g_unichar_tolower(cp);
}

int st_word_class(uint32_t cp)
{
    if (!cp || g_unichar_isspace(cp)) return 0;
    if (cp == '_' || g_unichar_isalnum(cp)) return 1;
    return (int)cp+2;
}

#ifndef STRIKER_RELEASE
int st_fixture_raw(void)
{
    struct termios tty;
    if (tcgetattr(STDIN_FILENO, &tty) < 0) return 0;
    cfmakeraw(&tty);
    return tcsetattr(STDIN_FILENO, TCSANOW, &tty) == 0;
}

int st_fixture_byte(void)
{
    unsigned char byte;
    ssize_t n;
    do n = read(STDIN_FILENO, &byte, 1); while (n < 0 && errno == EINTR);
    return n == 1 ? byte : -1;
}

int st_fixture_write(const uint8_t *bytes, int len)
{
    while (len > 0) {
        ssize_t n = write(STDOUT_FILENO, bytes, (size_t)len);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) return 0;
        len -= (int)n;
        bytes += n;
    }
    return 1;
}
#endif
