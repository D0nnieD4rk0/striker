#define _GNU_SOURCE
#include "native.h"
#include "linux-dmabuf-client.h"
#include "xdg-shell-client.h"
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <inttypes.h>
#include <linux/input-event-codes.h>
#if __has_include(<libdecor-0/libdecor.h>)
#include <libdecor-0/libdecor.h>
#define HAVE_LIBDECOR 1
#endif
#include <poll.h>
#include <signal.h>
#include <pthread.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/mman.h>
#include <sys/eventfd.h>
#include <sys/stat.h>
#include <unistd.h>
#include <time.h>
#include <vterm_keycodes.h>
#include <wayland-client.h>
#include <xkbcommon/xkbcommon.h>
#include <xkbcommon/xkbcommon-compose.h>

enum { CLIP_SLOTS = 8, CLIP_LIMIT = 8*1024*1024, CLIP_TIMEOUT_MS = 5000, MOTION_LIMIT = 64 };
static const char utf8_mime[] = "text/plain;charset=utf-8";
static const char text_mime[] = "text/plain";
struct Clip {
    struct wl_data_source *source;
    size_t len;
    unsigned refs;
    uint8_t bytes[];
};
struct Transfer { struct Clip *clip; size_t at; int fd; int64_t deadline; };
struct Offer {
    struct wl_data_offer *proxy;
    unsigned priority;
    char mime[sizeof "text/plain; charset=utf-8"];
};
struct PasteRead { uint8_t *bytes; size_t len; int fd; int64_t deadline; };
#ifdef HAVE_LIBDECOR
#define DECOR_SYMBOLS(X) \
    X(new) X(unref) X(get_fd) X(dispatch) X(decorate) X(frame_unref) X(frame_set_title) \
    X(frame_set_app_id) X(frame_set_min_content_size) X(frame_set_max_content_size) \
    X(frame_map) X(frame_commit) X(configuration_get_content_size) X(state_new) X(state_free)
struct Decorations {
    void *library;
    struct libdecor *context;
    struct libdecor_frame *frame;
    int fd;
    bool failed, configuring;
#define DECLARE_DECOR(name) __typeof__(&libdecor_##name) name;
    DECOR_SYMBOLS(DECLARE_DECOR)
#undef DECLARE_DECOR
};
#endif
struct View;
struct Slot {
    struct View *view;
    struct wl_buffer *buffer;
    struct zwp_linux_buffer_params_v1 *params;
    int index, revision;
    struct Size size;
};
struct View {
    struct wl_display *display;
    struct wl_registry *registry;
    struct wl_compositor *compositor;
    struct wl_seat *seat;
    struct wl_keyboard *keyboard;
    struct wl_pointer *pointer;
    int pointer_focus, pointer_frames;
    unsigned pointer_buttons, motions;
    struct wl_data_device_manager *data_manager;
    struct wl_data_device *data_device;
    struct Clip *clips[CLIP_SLOTS];
    struct Transfer transfers[CLIP_SLOTS];
    struct Offer announced, selection;
    struct PasteRead paste;
    uint32_t selection_epoch;
    bool keyboard_focus;
    wl_fixed_t pointer_x, pointer_y;
#ifndef STRIKER_RELEASE
    int scroll_trace, fixture;
    unsigned axis_events;
#endif
    int axis_stop, have_source;
    unsigned discrete_events, value120_events;
    uint32_t axis_source;
    int64_t axis_delta, axis_discrete, axis_value120;
    struct xkb_context *xkb;
    struct xkb_state *keys;
    struct xkb_compose_state *compose;
    struct wl_surface *surface;
    struct xdg_wm_base *wm;
    struct xdg_surface *xdg;
    struct xdg_toplevel *top;
    char title[TITLE_LIMIT+1];
    struct zwp_linux_dmabuf_v1 *dmabuf;
    struct wl_callback *registry_done, *frame;
    struct Slot slots[SLOTS];
    unsigned released, discarded, head, tail;
    int close_queued;
    struct Input input[256];
    struct Size pending, size;
    int revision, importing, failed, frames, min_width, min_height;
    int32_t repeat_rate, repeat_delay;
    int modal_input;
    bool hidden;
    uint32_t repeat_code, repeat_serial;
    int64_t repeat_at;
#ifdef HAVE_LIBDECOR
    struct Decorations *decor;
#endif
};

static void keymap(void *data, struct wl_keyboard *k, uint32_t format, int fd, uint32_t n)
{
    (void)k;
    struct View *v = data;
    v->repeat_at = 0;
    if (format == WL_KEYBOARD_KEYMAP_FORMAT_XKB_V1 && n) {
        char *map = mmap(NULL, n, PROT_READ, MAP_PRIVATE, fd, 0);
        if (map != MAP_FAILED) {
            struct xkb_keymap *keymap = xkb_keymap_new_from_buffer(v->xkb, map,
                n - (map[n-1] == '\0'), XKB_KEYMAP_FORMAT_TEXT_V1, XKB_KEYMAP_COMPILE_NO_FLAGS);
            if (keymap) {
                if (v->compose) xkb_compose_state_reset(v->compose);
                xkb_state_unref(v->keys);
                v->keys = xkb_state_new(keymap);
                xkb_keymap_unref(keymap);
            }
            munmap(map, n);
        }
    }
    close(fd);
}
static void reset_selection(struct View *v);

static void enter(void *d, struct wl_keyboard *k, uint32_t s, struct wl_surface *w, struct wl_array *a)
{
    (void)k; (void)s; (void)a;
    struct View *v = d;
    v->keyboard_focus = w == v->surface;
}
static void leave(void *d, struct wl_keyboard *k, uint32_t s, struct wl_surface *w)
{
    (void)k; (void)s; (void)w;
    struct View *v = d;
    v->keyboard_focus = false;
    reset_selection(v);
    v->repeat_at = 0;
    if (v->compose) xkb_compose_state_reset(v->compose);
}

static int64_t now_ms(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (int64_t)t.tv_sec*1000+t.tv_nsec/1000000;
}

static void clip_unref(struct Clip *clip)
{
    if (!--clip->refs) free(clip);
}

static void transfer_close(struct Transfer *x)
{
    close(x->fd);
    clip_unref(x->clip);
    x->clip = NULL;
}

// The compositor supplies the fd (usually a pipe). Block SIGPIPE only for
// this write, and consume only a signal generated by this call.
static ssize_t clip_write(int fd, const void *bytes, size_t len)
{
    sigset_t pipe, old, pending;
    sigemptyset(&pipe);
    sigaddset(&pipe, SIGPIPE);
    if (pthread_sigmask(SIG_BLOCK, &pipe, &old)) { errno = EIO; return -1; }
    if (sigpending(&pending) < 0) {
        pthread_sigmask(SIG_SETMASK, &old, NULL);
        errno = EIO;
        return -1;
    }
    ssize_t n = write(fd, bytes, len);
    int error = errno;
    if (n < 0 && error == EPIPE && !sigismember(&pending, SIGPIPE)) {
        struct timespec zero = {0};
        while (sigtimedwait(&pipe, NULL, &zero) < 0 && errno == EINTR) {}
    }
    pthread_sigmask(SIG_SETMASK, &old, NULL);
    errno = error;
    return n;
}

