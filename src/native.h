#ifndef STRIKER_NATIVE_H
#define STRIKER_NATIVE_H
#include <stdint.h>

enum { COLS = 64, ROWS = 18, CW = 10, CH = 20, PAD = 8,
       WIDTH = COLS*CW+2*PAD, HEIGHT = ROWS*CH+2*PAD, SLOTS = 3, MARKS = 5,
       MIN_CW = 6, MAX_CW = 20 };

/* Flat Goose FFI layouts. The control thread never calls an EGL/GL function. */
/* width: 1 for ordinary/blank, 2 for a wide lead, 0 for its continuation. */
struct Cell { uint32_t glyph, fg, bg, flags, width, marks[MARKS]; };
struct Paint { uint32_t glyph, ink, paper; float rise, scale; uint8_t width, style; uint16_t reserved; uint32_t marks[MARKS]; };
enum { FONT_NORMAL, FONT_BOLD, FONT_ITALIC, FONT_BOLD_ITALIC, FONT_STYLES };
enum { CELL_FONT_SHIFT = 3, FONT_NAME_LIMIT = 256, FONT_DEFAULT_POINTS = 12 };
#define FONT_MIN_POINTS (FONT_DEFAULT_POINTS * (double)MIN_CW / CW)
#define FONT_MAX_POINTS (FONT_DEFAULT_POINTS * (double)MAX_CW / CW)
struct FontFace { char family[FONT_NAME_LIMIT], style[FONT_NAME_LIMIT]; };
struct FontSettings { float size; struct FontFace faces[FONT_STYLES]; };
enum { TYPING_OFF, TYPING_BOUNCE, TYPING_POP, TYPING_FADE };
enum { CURSOR_UNDERLINE, CURSOR_BLOCK, CURSOR_BEAM };
enum { CURSOR_OFF, CURSOR_NEOVIDE };
enum { CURSOR_WEAK, CURSOR_MEDIUM, CURSOR_STRONG };
enum { DECORATIONS_NONE, DECORATIONS_AUTO };
struct Theme { uint32_t fg, bg, palette[256]; };
struct Padding { int32_t x, y; };
struct Config {
    uint32_t opacity;
    int32_t typing_animation, notifications, lines_per_tick, copy_on_select;
    int32_t cursor_animation, cursor_animation_strength, cursor_shape;
    struct Padding padding;
    char font_path[4096];
    struct FontSettings font;
    struct Theme theme;
    int32_t history, decorations;
};
enum { CONFIG_READY = 1, CONFIG_STALE };
struct ConfigReport { char path[512], message[768]; int32_t line, column, font_lines[FONT_STYLES+1]; };
struct FontError { int32_t slot; char message[768]; };
struct Notice { char title[129], body[1025]; };
enum { TITLE_LIMIT = 256, HISTORY_DEFAULT = 2000, HISTORY_MAX = 10000 };
struct Size { int32_t width, height; };
struct Grid { struct Size size; int32_t cols, rows; struct Size cell; struct Padding inset; };
/* mods uses VTERM_MOD_*; sym and ch are the XKB keysym and Unicode scalar. */
struct Key { uint32_t sym, ch, mods; };
enum { INPUT_KEY, INPUT_WHEEL, INPUT_AXIS, INPUT_AXIS_STOP, INPUT_POINTER_RESET,
       INPUT_CLOSE, INPUT_BUTTON_DOWN, INPUT_BUTTON_UP, INPUT_MOTION };
/* Pointer coordinates and INPUT_AXIS delta are Wayland 24.8 fixed point.
   INPUT_WHEEL delta is in value120 units. Both use the compositor's sign.
   Keyboard and button events carry the observed frame count in delta.
   button is 1/2/3 (left/middle/right); buttons is the mask after the event.
   Only physical events carry a compositor serial (including when it wraps). */