static void clip_forget(struct View *v, unsigned i)
{
    struct Clip *clip = v->clips[i];
    wl_data_source_destroy(clip->source);
    v->clips[i] = NULL;
    clip_unref(clip);
}

static void clip_target(void *d, struct wl_data_source *s, const char *mime)
{ (void)d; (void)s; (void)mime; }

static void clip_send(void *d, struct wl_data_source *s, const char *mime, int32_t fd)
{
    struct View *v = d;
    struct Clip *clip = NULL;
    for (unsigned i = 0; i < CLIP_SLOTS; ++i)
        if (v->clips[i] && v->clips[i]->source == s) clip = v->clips[i];
    struct stat info;
    // POLLOUT/O_NONBLOCK cannot bound writes to an arbitrary regular file or
    // device. Normal Wayland clipboard recipients hand us a pipe or socket.
    if (clip && (!strcmp(mime, utf8_mime) || !strcmp(mime, text_mime)) &&
        fstat(fd, &info) == 0 && (S_ISFIFO(info.st_mode) || S_ISSOCK(info.st_mode))) {
        for (unsigned i = 0; i < CLIP_SLOTS; ++i) {
            struct Transfer *x = &v->transfers[i];
            if (x->clip) continue;
            int flags = fcntl(fd, F_GETFL);
            if (flags < 0 || fcntl(fd, F_SETFL, flags | O_NONBLOCK) < 0) break;
            ++clip->refs;
            *x = (struct Transfer){.clip = clip, .fd = fd, .deadline = now_ms()+CLIP_TIMEOUT_MS};
            return;
        }
    }
    close(fd);
}

static void clip_cancel(void *d, struct wl_data_source *s)
{
    struct View *v = d;
    for (unsigned i = 0; i < CLIP_SLOTS; ++i)
        if (v->clips[i] && v->clips[i]->source == s) { clip_forget(v, i); return; }
}

static const struct wl_data_source_listener clip_source = {
    .target = clip_target, .send = clip_send, .cancelled = clip_cancel,
};

void st_view_paste_cancel(uintptr_t view)
{
    struct View *v = (void *)view;
    if (!v->paste.bytes) return;
    if (v->paste.fd >= 0) close(v->paste.fd);
    free(v->paste.bytes);
    v->paste = (struct PasteRead){0};
}

static void offer_destroy(struct Offer *o)
{
    if (o->proxy) wl_data_offer_destroy(o->proxy);
    *o = (struct Offer){0};
}

static void reset_selection(struct View *v)
{
    st_view_paste_cancel((uintptr_t)v);
    offer_destroy(&v->selection);
    ++v->selection_epoch;
}

static void offer_mime(void *d, struct wl_data_offer *offer, const char *mime)
{
    struct View *v = d;
    if (v->announced.proxy != offer) return;
    unsigned priority = 0;
    if (!strcasecmp(mime, utf8_mime) || !strcasecmp(mime, "text/plain; charset=utf-8")) priority = 3;
    else if (!strcmp(mime, "UTF8_STRING")) priority = 2;
    else if (!strcasecmp(mime, text_mime)) priority = 1;
    if (priority > v->announced.priority) {
        v->announced.priority = priority;
        strcpy(v->announced.mime, mime); // Only the bounded, recognized spellings above.
    }
}
static const struct wl_data_offer_listener mime_offer = {.offer = offer_mime};
static void data_offer(void *d, struct wl_data_device *dev, struct wl_data_offer *offer)
{
    (void)dev;
    struct View *v = d;
    // A data_offer and its MIME events immediately precede enter or selection.
    offer_destroy(&v->announced);
    v->announced.proxy = offer;
    wl_data_offer_add_listener(offer, &mime_offer, v);
}
static void data_enter(void *d, struct wl_data_device *dev, uint32_t serial, struct wl_surface *s,
                       wl_fixed_t x, wl_fixed_t y, struct wl_data_offer *offer)
{
    (void)dev; (void)serial; (void)s; (void)x; (void)y;
    struct View *v = d;
    if (offer && offer == v->announced.proxy) offer_destroy(&v->announced);
}
static void data_noop(void *d, struct wl_data_device *dev) { (void)d; (void)dev; }
static void data_motion(void *d, struct wl_data_device *dev, uint32_t time, wl_fixed_t x, wl_fixed_t y)
{ (void)d; (void)dev; (void)time; (void)x; (void)y; }
static void data_selection(void *d, struct wl_data_device *dev, struct wl_data_offer *offer)
{
    (void)dev;
    struct View *v = d;
    reset_selection(v);
    if (offer && offer == v->announced.proxy) {
        v->selection = v->announced;
        v->announced = (struct Offer){0};
    }
}
static const struct wl_data_device_listener clipboard = {
    data_offer, data_enter, data_noop, data_motion, data_noop, data_selection,
};

int st_view_copy(uintptr_t view, uint32_t serial, const uint8_t *bytes, int len)
{
    struct View *v = (void *)view;
    if (!v || !v->data_device || len <= 0 || len > CLIP_LIMIT) return 0;
    unsigned i = 0;
    while (i < CLIP_SLOTS && v->clips[i]) ++i;
    if (i == CLIP_SLOTS) return 0;
    struct Clip *clip = malloc(sizeof *clip+(size_t)len);
    if (!clip) return 0;
    struct wl_data_source *source = wl_data_device_manager_create_data_source(v->data_manager);
    if (!source) { free(clip); return 0; }
    *clip = (struct Clip){.source = source, .len = (size_t)len, .refs = 1};
    memcpy(clip->bytes, bytes, (size_t)len);
    v->clips[i] = clip;
    wl_data_source_add_listener(source, &clip_source, v);
    wl_data_source_offer(source, utf8_mime);
    wl_data_source_offer(source, text_mime);
    wl_data_device_set_selection(v->data_device, source, serial);
    return 1;
}

int st_view_paste_begin(uintptr_t view, uint32_t selection_epoch)
{
    struct View *v = (void *)view;
    st_view_paste_cancel(view);
    if (!v->keyboard_focus || v->modal_input || selection_epoch != v->selection_epoch || !v->selection.priority)
        return 0;
    uint8_t *bytes = malloc(PASTE_LIMIT+1); // One extra byte distinguishes EOF at the limit from overflow.
    if (!bytes) return 0;
    int fd[2];
    if (pipe2(fd, O_CLOEXEC) < 0) { free(bytes); return 0; }
    if (fcntl(fd[0], F_SETFL, O_NONBLOCK) < 0) { close(fd[0]); close(fd[1]); free(bytes); return 0; }
    wl_data_offer_receive(v->selection.proxy, v->selection.mime, fd[1]);
    close(fd[1]);
    v->paste = (struct PasteRead){.bytes = bytes, .fd = fd[0], .deadline = now_ms()+CLIP_TIMEOUT_MS};
    return 1;
}

// -1 pending, 0 absent/cancelled, positive complete. Never deliver a partial read.
int st_view_paste_size(uintptr_t view)
{
    struct PasteRead *p = &((struct View *)view)->paste;
    if (!p->bytes) return 0;
    return p->fd >= 0 ? -1 : (int)p->len;
}

int st_view_paste_take(uintptr_t view, uint8_t *bytes, int len)
{
    if (len <= 0 || st_view_paste_size(view) != len) return 0;
    memcpy(bytes, ((struct View *)view)->paste.bytes, (size_t)len);
    st_view_paste_cancel(view);
    return 1;
}

static void paste_read(struct View *v, short events)
{
    struct PasteRead *p = &v->paste;
    if (now_ms() >= p->deadline || (events & (POLLERR | POLLNVAL))) {
        st_view_paste_cancel((uintptr_t)v);
        return;
    }
    size_t room = PASTE_LIMIT+1-p->len;
    ssize_t n = read(p->fd, p->bytes+p->len, room < 32768 ? room : 32768);
    if (n > 0) {
        p->len += (size_t)n;
        if (p->len > PASTE_LIMIT) st_view_paste_cancel((uintptr_t)v);
    } else if (n == 0 && p->len) {
        close(p->fd);
        p->fd = -1;
    } else if (!n || (errno != EINTR && errno != EAGAIN)) st_view_paste_cancel((uintptr_t)v);
}

static unsigned mods_for(struct View *v, uint32_t code)
{
    if (!v->keys) return 0;
    unsigned mods = 0;
    if (xkb_state_mod_name_is_active(v->keys, XKB_MOD_NAME_SHIFT, XKB_STATE_MODS_EFFECTIVE) > 0)
        mods |= VTERM_MOD_SHIFT;
    if (xkb_state_mod_name_is_active(v->keys, XKB_MOD_NAME_CTRL, XKB_STATE_MODS_EFFECTIVE) > 0)
        mods |= VTERM_MOD_CTRL;
    if (xkb_state_mod_name_is_active(v->keys, XKB_MOD_NAME_ALT, XKB_STATE_MODS_EFFECTIVE) > 0 &&
        (!code || xkb_state_mod_index_is_consumed(v->keys, code,
            xkb_keymap_mod_get_index(xkb_state_get_keymap(v->keys), XKB_MOD_NAME_ALT)) == 0))
        mods |= VTERM_MOD_ALT;
    return mods;
}

static void queue_input(struct View *v, struct Input input)
{
    if (v->hidden) return;
    const unsigned cap = sizeof v->input/sizeof *v->input;
    if (input.kind == INPUT_MOTION) {
        struct Input *prev = &v->input[(v->tail+cap-1)%cap];
        // Keep the final position of an uninterrupted run, never coalesce
        // across a button, focus, scroll, or keyboard event.
        if (v->head != v->tail && prev->kind == INPUT_MOTION && prev->key.mods == input.key.mods) {
            *prev = input;
            return;
        }
        if (v->motions == MOTION_LIMIT) return;
    }
    unsigned next = (v->tail+1) % cap;
    if (next == v->head) {
        if (input.kind != INPUT_MOTION) v->failed = 1;
        return;
    }
    if (input.kind == INPUT_MOTION) ++v->motions;
    v->input[v->tail] = input;
    v->tail = next;
}

static void queue_symbol(struct View *v, uint32_t sym, unsigned mods, uint32_t serial, bool physical)
{
    /* XKB's UTF conversion can apply Ctrl itself. Keep the untranslated
       scalar so libvterm can encode Ctrl consistently with special keys. */
    queue_input(v, (struct Input){.key = {sym, xkb_keysym_to_utf32(sym), mods}, .kind = INPUT_KEY,
                                  .delta = v->frames, .serial = serial, .physical = physical,
                                  .selection_epoch = v->selection_epoch});
}

static int compose_key(struct View *v, uint32_t sym, unsigned mods, uint32_t serial)
{
    if (v->compose) {
        if (mods & (VTERM_MOD_CTRL | VTERM_MOD_ALT)) xkb_compose_state_reset(v->compose);
        else {
            xkb_compose_state_feed(v->compose, sym);
            switch (xkb_compose_state_get_status(v->compose)) {
            case XKB_COMPOSE_COMPOSING: return 0;
            case XKB_COMPOSE_COMPOSED:
                sym = xkb_compose_state_get_one_sym(v->compose);
                xkb_compose_state_reset(v->compose);
                if (sym != XKB_KEY_NoSymbol) queue_symbol(v, sym, mods, serial, true);
                return 0;
            case XKB_COMPOSE_CANCELLED:
                xkb_compose_state_reset(v->compose);
                break;
            case XKB_COMPOSE_NOTHING: break;
            }
        }
    }
    queue_symbol(v, sym, mods, serial, true);
    return 1;
}

static void key(void *data, struct wl_keyboard *k, uint32_t serial, uint32_t time,
                uint32_t code, uint32_t state)
{
    (void)k; (void)time;
    struct View *v = data;
    if (!v->keys) return;
    code += 8;
    if (state != WL_KEYBOARD_KEY_STATE_PRESSED) {
        if (code == v->repeat_code) v->repeat_at = 0;
        return;
    }
    uint32_t sym = xkb_state_key_get_one_sym(v->keys, code);
    unsigned mods = mods_for(v, code);
    if (v->modal_input) {
        v->repeat_at = 0;
        queue_symbol(v, sym, mods, serial, true);
        if (v->modal_input != 2 || mods || (sym != XKB_KEY_Up && sym != XKB_KEY_Down)) return;
    } else if (!compose_key(v, sym, mods, serial)) {
        v->repeat_at = 0;
        return;
    }
    if (v->repeat_rate > 0 && xkb_keymap_key_repeats(xkb_state_get_keymap(v->keys), code)) {
        v->repeat_code = code;
        v->repeat_serial = serial;
        v->repeat_at = now_ms()+v->repeat_delay;
    }
}
static void mods(void *data, struct wl_keyboard *k, uint32_t serial, uint32_t dep,
                 uint32_t lat, uint32_t locked, uint32_t group)
{
    (void)k; (void)serial;
    struct View *v = data;
    if (v->keys) xkb_state_update_mask(v->keys, dep, lat, locked, 0, 0, group);
}
static void repeat(void *d, struct wl_keyboard *k, int32_t rate, int32_t delay)
{
    (void)k;
    struct View *v = d;
    v->repeat_rate = rate;
    v->repeat_delay = delay > 0 ? delay : 0;
    v->repeat_at = 0;
}
static const struct wl_keyboard_listener keyboard = {keymap, enter, leave, key, mods, repeat};