struct Input { struct Key key; int32_t kind, x, y; int64_t delta; uint32_t serial, time; int32_t button; uint32_t buttons, physical, selection_epoch; };
/* Surface-space overlay; a zero glyph draws a rectangle. */
struct Overlay { int32_t x, y, w, h; uint32_t color, glyph; int32_t cells; };
struct Cursor { int32_t x, y, w, h, filled, trail_alpha; float corners[8]; };
struct Terminal {
    int64_t end;
    int32_t history, alternate, mouse;
    uint32_t epoch, mouse_epoch, edit_epoch;
    int32_t edit_placed, cursor_shape;
    uint32_t cursor_epoch;
};
struct PasteTarget { int32_t group, bracketed; uint32_t screen_epoch, paste_epoch, iflag, lflag; };
enum { PASTE_LIMIT = 256*1024 };
struct Dma { int32_t fd; uint32_t format, stride, offset, hi, lo; };
#ifndef STRIKER_RELEASE
enum { SAMPLE_X = 18, SAMPLE_Y = 10, SAMPLE_W = 24*CW, SAMPLE_H = 5*CH };
struct Probe {
    uint32_t clear, default_bg, ansi_bg, truecolor_bg, reverse_bg;
    uint32_t truecolor_ink, reverse_ink, concealed_diff;
    uint32_t ink, edges, ack_ink, echo_y, echo_pixels, echo_alpha;
};

uintptr_t st_pty_open(const char *packed, int len, const struct Grid *grid, int utf8_default);
int st_pty_byte(uintptr_t term, int byte);
int st_fixture_raw(void);
int st_fixture_byte(void);
int st_fixture_write(const uint8_t *bytes, int len);
#endif
uintptr_t st_pty_open_history(const char *packed, int len, const struct Grid *grid, int utf8_default,
                              int history_shell, const struct Theme *theme, int cursor_shape);
int st_history_width(uint32_t cp);
int st_pty_history_begin(uintptr_t term);
int st_pty_history_context(uintptr_t term);
int st_pty_history_fd(uintptr_t term);
int st_pty_history_read(uintptr_t term, char *out);
int st_pty_history_finish(uintptr_t term, const uint8_t *bytes, int len);
void st_pty_close(uintptr_t term);
int st_pty_fd(uintptr_t term);
int st_pty_child_fd(uintptr_t term);
int st_pty_status(uintptr_t term);
int st_pty_foreground(uintptr_t term);
int st_pty_job_group(uintptr_t term, int is_shell);
int st_pty_job_target(uintptr_t term, int group, int *session);
int st_pty_paste_pending(uintptr_t term);
const char *st_pty_cwd(uintptr_t term);
int st_pty_shell_cwd(uintptr_t term, int group);
int st_pty_resize(uintptr_t term, const struct Grid *grid, int64_t *anchors, int count, int history_limit);
int st_pty_set_history_limit(uintptr_t term, int limit);
int st_pty_read(uintptr_t term, int32_t *released);
int st_pty_buffered(uintptr_t term);
int64_t st_pty_sync_deadline(uintptr_t term);
int st_pty_sync_expire(uintptr_t term, int64_t now);
void st_pty_set_notifications(uintptr_t term, int enabled);
void st_pty_set_theme(uintptr_t term, const struct Theme *theme);
void st_pty_set_cursor_default(uintptr_t term, int shape);
int st_pty_take_notice(uintptr_t term, struct Notice *out);
int st_pty_take_title(uintptr_t term, char out[TITLE_LIMIT+1], int force);
int st_send_notice(const struct Notice *notice);
int st_pty_pending(uintptr_t term);
int st_pty_flush(uintptr_t term);
int st_pty_key(uintptr_t term, const struct Key *key);
int st_pty_paste_target(uintptr_t term, struct PasteTarget *target);
int st_pty_paste(uintptr_t term, const struct PasteTarget *target, const uint8_t *bytes, int len);
void st_pty_state(uintptr_t term, struct Terminal *state);
int st_pty_cells(uintptr_t term, int first_row, struct Cell *cells);
int st_pty_cursor(uintptr_t term);
int st_pty_echo_allowed(uintptr_t term);
void st_pty_row(uintptr_t term, int row, struct Cell *cells);
int st_pty_row_info(uintptr_t term, int row, int *continuation);
int st_word_class(uint32_t cp);
uint32_t st_unicode_lower(uint32_t cp);
int st_pty_mouse(uintptr_t term, int row, int col, int button, int down, unsigned mods);
int st_pty_mouse_reset(uintptr_t term);
int st_pty_wheel(uintptr_t term, int row, int col, int down, unsigned mods, int steps);
void st_close_fd(int fd);
int st_signal_open(void);
int st_signal(int fd);