static void pointer_enter(void *data, struct wl_pointer *p, uint32_t serial, struct wl_surface *surface,
                          wl_fixed_t x, wl_fixed_t y)
{
    (void)p; (void)serial;
    struct View *v = data;
    v->pointer_focus = surface == v->surface;
    v->pointer_x = x;
    v->pointer_y = y;
}

static void reset_axis_frame(struct View *v)
{
    v->axis_delta = v->axis_discrete = v->axis_value120 = 0;
#ifndef STRIKER_RELEASE
    v->axis_events = 0;
#endif
    v->value120_events = v->discrete_events = 0;
    v->axis_stop = v->have_source = 0;
}

static void pointer_leave(void *data, struct wl_pointer *p, uint32_t serial, struct wl_surface *surface)
{
    (void)p; (void)serial; (void)surface;
    struct View *v = data;
    v->pointer_focus = 0;
    v->pointer_buttons = 0;
    reset_axis_frame(v);
    queue_input(v, (struct Input){.kind = INPUT_POINTER_RESET});
}

static void pointer_motion(void *data, struct wl_pointer *p, uint32_t time, wl_fixed_t x, wl_fixed_t y)
{
    (void)p; (void)time;
    struct View *v = data;
    if (!v->pointer_focus) return;
    v->pointer_x = x;
    v->pointer_y = y;
    queue_input(v, (struct Input){.kind = INPUT_MOTION, .x = x, .y = y,
                                .key.mods = mods_for(v, 0), .buttons = v->pointer_buttons});
}

static void pointer_button(void *d, struct wl_pointer *p, uint32_t serial, uint32_t time, uint32_t code, uint32_t state)
{
    (void)p;
    struct View *v = d;
    int button = code == BTN_LEFT ? 1 : code == BTN_MIDDLE ? 2 : code == BTN_RIGHT ? 3 : 0;
    if (!v->pointer_focus || !button) return;
    int down = state == WL_POINTER_BUTTON_STATE_PRESSED;
    unsigned bit = 1u << (button-1);
    if (down) v->pointer_buttons |= bit;
    else v->pointer_buttons &= ~bit;
    queue_input(v, (struct Input){.kind = down ? INPUT_BUTTON_DOWN : INPUT_BUTTON_UP,
                                  .x = v->pointer_x, .y = v->pointer_y, .delta = v->frames,
                                  .key.mods = mods_for(v, 0), .serial = serial, .time = time,
                                  .button = button, .buttons = v->pointer_buttons, .physical = true});
}

static void pointer_source(void *data, struct wl_pointer *p, uint32_t source)
{
    (void)p;
    struct View *v = data;
    v->have_source = 1;
    v->axis_source = source;
}

static void pointer_frame(void *data, struct wl_pointer *p)
{
    (void)p;
    struct View *v = data;
    /* Wheel metadata describes the same motion as axis, not a second scroll.
       Without it, a known wheel frame gets one detent in the direction of
       motion: axis distance has no defined conversion to wheel clicks. */
    int wheel_source = v->have_source && (v->axis_source == WL_POINTER_AXIS_SOURCE_WHEEL ||
                                          v->axis_source == WL_POINTER_AXIS_SOURCE_WHEEL_TILT);
    int wheel = v->value120_events || v->discrete_events || wheel_source;
    int64_t delta = v->axis_delta;
    if (v->value120_events) delta = v->axis_value120;
    else if (v->discrete_events) delta = v->axis_discrete;
    else if (wheel_source && delta) delta = delta < 0 ? -120 : 120;
#ifndef STRIKER_RELEASE
    if (v->scroll_trace && (v->axis_events || v->discrete_events || v->value120_events || v->axis_stop)) {
        /* Raw vertical sums and counts show coalescing, even if the sum is zero.
           Source is the Wayland enum (wheel=0, finger=1, continuous=2, tilt=3). */
        fprintf(stderr, "striker scroll wayland source=%" PRId64 " stop=%d axis_fixed=%" PRId64
                " axis_events=%u discrete=%" PRId64 " discrete_events=%u value120=%" PRId64
                " value120_events=%u kind=%s delta=%" PRId64 " queued=%d\n",
                v->have_source ? (int64_t)v->axis_source : -1, v->axis_stop, v->axis_delta, v->axis_events,
                v->axis_discrete / 120, v->discrete_events, v->axis_value120, v->value120_events,
                wheel ? "wheel" : "axis", delta, !!(v->pointer_focus && delta));
    }
#endif
    if (v->pointer_focus && delta)
        queue_input(v, (struct Input){.key.mods = mods_for(v, 0), .kind = wheel ? INPUT_WHEEL : INPUT_AXIS,
                                     .x = v->pointer_x, .y = v->pointer_y, .delta = delta});
    if (v->pointer_focus && v->axis_stop) queue_input(v, (struct Input){.kind = INPUT_AXIS_STOP});
    reset_axis_frame(v);
}

static void pointer_axis(void *data, struct wl_pointer *p, uint32_t time, uint32_t axis, wl_fixed_t value)
{
    (void)time;
    struct View *v = data;
    if (axis != WL_POINTER_AXIS_VERTICAL_SCROLL) return;
    v->axis_delta += value;
#ifndef STRIKER_RELEASE
    ++v->axis_events;
#endif
    if (!v->pointer_frames) pointer_frame(v, p);
}

static void pointer_stop(void *data, struct wl_pointer *p, uint32_t time, uint32_t axis)
{
    (void)p; (void)time;
    if (axis == WL_POINTER_AXIS_VERTICAL_SCROLL) ((struct View *)data)->axis_stop = 1;
}

static void pointer_discrete(void *data, struct wl_pointer *p, uint32_t axis, int32_t steps)
{
    (void)p;
    struct View *v = data;
    if (axis == WL_POINTER_AXIS_VERTICAL_SCROLL) {
        v->axis_discrete += (int64_t)steps * 120;
        ++v->discrete_events;
    }
}

static void pointer_value120(void *data, struct wl_pointer *p, uint32_t axis, int32_t value)
{
    (void)p;
    struct View *v = data;
    if (axis == WL_POINTER_AXIS_VERTICAL_SCROLL) {
        v->axis_value120 += value;
        ++v->value120_events;
    }
}

static const struct wl_pointer_listener pointer = {
    .enter = pointer_enter, .leave = pointer_leave, .motion = pointer_motion, .button = pointer_button,
    .axis = pointer_axis, .frame = pointer_frame, .axis_source = pointer_source, .axis_stop = pointer_stop,
    .axis_discrete = pointer_discrete, .axis_value120 = pointer_value120,
};

static void destroy_pointer(struct View *v)
{
    if (wl_pointer_get_version(v->pointer) >= WL_POINTER_RELEASE_SINCE_VERSION) wl_pointer_release(v->pointer);
    else wl_pointer_destroy(v->pointer);
    v->pointer = NULL;
}

static void caps(void *data, struct wl_seat *seat, uint32_t caps)
{
    struct View *v = data;
    if ((caps & WL_SEAT_CAPABILITY_KEYBOARD) && !v->keyboard) {
        v->keyboard = wl_seat_get_keyboard(seat);
        if (!v->keyboard || wl_keyboard_add_listener(v->keyboard, &keyboard, v) < 0) v->failed = 1;
    } else if (!(caps & WL_SEAT_CAPABILITY_KEYBOARD) && v->keyboard) {
        if (wl_keyboard_get_version(v->keyboard) >= 3) wl_keyboard_release(v->keyboard);
        else wl_keyboard_destroy(v->keyboard);
        v->keyboard = NULL;
        v->keyboard_focus = false;
        reset_selection(v);
        v->repeat_at = 0;
    }
    if ((caps & WL_SEAT_CAPABILITY_POINTER) && !v->pointer) {
        v->pointer = wl_seat_get_pointer(seat);
        if (!v->pointer || wl_pointer_add_listener(v->pointer, &pointer, v) < 0) v->failed = 1;
        else v->pointer_frames = wl_pointer_get_version(v->pointer) >= WL_POINTER_FRAME_SINCE_VERSION;
    } else if (!(caps & WL_SEAT_CAPABILITY_POINTER) && v->pointer) {
        pointer_leave(v, v->pointer, 0, v->surface);
        destroy_pointer(v);
    }
}
static void seat_name(void *data, struct wl_seat *seat, const char *name)
{ (void)data; (void)seat; (void)name; }
static const struct wl_seat_listener seat = {caps, seat_name};

static void ping(void *d, struct xdg_wm_base *wm, uint32_t serial)
{ (void)d; xdg_wm_base_pong(wm, serial); }
static const struct xdg_wm_base_listener wm = {ping};
static void format(void *d, struct zwp_linux_dmabuf_v1 *p, uint32_t f)
{ (void)d; (void)p; (void)f; }
static void modifier(void *d, struct zwp_linux_dmabuf_v1 *p, uint32_t f, uint32_t hi, uint32_t lo)
{ (void)d; (void)p; (void)f; (void)hi; (void)lo; }
static const struct zwp_linux_dmabuf_v1_listener dmabuf = {format, modifier};
static void global(void *data, struct wl_registry *r, uint32_t n, const char *name, uint32_t ver)
{
    struct View *v = data;
    if (!v->compositor && !strcmp(name, wl_compositor_interface.name) && ver >= 4)
        v->compositor = wl_registry_bind(r, n, &wl_compositor_interface, 4);
    if (!v->seat && !strcmp(name, wl_seat_interface.name)) {
        const uint32_t want = WL_POINTER_AXIS_VALUE120_SINCE_VERSION;
        v->seat = wl_registry_bind(r, n, &wl_seat_interface, ver < want ? ver : want);
        if (!v->seat || wl_seat_add_listener(v->seat, &seat, v) < 0) v->failed = 1;
    }
    if (!v->data_manager && !strcmp(name, wl_data_device_manager_interface.name))
        v->data_manager = wl_registry_bind(r, n, &wl_data_device_manager_interface, ver < 2 ? ver : 2);
    if (!v->data_device && v->data_manager && v->seat) {
        v->data_device = wl_data_device_manager_get_data_device(v->data_manager, v->seat);
        if (v->data_device) wl_data_device_add_listener(v->data_device, &clipboard, v);
    }
    if (!v->wm && !strcmp(name, xdg_wm_base_interface.name)) {
        v->wm = wl_registry_bind(r, n, &xdg_wm_base_interface, 1);
        if (!v->wm || xdg_wm_base_add_listener(v->wm, &wm, v) < 0) v->failed = 1;
    }
    if (!v->dmabuf && !strcmp(name, zwp_linux_dmabuf_v1_interface.name) && ver >= 3) {
        v->dmabuf = wl_registry_bind(r, n, &zwp_linux_dmabuf_v1_interface, 3);
        if (!v->dmabuf || zwp_linux_dmabuf_v1_add_listener(v->dmabuf, &dmabuf, v) < 0) v->failed = 1;
    }
}
static void remove_global(void *d, struct wl_registry *r, uint32_t n) { (void)d; (void)r; (void)n; }
static const struct wl_registry_listener registry = {global, remove_global};
static void publish_size(struct View *v)
{
    if (!v->revision || v->size.width != v->pending.width || v->size.height != v->pending.height) {
        v->size = v->pending;
        ++v->revision;
    }
}

static void configure(void *data, struct xdg_surface *xdg, uint32_t serial)
{
    xdg_surface_ack_configure(xdg, serial);
    publish_size(data);
}
static const struct xdg_surface_listener surface = {configure};
static void top_configure(void *data, struct xdg_toplevel *top, int32_t w, int32_t h, struct wl_array *a)
{
    (void)top; (void)a;
    struct View *v = data;
#ifndef STRIKER_RELEASE
    if (v->fixture) return;
#endif
    if (w > 0) v->pending.width = w;
    if (h > 0) v->pending.height = h;
}
static void queue_close(struct View *v)
{
    if (!v->close_queued) {
        v->close_queued = 1;
        queue_input(v, (struct Input){.kind = INPUT_CLOSE});
    }
}
static void top_close(void *data, struct xdg_toplevel *top)
{
    (void)top;
    queue_close(data);
}
static const struct xdg_toplevel_listener top = {.configure = top_configure, .close = top_close};

#ifdef HAVE_LIBDECOR
static _Thread_local struct Decorations *dispatching_decor;

static void decor_error(struct libdecor *context, enum libdecor_error error, const char *message)
{
    (void)context;
    (void)error;
    fprintf(stderr, "Striker: libdecor: %s\n", message);
    if (dispatching_decor) dispatching_decor->failed = true;
}
static struct libdecor_interface decor_interface = {.error = decor_error};

static void decorated_configure(struct libdecor_frame *frame, struct libdecor_configuration *configuration, void *data)
{
    struct View *v = data;
    struct Decorations *d = v->decor;
    int w, h;
    if (d->configuration_get_content_size(configuration, frame, &w, &h)) top_configure(v, NULL, w, h, NULL);
    struct libdecor_state *state = d->state_new(v->pending.width, v->pending.height);
    if (!state) { v->failed = 1; return; }
    d->configuring = true;
    d->frame_commit(frame, state, configuration);
    d->configuring = false;
    d->state_free(state);
    publish_size(v);
    wl_surface_commit(v->surface);
}

static void decorated_close(struct libdecor_frame *frame, void *data)
{
    (void)frame;
    queue_close(data);
}

static void decorated_commit(struct libdecor_frame *frame, void *data)
{
    (void)frame;
    struct View *v = data;
    if (v->revision && !v->decor->configuring) wl_surface_commit(v->surface);
}

static struct libdecor_frame_interface decorated_frame = {
    .configure = decorated_configure, .close = decorated_close, .commit = decorated_commit,
};

static void decor_dispose(struct Decorations *d)
{
    if (d->context && !d->failed) d->unref(d->context);
    dlclose(d->library);
    free(d);
}