#ifdef __cplusplus
extern "C" {
#endif
uintptr_t st_config_watch_open(void);
void st_config_watch_close(uintptr_t watch);
int st_config_watch_changed(uintptr_t watch);
void st_config_watch_accept(uintptr_t watch);
int st_config_watch_validate(uintptr_t watch);
int st_config_load(const char *path, int required, struct Config *out, uintptr_t watch, struct ConfigReport *report);
#ifdef __cplusplus
}
#endif

uintptr_t st_fonts_prepare(const struct FontSettings *settings, const char *path, int strict_path, int base_width,
                           struct FontError *error);
void st_fonts_discard(uintptr_t fonts);
uintptr_t st_gpu_open(uintptr_t fonts);
void st_gpu_install_fonts(uintptr_t gpu, uintptr_t fonts);
void st_gpu_close(uintptr_t gpu);
void st_gpu_reset(uintptr_t gpu);
int st_gpu_draw(uintptr_t gpu, int slot, const struct Grid *grid, const struct Paint *cells,
                uint32_t clear, const struct Cursor *cursor, int reexport, const struct Overlay *overlay, int overlay_count,
                struct Dma *dma);
#ifndef STRIKER_RELEASE
uintptr_t st_gpu_open_probe(uintptr_t fonts);
int st_gpu_draw_probe(uintptr_t gpu, int slot, const struct Grid *grid, const struct Paint *cells,
                      uint32_t clear, const struct Cursor *cursor, int reexport, const struct Overlay *overlay, int overlay_count,
                      struct Dma *dma, struct Probe *probe, uint32_t *sample);
#endif

uintptr_t st_view_open(int fixture, const struct Size *initial, int min_width, int min_height, int scroll_trace, int decorations);
void st_view_close(uintptr_t view);
void st_view_title(uintptr_t view, const char *title);
int st_view_ready(uintptr_t view);
int st_view_focused(uintptr_t view);
int st_view_frames(uintptr_t view);
int st_view_size(uintptr_t view, struct Size *size);
int st_view_input(uintptr_t view, struct Input *input);
int st_view_copy(uintptr_t view, uint32_t serial, const uint8_t *bytes, int len);
int st_view_paste_begin(uintptr_t view, uint32_t selection_epoch);
void st_view_paste_cancel(uintptr_t view);
int st_view_paste_size(uintptr_t view);
int st_view_paste_take(uintptr_t view, uint8_t *bytes, int len);
void st_view_stop_repeat(uintptr_t view, uint32_t serial);
void st_view_modal_input(uintptr_t view, int enabled);
int st_view_release(uintptr_t view);
int st_view_discarded(uintptr_t view);
int st_view_submit(uintptr_t view, int slot, const struct Size *size, int revision, const struct Dma *dma);
int st_wait(uintptr_t view, int pty_fd, int want_write, int child_fd, int wake_fd, int ms);
int st_wait_job(uintptr_t view, int pty_fd, int want_write, int child_fd, int wake_fd, int ms, int job_fd);
void st_view_hide(uintptr_t view);
int st_view_show(uintptr_t view);
int st_view_reveal(uintptr_t view);
void st_view_activate(uintptr_t view);
uintptr_t st_view_reopen(const struct Size *initial, int min_width, int min_height, int scroll_trace);

int st_jobs_available(void);
enum { ST_JOB_LIMIT = 64, ST_JOB_LABEL = 192, ST_JOB_EXE = 256, ST_JOB_ARGS = 4096 };
struct JobWire { uint64_t id; int32_t len; uint8_t bytes[ST_JOB_LABEL]; int32_t reserved; };
struct JobArgv { int32_t exe_len, args_len; uint8_t exe[ST_JOB_EXE], args[ST_JOB_ARGS]; };
int st_jobs_list(struct JobWire *list, int cap, int timeout_ms);
void st_jobs_snapshot(int master, int session, int group, int with_args, struct JobArgv *out);
uintptr_t st_jobs_publish(void);
void st_jobs_unpublish(uintptr_t lease);
int st_jobs_fd(uintptr_t lease);
int st_jobs_signal(int fd);
int st_jobs_response(int fd);
int st_jobs_request(uint64_t id);
int st_jobs_accept(uintptr_t lease);
int st_jobs_read_request(int fd);
void st_jobs_send_label(int fd, const uint8_t *label, int len);
int st_jobs_spawn(const char *config, uintptr_t term, int shell_group);
int st_jobs_spawn_channel(void);
#endif