static void decor_start(struct View *v)
{
    void *library = dlopen("libdecor-0.so.0", RTLD_NOW | RTLD_LOCAL);
    if (!library) return;
    struct Decorations *d = calloc(1, sizeof *d);
    if (!d) { dlclose(library); return; }
    d->library = library;
#define LOAD_DECOR(name) if (!(d->name = (__typeof__(d->name))dlsym(library, "libdecor_" #name))) goto unavailable;
    DECOR_SYMBOLS(LOAD_DECOR)
#undef LOAD_DECOR
    dispatching_decor = d;
    d->context = d->new(v->display, &decor_interface);
    dispatching_decor = NULL;
    if (d->failed) { v->failed = 1; v->decor = d; return; }
    if (!d->context) goto unavailable;
    d->fd = d->get_fd(d->context);
    if (d->fd < 0) goto unavailable;
    v->decor = d;
    return;
 unavailable:
    decor_dispose(d);
}

static int decor_dispatch(struct View *v)
{
    struct Decorations *d = v->decor;
    dispatching_decor = d;
    errno = 0;
    int dispatched = d->dispatch(d->context, 0);
    bool interrupted = dispatched == -EINTR || (dispatched == -1 && errno == EINTR);
    dispatching_decor = NULL;
    if (d->failed || wl_display_get_error(v->display)) return -1;
    return interrupted ? 0 : dispatched;
}
#endif

void st_view_title(uintptr_t view, const char *title)
{
    struct View *v = (void *)view;
#ifndef STRIKER_RELEASE
    if (v->fixture) return;
#endif
    if (!*title) title = "Striker";
    if (!strcmp(v->title, title)) return;
    strcpy(v->title, title);
#ifdef HAVE_LIBDECOR
    if (v->decor && v->decor->frame) v->decor->frame_set_title(v->decor->frame, v->title);
    else
#endif
    if (v->top) xdg_toplevel_set_title(v->top, v->title);
}

static void unmap_view(struct View *v);
static int map_view(struct View *v)
{
    if (!v->compositor || !v->wm || !v->dmabuf) {
        fprintf(stderr, "Striker: Wayland needs wl_compositor v4, xdg-shell and linux-dmabuf v3\n");
        return 0;
    }
    v->surface = wl_compositor_create_surface(v->compositor);
    if (!v->surface) return 0;
#ifdef HAVE_LIBDECOR
    if (v->decor) {
        struct Decorations *d = v->decor;
        d->frame = d->decorate(d->context, v->surface, &decorated_frame, v);
        if (d->frame) {
            d->frame_set_app_id(d->frame, "local.striker.milestone");
            d->frame_set_title(d->frame, v->title);
#ifndef STRIKER_RELEASE
            if (v->fixture) {
                d->frame_set_min_content_size(d->frame, v->pending.width, v->pending.height);
                d->frame_set_max_content_size(d->frame, v->pending.width, v->pending.height);
            } else
#endif
            d->frame_set_min_content_size(d->frame, v->min_width, v->min_height);
            v->revision = 0;
            v->frames = 0;
            d->frame_map(d->frame);
            return 1;
        }
    }
#endif
    v->xdg = xdg_wm_base_get_xdg_surface(v->wm, v->surface);
    if (!v->xdg || xdg_surface_add_listener(v->xdg, &surface, v) < 0) return 0;
    v->top = xdg_surface_get_toplevel(v->xdg);
    if (!v->top || xdg_toplevel_add_listener(v->top, &top, v) < 0) return 0;
    xdg_toplevel_set_app_id(v->top, "local.striker.milestone");
    xdg_toplevel_set_title(v->top, v->title);
#ifndef STRIKER_RELEASE
    if (v->fixture) {
        xdg_toplevel_set_min_size(v->top, v->pending.width, v->pending.height);
        xdg_toplevel_set_max_size(v->top, v->pending.width, v->pending.height);
    } else
#endif
    xdg_toplevel_set_min_size(v->top, v->min_width, v->min_height);
    v->revision = 0;
    v->frames = 0;
    wl_surface_commit(v->surface);
    return 1;
}
static void discovered(void *data, struct wl_callback *cb, uint32_t serial)
{
    (void)serial;
    struct View *v = data;
    wl_callback_destroy(cb);
    v->registry_done = NULL;
    if (!v->hidden && !map_view(v)) v->failed = 1;
}
static const struct wl_callback_listener discovered_cb = {discovered};

static void unmap_view(struct View *v)
{
    if (v->frame) wl_callback_destroy(v->frame);
    v->frame = NULL;
    for (int i = 0; i < SLOTS; ++i) {
        struct Slot *s = &v->slots[i];
        if (s->params) zwp_linux_buffer_params_v1_destroy(s->params);
        if (s->buffer) wl_buffer_destroy(s->buffer);
        *s = (struct Slot){.view = v, .index = i};
    }
#ifdef HAVE_LIBDECOR
    if (v->decor && v->decor->frame) {
        if (!v->decor->failed) v->decor->frame_unref(v->decor->frame);
        v->decor->frame = NULL;
    }
#endif
    if (v->top) xdg_toplevel_destroy(v->top);
    if (v->xdg) xdg_surface_destroy(v->xdg);
    if (v->surface) wl_surface_destroy(v->surface);
    v->top = NULL;
    v->xdg = NULL;
    v->surface = NULL;
    v->released = v->discarded = 0;
    v->importing = v->revision = 0;
}

void st_view_hide(uintptr_t view)
{
    struct View *v = (void *)view;
    v->hidden = true;
    v->keyboard_focus = false;
    v->pointer_focus = 0;
    v->pointer_buttons = 0;
    reset_axis_frame(v);
    reset_selection(v);
    st_view_modal_input(view, 1);
    v->head = v->tail = v->motions = v->close_queued = 0;
    // Retain the data device and published copy sources/transfers, not the
    // window, input queue or buffers. No surface remains for frame callbacks.
    unmap_view(v);
}

int st_view_show(uintptr_t view)
{
    struct View *v = (void *)view;
    if (!v->hidden || v->failed || wl_display_get_error(v->display)) return 0;
    if (v->registry_done) return -1;
    if (map_view(v)) return 1;
    unmap_view(v);
    return 0;
}

int st_view_reveal(uintptr_t view)
{
    struct View *v = (void *)view;
    if (v->failed || wl_display_get_error(v->display)) return 0;
    if (!v->revision) return -1; // Still waiting for configure; no buffer mapped yet.
    return 1;
}

void st_view_activate(uintptr_t view)
{
    struct View *v = (void *)view;
    v->hidden = false;
    st_view_modal_input(view, 0);
}

static uintptr_t open_view(int fixture, const struct Size *initial, int min_width, int min_height, int scroll_trace, bool hidden, int decorations)
{
    struct View *v = calloc(1, sizeof *v);
    if (!v) return 0;
    const char *title = "Striker";
#ifndef STRIKER_RELEASE
    v->fixture = fixture;
    v->scroll_trace = scroll_trace;
    if (fixture) title = "Striker GPU PTY fixture (Esc to close)";
#else
    (void)fixture;
    (void)scroll_trace;
#endif
    strcpy(v->title, title);
    v->hidden = hidden;
    v->modal_input = hidden;
    v->min_width = min_width;
    v->min_height = min_height;
    v->pending = *initial;
    v->xkb = xkb_context_new(XKB_CONTEXT_NO_DEFAULT_INCLUDES);
    v->display = wl_display_connect(NULL);
    if (!v->display || !v->xkb) goto fail;
#ifdef HAVE_LIBDECOR
    if (decorations == DECORATIONS_AUTO) {
        decor_start(v);
        if (v->failed) goto fail;
    }
#else
    (void)decorations;
#endif
    const char *locale = getenv("LC_ALL");
    if (!locale || !*locale) locale = getenv("LC_CTYPE");
    if (!locale || !*locale) locale = getenv("LANG");
    struct xkb_compose_table *compose = xkb_compose_table_new_from_locale(v->xkb,
        locale && *locale ? locale : "C.UTF-8", XKB_COMPOSE_COMPILE_NO_FLAGS);
    if (compose) {
        v->compose = xkb_compose_state_new(compose, XKB_COMPOSE_STATE_NO_FLAGS);
        xkb_compose_table_unref(compose);
    }
    v->registry = wl_display_get_registry(v->display);
    if (!v->registry || wl_registry_add_listener(v->registry, &registry, v) < 0) goto fail;
    v->registry_done = wl_display_sync(v->display);
    if (!v->registry_done || wl_callback_add_listener(v->registry_done, &discovered_cb, v) < 0) goto fail;
    for (int i = 0; i < SLOTS; ++i) v->slots[i] = (struct Slot){.view = v, .index = i};
    return (uintptr_t)v;
fail:
    fprintf(stderr, "Striker: cannot initialize its Wayland client\n");
    st_view_close((uintptr_t)v);
    return 0;
}

uintptr_t st_view_open(int fixture, const struct Size *initial, int min_width, int min_height, int scroll_trace, int decorations)
{
    return open_view(fixture, initial, min_width, min_height, scroll_trace, false, decorations);
}

uintptr_t st_view_reopen(const struct Size *initial, int min_width, int min_height, int scroll_trace)
{
    return open_view(0, initial, min_width, min_height, scroll_trace, true, DECORATIONS_NONE);
}

static void presented(void *data, struct wl_callback *cb, uint32_t time)
{
    (void)time;
    struct View *v = data;
    v->frame = NULL;
    ++v->frames;
    wl_callback_destroy(cb);
}
static const struct wl_callback_listener frame = {presented};
static void released(void *data, struct wl_buffer *buf)
{ (void)buf; struct Slot *s = data; s->view->released |= 1u << s->index; }
static const struct wl_buffer_listener buffer = {released};
static int commit(struct Slot *s)
{
    struct View *v = s->view;
    v->frame = wl_surface_frame(v->surface);
    if (!v->frame || wl_callback_add_listener(v->frame, &frame, v) < 0) return 0;
    wl_surface_attach(v->surface, s->buffer, 0, 0);
    wl_surface_damage_buffer(v->surface, 0, 0, s->size.width, s->size.height);
    wl_surface_commit(v->surface);
    return 1;
}
static void imported(void *data, struct zwp_linux_buffer_params_v1 *p, struct wl_buffer *b)
{
    struct Slot *s = data;
    s->params = NULL;
    s->view->importing = 0;
    zwp_linux_buffer_params_v1_destroy(p);
    if (s->revision != s->view->revision) {
        wl_buffer_destroy(b);
        s->view->discarded |= 1u << s->index;
        return;
    }
    s->buffer = b;
    if (wl_buffer_add_listener(b, &buffer, s) < 0 || !commit(s)) s->view->failed = 1;
}
static void import_failed(void *data, struct zwp_linux_buffer_params_v1 *p)
{
    struct Slot *s = data;
    s->params = NULL;
    zwp_linux_buffer_params_v1_destroy(p);
    fprintf(stderr, "Striker: compositor rejected GPU dma-buf; no software fallback\n");
    s->view->failed = 1;
}
static const struct zwp_linux_buffer_params_v1_listener params = {imported, import_failed};

int st_view_submit(uintptr_t view, int slot, const struct Size *size, int revision, const struct Dma *dma)
{
    struct View *v = (void *)view;
    struct Slot *s = v->slots+slot;
    if (revision != v->revision) return 0;
    if (dma->fd < 0) return s->buffer && s->revision == revision && commit(s);
    if (s->buffer) { wl_buffer_destroy(s->buffer); s->buffer = NULL; }
    s->size = *size;
    s->revision = revision;
    s->params = zwp_linux_dmabuf_v1_create_params(v->dmabuf);
    if (!s->params || zwp_linux_buffer_params_v1_add_listener(s->params, &params, s) < 0) return 0;
    v->importing = 1;
    zwp_linux_buffer_params_v1_add(s->params, dma->fd, 0, dma->offset, dma->stride, dma->hi, dma->lo);
    zwp_linux_buffer_params_v1_create(s->params, size->width, size->height, dma->format, 0);
    return 1;
}

int st_view_ready(uintptr_t view)
{
    struct View *v = (void *)view;
    if (v->failed || wl_display_get_error(v->display)) return -1;
    return v->revision && !v->frame && !v->importing;
}
int st_view_focused(uintptr_t view) { return ((struct View *)view)->keyboard_focus; }
int st_view_frames(uintptr_t view) { return ((struct View *)view)->frames; }
int st_view_size(uintptr_t view, struct Size *size)
{
    struct View *v = (void *)view;
    *size = v->size;
    return v->revision;
}
int st_view_input(uintptr_t view, struct Input *input)
{
    struct View *v = (void *)view;
    if (v->head == v->tail) return 0;
    *input = v->input[v->head];
    if (input->kind == INPUT_CLOSE) v->close_queued = 0;
    if (input->kind == INPUT_MOTION) --v->motions;
    v->head = (v->head+1) % (sizeof v->input/sizeof *v->input);
    return 1;
}
void st_view_stop_repeat(uintptr_t view, uint32_t serial)
{
    struct View *v = (void *)view;
    if (v->repeat_serial == serial) v->repeat_at = 0;
}

void st_view_modal_input(uintptr_t view, int enabled)
{
    struct View *v = (void *)view;
    v->modal_input = enabled;
    v->repeat_at = 0;
    if (v->compose) xkb_compose_state_reset(v->compose);
}
int st_view_release(uintptr_t view)
{
    struct View *v = (void *)view;
    unsigned mask = v->released;
    v->released = 0;
    return (int)mask;
}

int st_view_discarded(uintptr_t view)
{
    struct View *v = (void *)view;
    unsigned mask = v->discarded;
    v->discarded = 0;
    return (int)mask;
}

/* The only waits here are fd readiness with a Goose-supplied timeout. No
   EGL, driver/GBM, roundtrip, buffer acquisition or swap on this connection. */
int st_signal_open(void) { return eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK); }
int st_signal(int fd)
{
    int rc;
    do rc = eventfd_write(fd, 1); while (rc < 0 && errno == EINTR);
    return rc == 0;
}

int st_wait_job(uintptr_t view, int pty_fd, int want_write, int child_fd, int wake_fd, int ms, int job_fd)
{
    struct View *v = (void *)view;
    enum { base = 5 };
    struct pollfd fds[base+CLIP_SLOTS+1] = {{pty_fd, POLLIN | (want_write ? POLLOUT : 0), 0},
                    {-1, POLLIN, 0}, {wake_fd, POLLIN, 0}, {child_fd, POLLIN, 0}, {job_fd, POLLIN, 0}};
    bool reading = false;
    if (v) {
        int dispatched;
#ifdef HAVE_LIBDECOR
        if (v->decor) {
            dispatched = decor_dispatch(v);
            fds[1].fd = v->decor->fd;
        } else
#endif
        {
            dispatched = wl_display_dispatch_pending(v->display);
            fds[1].fd = wl_display_get_fd(v->display);
        }
        if (dispatched < 0) return 0;
        if (dispatched > 0 || v->failed || v->head != v->tail || v->released || v->discarded) return 1;
#ifdef HAVE_LIBDECOR
        if (!v->decor)
#endif
        {
            if (wl_display_prepare_read(v->display) < 0) return 1;
            reading = true;
        }
        if (wl_display_flush(v->display) < 0) {
            if (errno != EAGAIN) { if (reading) wl_display_cancel_read(v->display); return 0; }
            fds[1].events |= POLLOUT;
        }
        if (v->repeat_at) {
            int64_t left = v->repeat_at-now_ms();
            if (left <= 0) {
                if (reading) wl_display_cancel_read(v->display);
                queue_symbol(v, xkb_state_key_get_one_sym(v->keys, v->repeat_code), mods_for(v, v->repeat_code), 0, false);
                v->repeat_at = now_ms()+1000/v->repeat_rate+1;
                return 1;
            }
            if (ms < 0 || left < ms) ms = (int)left;
        }
    }
    for (unsigned i = 0; v && i < CLIP_SLOTS; ++i) {
        struct Transfer *x = &v->transfers[i];
        fds[base+i] = (struct pollfd){.fd = -1, .events = POLLOUT};
        if (!x->clip) continue;
        int64_t left = x->deadline-now_ms();
        if (left <= 0) { transfer_close(x); continue; }
        fds[base+i].fd = x->fd;
        if (ms < 0 || left < ms) ms = (int)left;
    }
    struct pollfd *paste = &fds[base+CLIP_SLOTS];
    *paste = (struct pollfd){.fd = -1, .events = POLLIN};
    if (v && v->paste.bytes && v->paste.fd >= 0) {
        int64_t left = v->paste.deadline-now_ms();
        if (left <= 0) { if (reading) wl_display_cancel_read(v->display); st_view_paste_cancel(view); return 1; }
        paste->fd = v->paste.fd;
        if (ms < 0 || left < ms) ms = (int)left;
    }
    int n = poll(fds, base+(v ? CLIP_SLOTS+1 : 0), ms);
    int ok = n >= 0 || errno == EINTR;
    if (n > 0 && (fds[2].revents & POLLIN)) {
        eventfd_t count;
        if (eventfd_read(wake_fd, &count) < 0 && errno != EAGAIN && errno != EINTR) ok = 0;
    }
    if (v) {
        if (n > 0 && paste->revents) paste_read(v, paste->revents);
        for (unsigned i = 0; n > 0 && i < CLIP_SLOTS; ++i) {
            struct Transfer *x = &v->transfers[i];
            short events = fds[base+i].revents;
            if (!events) continue;
            if (events & (POLLERR | POLLHUP | POLLNVAL)) { transfer_close(x); continue; }
            size_t len = x->clip->len-x->at;
            ssize_t wrote = clip_write(x->fd, x->clip->bytes+x->at, len < 65536 ? len : 65536);
            if (wrote > 0) x->at += (size_t)wrote;
            if (x->at == x->clip->len || (wrote < 0 && errno != EINTR && errno != EAGAIN)) transfer_close(x);
        }
#ifdef HAVE_LIBDECOR
        if (v->decor) {
            if (n > 0 && (fds[1].revents & (POLLERR | POLLHUP | POLLNVAL))) return 0;
            if (n > 0 && (fds[1].revents & POLLIN) && decor_dispatch(v) < 0) return 0;
        } else
#endif
        if (n > 0 && (fds[1].revents & (POLLIN | POLLERR | POLLHUP | POLLNVAL))) {
            if (wl_display_read_events(v->display) < 0 || wl_display_dispatch_pending(v->display) < 0) return 0;
        } else wl_display_cancel_read(v->display);
    }
    return ok;
}

int st_wait(uintptr_t view, int pty_fd, int want_write, int child_fd, int wake_fd, int ms)
{
    return st_wait_job(view, pty_fd, want_write, child_fd, wake_fd, ms, -1);
}

void st_view_close(uintptr_t view)
{
    struct View *v = (void *)view;
    if (v->registry_done) wl_callback_destroy(v->registry_done);
    unmap_view(v);
    if (v->pointer) destroy_pointer(v);
    if (v->keyboard) wl_keyboard_destroy(v->keyboard);
    for (unsigned i = 0; i < CLIP_SLOTS; ++i) {
        if (v->transfers[i].clip) transfer_close(&v->transfers[i]);
        if (v->clips[i]) clip_forget(v, i);
    }
    reset_selection(v);
    offer_destroy(&v->announced);
    if (v->data_device) {
        if (wl_data_device_get_version(v->data_device) >= WL_DATA_DEVICE_RELEASE_SINCE_VERSION)
            wl_data_device_release(v->data_device);
        else wl_data_device_destroy(v->data_device);
    }
    if (v->data_manager) wl_data_device_manager_destroy(v->data_manager);
    if (v->seat) wl_seat_destroy(v->seat);
    if (v->wm) xdg_wm_base_destroy(v->wm);
    if (v->dmabuf) zwp_linux_dmabuf_v1_destroy(v->dmabuf);
    if (v->compositor) wl_compositor_destroy(v->compositor);
    if (v->registry) wl_registry_destroy(v->registry);
#ifdef HAVE_LIBDECOR
    if (v->decor) {
        struct Decorations *d = v->decor;
        if (d->failed) { wl_display_disconnect(v->display); v->display = NULL; }
        decor_dispose(d);
    }
#endif
    if (v->display) wl_display_disconnect(v->display);
    xkb_compose_state_unref(v->compose);
    xkb_state_unref(v->keys);
    xkb_context_unref(v->xkb);
    free(v);
}
