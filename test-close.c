/* Private Wayland protocol fixture: real close, keyboard, pointer, frame and
 * buffer traffic using Striker's regular executable, EGL renderer and PTY.
 * No desktop, input device, desktop automation API or production test hooks. */
#define _GNU_SOURCE
#include "xdg-shell-server.h"
#include "xdg-decoration-server.h"
#include <dlfcn.h>
#include "linux-dmabuf-server.h"
#include "native.h"
#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <GLES2/gl2.h>
#include <GLES2/gl2ext.h>
#include <assert.h>
#include <dirent.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <errno.h>
#include <fcntl.h>
#include <linux/input-event-codes.h>
#include <limits.h>
#include <stdint.h>
#include <poll.h>
#include <signal.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/ioctl.h>
#include <sys/prctl.h>
#include <sys/wait.h>
#include <termios.h>
#include <time.h>
#include <unistd.h>
#include <wayland-server.h>
#include <xkbcommon/xkbcommon.h>

struct Test {
    struct wl_display *display;
    struct wl_client *peer;
    pid_t peer_pid;
    struct wl_listener peer_destroy;
    bool parking, gui, hint, jobs_frame, parked_panel, hidden_ink;
    int job_rows, job_selected, job_first_x, job_first_y, job_current_ink;
    int width, height;
    struct wl_resource *surface, *xdg, *top, *keyboard, *pointer, *frame, *buffer;
    unsigned commits, shift_mask, ctrl_mask, titles, decorations;
    int min_width, min_height;
    char title[TITLE_LIMIT+1];
    bool painted, inspect, clipboard, highlighted, hold_frame;
    struct SyncTest *sync;
    bool history, history_frame, history_selected;
    unsigned history_selection_y, history_query_ink;
    uint32_t copy_serial, time;
    unsigned copies, mimes;
    struct wl_resource *source, *device;
    const char *fontconfig, *paste_mime;
    unsigned paste_requests;
    int paste_writer;
    off_t captured;
    int configured, status;
    pid_t process;
};
static pid_t current;
struct Image { int fd; uint32_t stride, offset, format, hi, lo; int w, h; };
static EGLDisplay dpy;
static PFNEGLCREATEIMAGEKHRPROC create_image;
static PFNEGLDESTROYIMAGEKHRPROC destroy_image;
static PFNGLEGLIMAGETARGETTEXTURE2DOESPROC image_texture;

static void image_reader(void)
{
    PFNEGLGETPLATFORMDISPLAYEXTPROC platform = (void *)eglGetProcAddress("eglGetPlatformDisplayEXT");
    assert(platform);
    dpy = platform(EGL_PLATFORM_SURFACELESS_MESA, EGL_DEFAULT_DISPLAY, NULL);
    assert(dpy != EGL_NO_DISPLAY && eglInitialize(dpy, NULL, NULL) && eglBindAPI(EGL_OPENGL_ES_API));
    const EGLint cfg[] = {EGL_SURFACE_TYPE, EGL_PBUFFER_BIT, EGL_RENDERABLE_TYPE, EGL_OPENGL_ES2_BIT, EGL_NONE};
    const EGLint ctx[] = {EGL_CONTEXT_CLIENT_VERSION, 2, EGL_NONE};
    const EGLint pbuf[] = {EGL_WIDTH, 1, EGL_HEIGHT, 1, EGL_NONE};
    EGLConfig conf;
    EGLint n;
    assert(eglChooseConfig(dpy, cfg, &conf, 1, &n) && n);
    EGLContext context = eglCreateContext(dpy, conf, EGL_NO_CONTEXT, ctx);
    EGLSurface target = eglCreatePbufferSurface(dpy, conf, pbuf);
    assert(context != EGL_NO_CONTEXT && target != EGL_NO_SURFACE && eglMakeCurrent(dpy, target, target, context));
    create_image = (void *)eglGetProcAddress("eglCreateImageKHR");
    destroy_image = (void *)eglGetProcAddress("eglDestroyImageKHR");
    image_texture = (void *)eglGetProcAddress("glEGLImageTargetTexture2DOES");
    assert(create_image && destroy_image && image_texture);
}

static void cleanup(void) { if (current > 0) kill(current, SIGTERM); }
static unsigned color_at(int x, int y)
{
    unsigned char p[4];
    glReadPixels(x, y, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, p);
    return (unsigned)p[3]<<24 | (unsigned)p[0]<<16 | (unsigned)p[1]<<8 | p[2];
}
static void sync_capture(struct Test *t, const struct Image *image);
struct PickerFrame { int x, y, rows; bool shown; };
static struct PickerFrame picker_frame(const struct Image *image)
{
    int w = image->w-2*(image->w/24 < 16 ? image->w/24 : 16);
    int h = image->h-2*(image->h/24 < 16 ? image->h/24 : 16);
    if (w < 352 || h < 137) return (struct PickerFrame){0};
    if (w > 700) w = 700;
    int rows = (h-112)/25;
    if (rows > 10) rows = 10;
    int x = (image->w-w)/2, y = (image->h-112-rows*25)/2;
    bool shown = color_at(x, y) == 0xff516984 && color_at(x+16, y+37) == 0xff0e1827;
    return (struct PickerFrame){x, y, rows, shown};
}

static void parking_capture(struct Test *t, const struct Image *image)
{
    struct PickerFrame panel = picker_frame(image);
    int x = panel.x, y = panel.y, rows = panel.rows;
    t->hint = color_at(image->w-254, image->h-17) == 0xff223040;
    t->parked_panel = panel.shown;
    t->jobs_frame = t->parked_panel ||
                    color_at((image->w-312)/2+2, (image->h-132)/2+2) == 0xff182335;
    t->hidden_ink = (color_at(10, 9) & 0x00ffffff) == 0x00800080;
    t->job_rows = rows;
    t->job_first_x = x+18;
    t->job_first_y = y+80;
    t->job_selected = -1;
    t->job_current_ink = 0;
    if (!t->parked_panel) return;
    for (int i = 0; i < rows; ++i)
        if (color_at(x+17, y+80+i*25) == 0xff83b9ec) t->job_selected = i;
    uint8_t pixels[90*20*4];
    glReadPixels(x+26, y+41, 90, 20, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
    for (size_t i = 0; i < sizeof pixels; i += 4)
        t->job_current_ink += pixels[i+2] > 160 && (unsigned)pixels[i]+30 < pixels[i+2];
}
static bool read_frame(struct wl_resource *buf, bool highlight, struct Test *test)
{
    const struct Image *image = wl_resource_get_user_data(buf);
    unsigned char title[160*20*4];
    GLuint tex, fb;
    glGenTextures(1, &tex);
    glBindTexture(GL_TEXTURE_2D, tex);
    const EGLint attrs[] = {EGL_WIDTH, image->w, EGL_HEIGHT, image->h, EGL_LINUX_DRM_FOURCC_EXT, image->format,
        EGL_DMA_BUF_PLANE0_FD_EXT, image->fd, EGL_DMA_BUF_PLANE0_OFFSET_EXT, image->offset,
        EGL_DMA_BUF_PLANE0_PITCH_EXT, image->stride,
        EGL_DMA_BUF_PLANE0_MODIFIER_LO_EXT, image->lo, EGL_DMA_BUF_PLANE0_MODIFIER_HI_EXT, image->hi, EGL_NONE};
    EGLImageKHR egl_image = create_image(dpy, EGL_NO_CONTEXT, EGL_LINUX_DMA_BUF_EXT, NULL, attrs);
    assert(egl_image != EGL_NO_IMAGE_KHR);
    image_texture(GL_TEXTURE_2D, egl_image);
    glGenFramebuffers(1, &fb);
    glBindFramebuffer(GL_FRAMEBUFFER, fb);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, tex, 0);
    assert(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
    // Read the top edge of the wide lead and trail, away from ink/cursor.
    bool visible = highlight ? color_at(29, 9) == 0xff365c84 && color_at(39, 9) == 0xff365c84 &&
                              color_at(19, 9) != 0xff365c84 :
                              color_at(174, 124) == 0xff182335 && color_at(186, 192) == 0xff37608e &&
                              color_at(365, 192) == 0xff66343d;
    if (visible && !highlight) {
        glReadPixels(184, 130, 160, 20, GL_RGBA, GL_UNSIGNED_BYTE, title);
        int ink = 0;
        for (size_t i = 0; i < sizeof title; i += 4) ink += title[i] > 190 && title[i+1] > 190 && title[i+2] > 190;
        assert(ink > 60);
    }
    if (test && test->parking) parking_capture(test, image);
    if (test && test->history) {
        const int frame_y = image->h/2;
        const int margin = image->w/24 < 16 ? image->w/24 : 16;
        const int x = image->w-2*margin > 700 ? (image->w-700)/2 : margin;
        test->history_frame = color_at(x, frame_y) == 0xff516984;
        test->history_selected = false;
        test->history_query_ink = 0;
        int rows = (image->h-2*(image->h/24 < 16 ? image->h/24 : 16)-112)/25;
        if (rows > 10) rows = 10;
        const int y = (image->h-112-rows*25)/2;
        if (test->history_frame && rows > 0 && color_at(x+16, y+36) == 0xff0e1827) {
            for (int i = 0; i < rows; ++i) {
                if (color_at(x+19, y+76+i*25) == 0xff304e70) {
                    test->history_selected = true;
                    test->history_selection_y = i;
                }
            }
            unsigned char query[90*20*4];
            glReadPixels(x+26, y+41, 90, 20, GL_RGBA, GL_UNSIGNED_BYTE, query);
            for (size_t i = 0; i < sizeof query; i += 4) test->history_query_ink += query[i] > 190;
        }
    }
    if (test && test->sync) sync_capture(test, image);
    assert(glGetError() == GL_NO_ERROR);
    glDeleteFramebuffers(1, &fb);
    glDeleteTextures(1, &tex);
    assert(destroy_image(dpy, egl_image));
    return visible;
}
static uint32_t serial(struct Test *t) { return wl_display_next_serial(t->display); }
static struct Test peers[8];
static unsigned peer_count;
static void peer_gone(struct wl_listener *l, void *data)
{
    (void)data;
    struct Test *t = wl_container_of(l, t, peer_destroy);
    t->peer = NULL;
    t->surface = t->top = NULL;
}
static struct Test *for_peer(struct Test *root, struct wl_client *c)
{
    if (!root->parking) return root;
    for (unsigned i = 0; i < peer_count; ++i) if (peers[i].peer == c) return &peers[i];
    assert(peer_count < sizeof peers/sizeof *peers);
    struct Test *t = &peers[peer_count++];
    *t = (struct Test){.peer = c, .display = root->display, .parking = true, .hold_frame = root->hold_frame,
                       .width = 656, .height = 376};
    wl_client_get_credentials(c, &t->peer_pid, NULL, NULL);
    t->peer_destroy.notify = peer_gone;
    wl_client_add_destroy_listener(c, &t->peer_destroy);
    return t;
}
static void top_destroyed(struct wl_resource *r)
{
    struct Test *t = wl_resource_get_user_data(r);
    if (t->parking) { t->top = NULL; t->configured = 0; }
}
static void destroy(struct wl_client *c, struct wl_resource *r) { (void)c; wl_resource_destroy(r); }
static struct wl_resource *resource(struct wl_client *c, const struct wl_interface *iface,
                                    int version, uint32_t id, const void *impl, void *data)
{
    struct wl_resource *r = wl_resource_create(c, iface, version, id);
    assert(r);
    wl_resource_set_implementation(r, impl, data, NULL);
    return r;
}
static void attach(struct wl_client *c, struct wl_resource *r, struct wl_resource *buf, int32_t x, int32_t y)
{ (void)c; (void)x; (void)y; ((struct Test *)wl_resource_get_user_data(r))->buffer = buf; }
static void damage(struct wl_client *c, struct wl_resource *r, int32_t x, int32_t y, int32_t w, int32_t h)
{ (void)c; (void)r; (void)x; (void)y; (void)w; (void)h; }
static void frame(struct wl_client *c, struct wl_resource *r, uint32_t id)
{
    struct Test *t = wl_resource_get_user_data(r);
    assert(!t->frame);
    t->frame = resource(c, &wl_callback_interface, 1, id, NULL, NULL);
}
static void commit(struct wl_client *c, struct wl_resource *r)
{
    (void)c;
    struct Test *t = wl_resource_get_user_data(r);
    if (!t->configured) {
        struct wl_array states;
        wl_array_init(&states);
        xdg_toplevel_send_configure(t->top, t->width ? t->width : 656, t->height ? t->height : 376, &states);
        xdg_surface_send_configure(t->xdg, serial(t));
        t->configured = 1;
    }
    if (t->buffer) {
        if (t->gui) { ++t->commits; wl_buffer_send_release(t->buffer); t->buffer = NULL; return; }
        assert(t->frame);
        if (t->inspect || t->parking || t->history || t->sync) t->painted = read_frame(t->buffer, false, t);
        if (t->clipboard) t->highlighted = read_frame(t->buffer, true, NULL);
        ++t->commits;
        if (!t->hold_frame) {
            wl_callback_send_done(t->frame, t->commits);
            wl_resource_destroy(t->frame);
            t->frame = NULL;
        }
        wl_buffer_send_release(t->buffer);
        t->buffer = NULL;
    }
}
static const struct wl_surface_interface surface = {
    .destroy = destroy, .attach = attach, .damage_buffer = damage, .damage = damage, .frame = frame, .commit = commit
};
static void create_surface(struct wl_client *c, struct wl_resource *r, uint32_t id)
{
    struct Test *t = wl_resource_get_user_data(r);
    t->surface = resource(c, &wl_surface_interface, 4, id, &surface, t);
}
static const struct wl_compositor_interface compositor = {.create_surface = create_surface};
static void bind_compositor(struct wl_client *c, void *data, uint32_t v, uint32_t id)
{ resource(c, &wl_compositor_interface, v, id, &compositor, for_peer(data, c)); }
static void title(struct wl_client *c, struct wl_resource *r, const char *s)
{
    (void)c;
    struct Test *t = wl_resource_get_user_data(r);
    assert(strlen(s) <= TITLE_LIMIT);
    strcpy(t->title, s);
    ++t->titles;
}
static void app_id(struct wl_client *c, struct wl_resource *r, const char *s)
{
    (void)c;
    struct Test *t = wl_resource_get_user_data(r);
    if (t->parking && !strcmp(s, "striker.acceptance.gui")) t->gui = true;
}
static void min_size(struct wl_client *c, struct wl_resource *r, int32_t w, int32_t h)
{
    (void)c;
    struct Test *t = wl_resource_get_user_data(r);
    t->min_width = w;
    t->min_height = h;
}
static void size(struct wl_client *c, struct wl_resource *r, int32_t w, int32_t h)
{ (void)c; (void)r; (void)w; (void)h; }
static void geometry(struct wl_client *c, struct wl_resource *r, int32_t x, int32_t y, int32_t w, int32_t h)
{ (void)c; (void)r; (void)x; (void)y; assert(w > 0 && h > 0); }
static void ack(struct wl_client *c, struct wl_resource *r, uint32_t s) { (void)c; (void)r; (void)s; }
static const struct xdg_toplevel_interface top = {
    .destroy = destroy, .set_title = title, .set_app_id = app_id, .set_min_size = min_size, .set_max_size = size
};
static void toplevel(struct wl_client *c, struct wl_resource *r, uint32_t id)
{
    struct Test *t = wl_resource_get_user_data(r);
    t->top = resource(c, &xdg_toplevel_interface, 1, id, &top, t);
    wl_resource_set_destructor(t->top, top_destroyed);
}
static const struct xdg_surface_interface xdg = {
    .destroy = destroy, .get_toplevel = toplevel, .ack_configure = ack, .set_window_geometry = geometry,
};
static void xdg_surface(struct wl_client *c, struct wl_resource *r, uint32_t id, struct wl_resource *s)
{
    struct Test *t = wl_resource_get_user_data(r);
    assert(s == t->surface);
    t->xdg = resource(c, &xdg_surface_interface, 1, id, &xdg, t);
}
static const struct xdg_wm_base_interface wm = {.destroy = destroy, .get_xdg_surface = xdg_surface};
static void bind_wm(struct wl_client *c, void *data, uint32_t v, uint32_t id)
{ resource(c, &xdg_wm_base_interface, v, id, &wm, for_peer(data, c)); }

static const struct zxdg_toplevel_decoration_v1_interface decoration = {.destroy = destroy};
static void get_decoration(struct wl_client *c, struct wl_resource *r, uint32_t id, struct wl_resource *top)
{
    struct Test *t = wl_resource_get_user_data(r);
    assert(top == t->top);
    struct wl_resource *d = resource(c, &zxdg_toplevel_decoration_v1_interface, 1, id, &decoration, t);
    zxdg_toplevel_decoration_v1_send_configure(d, ZXDG_TOPLEVEL_DECORATION_V1_MODE_SERVER_SIDE);
    ++t->decorations;
}
static const struct zxdg_decoration_manager_v1_interface decoration_manager = {
    .destroy = destroy, .get_toplevel_decoration = get_decoration,
};
static void bind_decoration(struct wl_client *c, void *data, uint32_t v, uint32_t id)
{ resource(c, &zxdg_decoration_manager_v1_interface, v, id, &decoration_manager, for_peer(data, c)); }

static const struct wl_buffer_interface buffer = {.destroy = destroy};
static void free_image(struct wl_resource *r)
{
    struct Image *image = wl_resource_get_user_data(r);
    if (image->fd >= 0) close(image->fd);
    free(image);
}
static void add_plane(struct wl_client *c, struct wl_resource *r, int32_t fd, uint32_t plane, uint32_t off,
                      uint32_t stride, uint32_t hi, uint32_t lo)
{
    (void)c;
    struct Image *image = wl_resource_get_user_data(r);
    assert(!plane && stride > 0 && fcntl(fd, F_GETFD) >= 0 && image->fd < 0);
    *image = (struct Image){.fd = fd, .stride = stride, .offset = off, .hi = hi, .lo = lo};
}
static void create_buffer(struct wl_client *c, struct wl_resource *r, int32_t w, int32_t h, uint32_t f, uint32_t flags)
{
    struct Image *image = wl_resource_get_user_data(r);
    assert(w > 0 && h > 0 && image->stride/4 >= (uint32_t)w && !flags);
    struct Image *copy = malloc(sizeof *copy);
    assert(copy);
    *copy = *image;
    copy->format = f;
    copy->w = w; copy->h = h;
    image->fd = -1;
    struct wl_resource *buf = resource(c, &wl_buffer_interface, 1, 0, &buffer, copy);
    wl_resource_set_destructor(buf, free_image);
    zwp_linux_buffer_params_v1_send_created(r, buf);
}
static const struct zwp_linux_buffer_params_v1_interface params = {
    .destroy = destroy, .add = add_plane, .create = create_buffer
};
static void create_params(struct wl_client *c, struct wl_resource *r, uint32_t id)
{
    (void)r;
    struct Image *image = malloc(sizeof *image);
    assert(image);
    image->fd = -1;
    struct wl_resource *p = resource(c, &zwp_linux_buffer_params_v1_interface, 3, id, &params, image);
    wl_resource_set_destructor(p, free_image);
}
static const struct zwp_linux_dmabuf_v1_interface dmabuf = {.destroy = destroy, .create_params = create_params};
static void bind_dmabuf(struct wl_client *c, void *data, uint32_t v, uint32_t id)
{ resource(c, &zwp_linux_dmabuf_v1_interface, v, id, &dmabuf, data); }

static const struct wl_keyboard_interface keyboard = {.release = destroy};
static const struct wl_pointer_interface pointer = {.release = destroy};
static void get_keyboard(struct wl_client *c, struct wl_resource *r, uint32_t id)
{
    struct Test *t = wl_resource_get_user_data(r);
    t->keyboard = resource(c, &wl_keyboard_interface, 5, id, &keyboard, t);
    struct xkb_context *ctx = xkb_context_new(XKB_CONTEXT_NO_ENVIRONMENT_NAMES);
    struct xkb_rule_names names = {.rules = "evdev", .model = "pc105", .layout = "us", .variant = "", .options = ""};
    struct xkb_keymap *map = xkb_keymap_new_from_names(ctx, &names, XKB_KEYMAP_COMPILE_NO_FLAGS);
    assert(map);
    t->shift_mask = 1u << xkb_keymap_mod_get_index(map, XKB_MOD_NAME_SHIFT);
    t->ctrl_mask = 1u << xkb_keymap_mod_get_index(map, XKB_MOD_NAME_CTRL);
    char *keymap = xkb_keymap_get_as_string(map, XKB_KEYMAP_FORMAT_TEXT_V1);
    int fd = memfd_create("close-guard-keymap", MFD_CLOEXEC);
    size_t n = strlen(keymap)+1;
    assert(fd >= 0 && write(fd, keymap, n) == (ssize_t)n);
    wl_keyboard_send_keymap(t->keyboard, WL_KEYBOARD_KEYMAP_FORMAT_XKB_V1, fd, n);
    wl_keyboard_send_repeat_info(t->keyboard, 60, 30);
    close(fd);
    free(keymap);
    xkb_keymap_unref(map);
    xkb_context_unref(ctx);
}
static void get_pointer(struct wl_client *c, struct wl_resource *r, uint32_t id)
{
    struct Test *t = wl_resource_get_user_data(r);
    t->pointer = resource(c, &wl_pointer_interface, 5, id, &pointer, t);
}
static const struct wl_seat_interface seat = {.get_keyboard = get_keyboard, .get_pointer = get_pointer};
static void bind_seat(struct wl_client *c, void *data, uint32_t v, uint32_t id)
{
    struct wl_resource *r = resource(c, &wl_seat_interface, v, id, &seat, for_peer(data, c));
    wl_seat_send_capabilities(r, WL_SEAT_CAPABILITY_KEYBOARD | WL_SEAT_CAPABILITY_POINTER);
}
static void focus(struct Test *t)
{
    struct wl_array keys;
    wl_array_init(&keys);
    assert(t->keyboard && t->pointer);
    wl_keyboard_send_enter(t->keyboard, serial(t), t->surface, &keys);
    wl_pointer_send_enter(t->pointer, serial(t), t->surface, 0, 0);
    wl_pointer_send_frame(t->pointer);
}
static void key_mods(struct Test *t, unsigned code, unsigned mods, bool release)
{
    wl_keyboard_send_modifiers(t->keyboard, serial(t), mods, 0, 0, 0);
    t->copy_serial = serial(t);
    wl_keyboard_send_key(t->keyboard, t->copy_serial, 0, code, WL_KEYBOARD_KEY_STATE_PRESSED);
    if (release) wl_keyboard_send_key(t->keyboard, serial(t), 0, code, WL_KEYBOARD_KEY_STATE_RELEASED);
    wl_keyboard_send_modifiers(t->keyboard, serial(t), 0, 0, 0, 0);
}
static void key(struct Test *t, unsigned code, bool shift, bool release)
{ key_mods(t, code, shift ? t->shift_mask : 0, release); }
static void move(struct Test *t, int x, int y)
{
    wl_pointer_send_motion(t->pointer, t->time, wl_fixed_from_int(x), wl_fixed_from_int(y));
    wl_pointer_send_frame(t->pointer);
}
static void click_btn(struct Test *t, int x, int y, unsigned button, int pressed)
{
    move(t, x, y);
    t->copy_serial = serial(t);
    wl_pointer_send_button(t->pointer, t->copy_serial, t->time, button,
                           pressed ? WL_POINTER_BUTTON_STATE_PRESSED : WL_POINTER_BUTTON_STATE_RELEASED);
    wl_pointer_send_frame(t->pointer);
}

static void click(struct Test *t, int x, int y, int pressed)
{ click_btn(t, x, y, BTN_LEFT, pressed); }

// A minimal compositor-side clipboard recipient. It never contacts a real
// clipboard and checks that ownership was authorized by the triggering event.
static void clip_offer(struct wl_client *c, struct wl_resource *r, const char *type)
{
    (void)c;
    unsigned *mimes = wl_resource_get_user_data(r);
    if (!strcmp(type, "text/plain;charset=utf-8")) *mimes |= 1;
    if (!strcmp(type, "text/plain")) *mimes |= 2;
}
static const struct wl_data_source_interface source_impl = {.offer = clip_offer, .destroy = destroy};
static void free_source(struct wl_resource *r) { free(wl_resource_get_user_data(r)); }
static void make_source(struct wl_client *c, struct wl_resource *r, uint32_t id)
{
    (void)r;
    struct wl_resource *s = wl_resource_create(c, &wl_data_source_interface, 2, id);
    unsigned *mimes = calloc(1, sizeof *mimes);
    assert(s && mimes);
    wl_resource_set_implementation(s, &source_impl, mimes, free_source);
}
static void set_selection(struct wl_client *c, struct wl_resource *r, struct wl_resource *s, uint32_t serial)
{
    (void)c;
    struct Test *t = wl_resource_get_user_data(r);
    assert(serial && serial == t->copy_serial && s);
    t->mimes = *(unsigned *)wl_resource_get_user_data(s);
    assert(t->mimes == 3);
    if (t->source) wl_data_source_send_cancelled(t->source);
    t->source = s;
    ++t->copies;
}
static const struct wl_data_device_interface clip_device = {.set_selection = set_selection, .release = destroy};
static void get_device(struct wl_client *c, struct wl_resource *r, uint32_t id, struct wl_resource *seat_res)
{
    (void)seat_res;
    struct Test *t = wl_resource_get_user_data(r);
    t->device = resource(c, &wl_data_device_interface, 2, id, &clip_device, t);
}
static const struct wl_data_device_manager_interface clip_manager = {.create_data_source = make_source, .get_data_device = get_device};
static void bind_clipboard(struct wl_client *c, void *data, uint32_t v, uint32_t id)
{ resource(c, &wl_data_device_manager_interface, v, id, &clip_manager, for_peer(data, c)); }

static void paste_receive(struct wl_client *c, struct wl_resource *r, const char *mime, int fd)
{
    (void)c;
    struct Test *t = wl_resource_get_user_data(r);
    assert(t->paste_mime && !strcmp(mime, t->paste_mime) && t->paste_writer < 0);
    assert(fcntl(fd, F_SETFL, O_NONBLOCK) == 0);
    ++t->paste_requests;
    t->paste_writer = fd;
}
static const struct wl_data_offer_interface paste_offer = {.receive = paste_receive, .destroy = destroy};

static void offer_selection(struct Test *t, const char *const *mimes, const char *expected)
{
    assert(t->device && t->paste_writer < 0);
    t->paste_mime = expected;
    if (!mimes) { wl_data_device_send_selection(t->device, NULL); return; }
    struct wl_resource *offer = resource(wl_resource_get_client(t->device), &wl_data_offer_interface,
                                         2, 0, &paste_offer, t);
    wl_data_device_send_data_offer(t->device, offer);
    for (; *mimes; ++mimes) wl_data_offer_send_offer(offer, *mimes);
    wl_data_device_send_selection(t->device, offer);
}

/* The helper runs on the real slave. Files coordinate readiness, fresh output
 * and exit without using anything about an unrelated process or the user's PTY. */
static bool exists(const char *name) { return access(name, F_OK) == 0; }
static void marker(const char *name) { FILE *f = fopen(name, "w"); assert(f && fclose(f) == 0); }
static int child(bool job, bool detach)
{
    assert(tcgetpgrp(0) == getpgrp());
    if (job) assert(getpgrp() != getppid());
    struct termios mode;
    assert(tcgetattr(0, &mode) == 0);
    cfmakeraw(&mode);
    assert(tcsetattr(0, TCSANOW, &mode) == 0);
    puts("ready"); fflush(stdout);
    if (detach) {
        assert(signal(SIGHUP, SIG_IGN) != SIG_ERR && ioctl(0, TIOCNOTTY) == 0);
        close(0); close(1); close(2);
        marker("ready");
        for (int i = 0; i < 400 && !exists("exit-child"); ++i) usleep(20000);
        return 7;
    }
    marker("ready");
    for (int i = 0; i < 400 && !exists("exit-child"); ++i) {
        if (unlink("output") == 0) { puts("output while pending"); fflush(stdout); }
        struct pollfd p = {0, POLLIN, 0};
        if (poll(&p, 1, 20) > 0) {
            char byte;
            if (read(0, &byte, 1) != 1) return 9;
            marker(byte == 'x' ? "resumed" : "leaked");
        }
    }
    if (exists("exit-child")) marker("history-job-exited");
    return 7;
}
static int selection_child(void)
{
    struct termios mode;
    assert(tcgetattr(0, &mode) == 0);
    cfmakeraw(&mode);
    assert(tcsetattr(0, TCSANOW, &mode) == 0);
    printf("\033[?25lAé中\033[8mSECRET\033[0m!\r\nrow two\r\n");
    for (int i = 0; i < 500; ++i) printf("%060d\r\n", i);
    printf("\033[H\033[2KAé中\033[8mSECRET\033[0m!\033[2;1H\033[2Krow two");
    assert(fflush(stdout) == 0);
    marker("ready");
    for (int i = 0; i < 400 && !exists("exit-child"); ++i) {
        if (unlink("output") == 0) { fputs("\033[H\033[2Koverwritten", stdout); fflush(stdout); }
        if (unlink("mouse-on") == 0) {
            fputs("\033[?1000h\033[?1006h\033[H\033[2Kmouse-on", stdout);
            assert(fflush(stdout) == 0);
            const char expected[] = "\033[<2;3;2M\033[<2;3;2m";
            for (size_t j = 0; j < sizeof expected-1; ++j) {
                char byte;
                assert(read(0, &byte, 1) == 1 && byte == expected[j]);
            }
            marker("mouse-clicked");
        }
        struct pollfd p = {0, POLLIN, 0};
        if (poll(&p, 1, 20) > 0) {
            char byte;
            assert(read(0, &byte, 1) == 1);
            marker(byte == 3 ? "resumed" : "leaked");
        }
    }
    return 7;
}

static int paste_child(void)
{
    struct termios mode;
    assert(tcgetattr(0, &mode) == 0);
    cfmakeraw(&mode);
    assert(tcsetattr(0, TCSANOW, &mode) == 0);
    int fd = open("paste-input", O_CREAT | O_WRONLY | O_TRUNC | O_CLOEXEC, 0600);
    assert(fd >= 0);
    assert(signal(SIGTTOU, SIG_IGN) != SIG_ERR);
    pid_t job = -1;
    assert(write(1, "paste-ready", 11) == 11);
    marker("ready");
    for (int i = 0; i < 800 && !exists("exit-child"); ++i) {
        const char *update = NULL;
        if (unlink("paste-on") == 0) update = "\033[?2004h\r\nbrackets on";
        if (unlink("paste-off") == 0) update = "\033[?2004l\r\nbrackets off";
        if (unlink("paste-toggle") == 0) update = "\033[?2004l\033[?2004h\r\nbrackets reset";
        if (unlink("paste-canonical") == 0) {
            struct termios canonical = mode;
            canonical.c_iflag |= ICRNL;
            canonical.c_lflag |= ICANON;
            assert(tcsetattr(0, TCSANOW, &canonical) == 0);
            update = "\r\ncanonical input";
        }
        if (unlink("paste-raw") == 0) {
            assert(tcsetattr(0, TCSANOW, &mode) == 0);
            update = "\r\nraw input";
        }
        if (unlink("output") == 0) update = "\r\noutput during clipboard read";
        if (unlink("paste-job") == 0) {
            pid_t parent = getpid();
            assert(job < 0 && (job = fork()) >= 0);
            if (job == 0) {
                assert(prctl(PR_SET_PDEATHSIG, SIGKILL) == 0);
                if (getppid() != parent) _exit(0);
                for (;;) pause();
            }
            assert(setpgid(job, job) == 0 && tcsetpgrp(0, job) == 0);
            update = "\r\nforeground job changed";
        }
        if (unlink("paste-job-done") == 0) {
            assert(job > 0 && tcsetpgrp(0, getpgrp()) == 0 && kill(job, SIGTERM) == 0);
            assert(waitpid(job, NULL, 0) == job);
            job = -1;
            update = "\r\nforeground restored";
        }
        if (update) assert(write(1, update, strlen(update)) == (ssize_t)strlen(update));
        if (job > 0) { usleep(20000); continue; }
        struct pollfd p = {0, POLLIN, 0};
        if (poll(&p, 1, 20) > 0) {
            char bytes[4096];
            ssize_t n = read(0, bytes, sizeof bytes);
            assert(n > 0 && write(fd, bytes, (size_t)n) == n);
        }
    }
    assert(job < 0 && close(fd) == 0);
    return 7;
}

static void tick(struct Test *t)
{
    wl_display_flush_clients(t->display);
    assert(wl_event_loop_dispatch(wl_display_get_event_loop(t->display), t->sync ? 5 : 15) >= 0);
    if (t->process > 0 && waitpid(t->process, &t->status, WNOHANG) == t->process) t->process = current = 0;
}
static void frame_after(struct Test *t, unsigned n)
{
    for (int i = 0; i < 150 && t->process && t->commits <= n; ++i) tick(t);
    assert(t->process && t->commits > n);
}
static void exit_as(struct Test *t, int status)
{
    for (int i = 0; i < 150 && t->process; ++i) tick(t);
    assert(!t->process && WIFEXITED(t->status) && WEXITSTATUS(t->status) == status);
}
static void stayed(struct Test *t)
{
    for (int i = 0; i < 12 && t->process; ++i) tick(t);
    assert(t->process && !exists("leaked"));
}
static void start(struct Test *t, char *const argv[], const char *prompt, bool ready)
{
    const char *files[] = {"ready", "exit-child", "output", "resumed", "leaked"};
    for (size_t i = 0; i < sizeof files/sizeof *files; ++i) unlink(files[i]);
    if (prompt) assert(setenv("PROMPT_COMMAND", prompt, 1) == 0);
    else unsetenv("PROMPT_COMMAND");
    t->display = wl_display_create();
    assert(t->display && wl_display_add_socket(t->display, "striker-close") == 0);
    assert(wl_global_create(t->display, &wl_compositor_interface, 4, t, bind_compositor));
    assert(wl_global_create(t->display, &xdg_wm_base_interface, 1, t, bind_wm));
    assert(wl_global_create(t->display, &wl_seat_interface, 5, t, bind_seat));
    if (t->clipboard) assert(wl_global_create(t->display, &wl_data_device_manager_interface, 2, t, bind_clipboard));
    assert(wl_global_create(t->display, &zwp_linux_dmabuf_v1_interface, 3, t, bind_dmabuf));
    current = t->process = fork();
    assert(current >= 0);
    if (!current) {
        if (t->fontconfig) assert(setenv("FONTCONFIG_FILE", t->fontconfig, 1) == 0);
        execv(argv[0], argv); _exit(127);
    }
    frame_after(t, 0);
    for (int i = 0; ready && i < 150 && t->process && !exists("ready"); ++i) tick(t);
    assert(t->process && (!ready || exists("ready")));
    focus(t);
}
static void guard(struct Test *t)
{
    unsigned n = t->commits;
    xdg_toplevel_send_close(t->top);
    frame_after(t, n);
    if (t->inspect) {
        for (int i = 0; i < 150 && t->process && !t->painted; ++i) tick(t);
        assert(t->painted);
    }
}
static void finish(struct Test *t, int status)
{
    exit_as(t, status);
    assert(!exists("leaked"));
    wl_display_destroy_clients(t->display);
    wl_display_destroy(t->display);
}

static void await_copies(struct Test *t, unsigned n)
{
    for (int i = 0; i < 150 && t->process && t->copies < n; ++i) tick(t);
    assert(t->process && t->copies == n);
}

static int receive(struct Test *t)
{
    int pipefd[2];
    assert(t->source && pipe2(pipefd, O_NONBLOCK | O_CLOEXEC) == 0);
    assert(fcntl(pipefd[0], F_SETPIPE_SZ, 4096) >= 4096);
    wl_data_source_send_send(t->source, "text/plain;charset=utf-8", pipefd[1]);
    close(pipefd[1]);
    return pipefd[0];
}

static size_t read_clip(struct Test *t, int fd, char *out, size_t cap)
{
    size_t used = 0;
    for (int i = 0; i < 150 && t->process; ++i) {
        assert(used < cap);
        ssize_t n = read(fd, out+used, cap-used);
        if (!n) { close(fd); return used; }
        if (n > 0) used += (size_t)n;
        else assert(errno == EAGAIN || errno == EINTR);
        tick(t);
    }
    abort();
}

static void assert_clip(struct Test *t, const char *expected)
{
    char bytes[128] = {0};
    size_t n = read_clip(t, receive(t), bytes, sizeof bytes);
    assert(n == strlen(expected) && !memcmp(bytes, expected, n));
}

static void test_clipboard(char *client, char *self, const char *fontconfig, int enabled)
{
    FILE *config = fopen("selection.toml", "w");
    assert(config);
    if (enabled >= 0) assert(fprintf(config, "[selection]\ncopy_on_select = %s\n", enabled ? "true" : "false") > 0);
    assert(fclose(config) == 0);
    char *argv[] = {client, "--config-file", "selection.toml", "-e", self, "selection-child", NULL};
    struct Test t = {.clipboard = true, .fontconfig = fontconfig};
    start(&t, argv, NULL, true);
    stayed(&t); // drain the complete initial fixture before selecting
    click(&t, 69, 29, 1); // row two, last glyph
    unsigned frame = t.commits;
    move(&t, 39, 9); // continuation of 中, reverse multiline drag
    frame_after(&t, frame);
    assert(t.highlighted && !t.copies);
    click(&t, 39, 9, 0);
    if (enabled == 1) await_copies(&t, 1);
    else {
        stayed(&t);
        assert(!t.copies);
        key_mods(&t, KEY_C, t.shift_mask | t.ctrl_mask, true);
        await_copies(&t, 1);
    }
    const char *text = "中      !\nrow two";
    assert_clip(&t, text);
    key_mods(&t, KEY_C, t.ctrl_mask, true);
    for (int i = 0; i < 150 && !exists("resumed"); ++i) tick(&t);
    assert(t.copies == 1 && exists("resumed") && !exists("leaked"));
    int gone = receive(&t);
    close(gone); // A cancelled recipient must not crash Striker with SIGPIPE.
    frame = t.commits;
    marker("output");
    frame_after(&t, frame);
    assert(!t.highlighted);
    key_mods(&t, KEY_C, t.ctrl_mask | t.shift_mask, true);
    stayed(&t);
    assert(t.copies == 1);
    assert_clip(&t, text); // Immutable ownership survives output + clear.

    if (enabled == 1) {
        // Start a large copy from history and deliberately don't drain its
        // 4 KiB pipe. A second copy and Ctrl+C must still reach their targets.
        key(&t, KEY_PAGEUP, true, true);
        frame = t.commits;
        for (int i = 0; i < 5; ++i) key(&t, KEY_PAGEUP, true, true);
        frame_after(&t, frame);
        t.time += 500;
        click(&t, 9, 9, 1);
        frame = t.commits;
        for (int i = 0; i < 5; ++i) key(&t, KEY_PAGEDOWN, true, true);
        frame_after(&t, frame);
        click(&t, 640, 359, 0);
        await_copies(&t, 2);
        int slow = receive(&t);
        stayed(&t); // ensure the old transfer is in progress before replacement
        t.time += 500;
        click(&t, 9, 29, 1);
        click(&t, 39, 29, 0);
        await_copies(&t, 3);
        assert(unlink("resumed") == 0);
        key_mods(&t, KEY_C, t.ctrl_mask, true);
        for (int i = 0; i < 150 && !exists("resumed"); ++i) tick(&t);
        assert(exists("resumed"));
        char *bytes = malloc(32768);
        assert(bytes);
        size_t n = read_clip(&t, slow, bytes, 32768);
        // Two text rows precede the 500 numbered rows; the selected range
        // here runs exactly from numbered row 375 through row 482.
        assert(n == 108*61-1);
        for (int i = 0; i < 108; ++i) {
            char line[61];
            assert(snprintf(line, sizeof line, "%060d", i+375) == 60);
            assert(!memcmp(bytes+i*61, line, 60));
            if (i < 107) assert(bytes[i*61+60] == '\n');
        }
        free(bytes);
    }
    if (enabled == 1) {
        frame = t.commits;
        marker("mouse-on");
        frame_after(&t, frame);
        // Return to the app's screen without sending ordinary PTY input.
        for (int i = 0; i < 6; ++i) key(&t, KEY_PAGEDOWN, true, true);
        stayed(&t);
        click_btn(&t, 29, 29, BTN_RIGHT, 1);
        click_btn(&t, 29, 29, BTN_RIGHT, 0);
        for (int i = 0; i < 150 && !exists("mouse-clicked"); ++i) tick(&t);
        assert(t.process && exists("mouse-clicked"));
        assert(unlink("resumed") == 0);
        guard(&t);
        key_mods(&t, KEY_C, t.ctrl_mask | t.shift_mask, true);
        key_mods(&t, KEY_C, t.ctrl_mask, true);
        click_btn(&t, 410, 204, BTN_RIGHT, 1);
        click_btn(&t, 410, 204, BTN_RIGHT, 0);
        stayed(&t);
        assert(t.copies == 3 && !exists("resumed"));
        frame = t.commits;
        click_btn(&t, 400, 160, BTN_MIDDLE, 1);
        key(&t, KEY_ENTER, false, true);
        frame_after(&t, frame);
        click_btn(&t, 400, 160, BTN_MIDDLE, 0); // never release an app button that wasn't pressed there
        stayed(&t);
        assert(!exists("resumed"));
    }

    if (enabled != 1) assert(unlink("resumed") == 0);
    frame = t.commits;
    unsigned copies = t.copies;
    key_mods(&t, KEY_F, t.ctrl_mask | t.shift_mask, true);
    key(&t, KEY_R, false, true);
    frame_after(&t, frame);
    t.time += 500;
    click(&t, 9, 29, 1);
    click(&t, 69, 29, 0);
    if (enabled == 1) {
        await_copies(&t, ++copies);
        assert_clip(&t, "row two");
    } else {
        stayed(&t);
        assert(t.copies == copies);
    }
    key_mods(&t, KEY_C, t.ctrl_mask | t.shift_mask, true);
    await_copies(&t, ++copies);
    assert_clip(&t, "row two");
    key_mods(&t, KEY_C, t.ctrl_mask, true);
    stayed(&t);
    assert(!exists("resumed"));
    key(&t, KEY_ESC, false, true);
    marker("exit-child");
    finish(&t, 7);
}

static void paste_chord(struct Test *t, bool release)
{ key_mods(t, KEY_V, t->shift_mask | t->ctrl_mask, release); }

static void await_paste(struct Test *t)
{
    unsigned n = t->paste_requests;
    paste_chord(t, true);
    for (int i = 0; i < 150 && t->process && t->paste_writer < 0; ++i) tick(t);
    assert(t->process && t->paste_requests == n+1 && t->paste_writer >= 0);
}

static void fill_paste(struct Test *t, const char *data, size_t len)
{
    while (len) {
        ssize_t n = write(t->paste_writer, data, len);
        if (n > 0) { data += n; len -= (size_t)n; }
        else if (n < 0 && errno == EAGAIN) tick(t);
        else abort();
    }
}

static void close_paste(struct Test *t)
{
    assert(close(t->paste_writer) == 0);
    t->paste_writer = -1;
}

static void captured(struct Test *t, const char *expected)
{
    size_t len = strlen(expected);
    char bytes[256];
    assert(len < sizeof bytes);
    int fd = open("paste-input", O_RDONLY | O_CLOEXEC);
    assert(fd >= 0);
    ssize_t n = 0;
    for (int i = 0; i < 120 && t->process; ++i) {
        n = pread(fd, bytes, sizeof bytes, t->captured);
        if (n >= (ssize_t)len) break;
        tick(t);
    }
    if (n != (ssize_t)len || memcmp(bytes, expected, len)) {
        fprintf(stderr, "paste at %jd: expected %zu bytes, got %zd:", (intmax_t)t->captured, len, n);
        for (ssize_t i = 0; i < n; ++i) fprintf(stderr, " %02x", (unsigned char)bytes[i]);
        fputc('\n', stderr);
        abort();
    }
    assert(close(fd) == 0);
    t->captured += (off_t)len;
}

static void paste_case(struct Test *t, const char *data, size_t n, const char *expected)
{
    await_paste(t);
    fill_paste(t, data, n);
    close_paste(t);
    if (*expected) captured(t, expected);
    stayed(t);
    captured(t, ""); // No wrapper-only, trailing Enter, leaked key or other bytes.
}

static void require_cancelled(struct Test *t)
{
    struct pollfd p = {t->paste_writer, POLLOUT, 0};
    for (int i = 0; i < 450 && t->process; ++i) {
        assert(poll(&p, 1, 0) >= 0);
        if (p.revents & POLLERR) { close_paste(t); return; }
        tick(t);
    }
    abort();
}

static void test_paste(char *client, char *self, const char *fontconfig)
{
    char *argv[] = {client, "-e", self, "paste-child", NULL};
    // Exercise the existing cancellation contract when Jobs is unsupported.
    // The Jobs-enabled guard preserves its in-flight paste in test-parking.
    FILE *no_jobs = fopen("striker-jobs", "w");
    assert(no_jobs && fclose(no_jobs) == 0);
    struct Test t = {.clipboard = true, .fontconfig = fontconfig, .paste_writer = -1};
    start(&t, argv, NULL, true);
    const char *plain[] = {"text/plain", NULL};
    const char *utf8[] = {"text/html", "text/plain", "UTF8_STRING", "text/plain;charset=utf-8", NULL};
    const char *binary[] = {"text/html", "application/octet-stream", NULL};
    const char *legacy_utf8[] = {"UTF8_STRING", NULL};
    const char text[] = "  A\r\n中\rB\nC\tD \n\r\n";
    offer_selection(&t, plain, plain[0]);
    paste_case(&t, text, sizeof text-1, "  A 中 B C\tD ");
    paste_case(&t, "\r\n\r", 3, "");
    paste_case(&t, "foo\004bar", 7, "");
    unsigned frame = t.commits;
    marker("paste-canonical");
    frame_after(&t, frame);
    offer_selection(&t, legacy_utf8, legacy_utf8[0]);
    paste_case(&t, text, sizeof text-1, ""); // No canonical read before a real Enter.
    key(&t, KEY_ENTER, false, true);
    captured(&t, "  A 中 B C\tD \n");
    frame = t.commits;
    marker("paste-raw");
    frame_after(&t, frame);
    offer_selection(&t, binary, NULL);
    paste_chord(&t, true);
    stayed(&t);
    captured(&t, "");
    offer_selection(&t, NULL, NULL);
    paste_chord(&t, true);
    stayed(&t);
    captured(&t, "");

    frame = t.commits;
    marker("paste-on");
    frame_after(&t, frame);
    offer_selection(&t, utf8, utf8[3]);
    paste_case(&t, text, sizeof text-1, "\033[200~  A\r\n中\rB\nC\tD \n\r\n\033[201~");
    const char inject[] = "foo\033[201~\rbar";
    const char csi[] = "foo\xc2\x9b" "201~\nbar";
    const char csi_suffix[] = "foo\xc4\x9b" "201~\nbar";
    const char nul[] = "foo\0bar";
    paste_case(&t, inject, sizeof inject-1, "");
    paste_case(&t, csi, sizeof csi-1, "");
    paste_case(&t, csi_suffix, sizeof csi_suffix-1, "");
    paste_case(&t, nul, sizeof nul-1, "");
    paste_case(&t, "\xc0\x8d", 2, "");
    paste_case(&t, "truncated\xe4\xb8", 11, "");
    paste_case(&t, "", 0, "");

    await_paste(&t);
    fill_paste(&t, "slow\r", 5);
    frame = t.commits;
    marker("output");
    key(&t, KEY_X, false, true);
    frame_after(&t, frame);
    captured(&t, "x"); // Key and fresh PTY output, before the writer even closes.
    fill_paste(&t, "\noffer", 6);
    close_paste(&t);
    captured(&t, "\033[200~slow\r\noffer\033[201~");

    await_paste(&t);
    fill_paste(&t, "cancelled", 9);
    key_mods(&t, KEY_C, t.ctrl_mask, true);
    captured(&t, "\003");
    require_cancelled(&t);
    key_mods(&t, KEY_C, t.ctrl_mask | t.shift_mask, true);
    stayed(&t);
    captured(&t, "");

    await_paste(&t);
    fill_paste(&t, "old mode", 8);
    frame = t.commits;
    marker("paste-toggle"); // Even if the original mode comes back before EOF.
    frame_after(&t, frame);
    close_paste(&t);
    stayed(&t);
    captured(&t, "");

    await_paste(&t);
    fill_paste(&t, "old foreground", 14);
    frame = t.commits;
    marker("paste-job");
    frame_after(&t, frame);
    close_paste(&t);
    stayed(&t);
    frame = t.commits;
    marker("paste-job-done");
    frame_after(&t, frame);
    stayed(&t);
    captured(&t, ""); // A stale paste would be waiting in the slave's input queue.

    await_paste(&t);
    char *large = malloc(PASTE_LIMIT+1);
    assert(large);
    memset(large, 'a', PASTE_LIMIT+1);
    fill_paste(&t, large, PASTE_LIMIT+1);
    free(large);
    require_cancelled(&t);
    captured(&t, "");

    await_paste(&t);
    fill_paste(&t, "lose focus", 10);
    wl_keyboard_send_leave(t.keyboard, serial(&t), t.surface);
    require_cancelled(&t);
    focus(&t);
    // New offer is required after focus returns.
    offer_selection(&t, utf8, utf8[3]);
    await_paste(&t);
    fill_paste(&t, "replace selection", 17);
    // Wait for the old receive to close before sending a new offer from this fixture.
    wl_data_device_send_selection(t.device, NULL);
    require_cancelled(&t);
    offer_selection(&t, utf8, utf8[3]);

    await_paste(&t);
    fill_paste(&t, "guard", 5);
    guard(&t);
    require_cancelled(&t);
    paste_chord(&t, true);
    stayed(&t);
    frame = t.commits;
    key(&t, KEY_ENTER, false, true);
    frame_after(&t, frame);
    captured(&t, "");

    // A held chord is one request, never repeated into the app.
    unsigned requests = t.paste_requests;
    paste_chord(&t, false);
    stayed(&t);
    assert(t.paste_requests == requests+1 && t.paste_writer >= 0);
    fill_paste(&t, "held", 4);
    close_paste(&t);
    captured(&t, "\033[200~held\033[201~");
    stayed(&t);
    wl_keyboard_send_key(t.keyboard, serial(&t), 0, KEY_V, WL_KEYBOARD_KEY_STATE_RELEASED);
    captured(&t, "");

    await_paste(&t);
    fill_paste(&t, "timeout", 7);
    require_cancelled(&t); // Writer remains open through the transfer deadline.
    captured(&t, "");
    frame = t.commits;
    marker("paste-off");
    frame_after(&t, frame);
    paste_case(&t, "back to\nplain\n", 14, "back to plain");
    marker("exit-child");
    finish(&t, 7);
}

#include "test-parking.inc"
#include "test-history.inc"
#include "test-sync.inc"

int main(int argc, char **argv)
{
    if (argc == 2 && !strcmp(argv[1], "selection-child")) return selection_child();
    if (argc == 2 && !strcmp(argv[1], "paste-child")) return paste_child();
    if (argc == 2 && !strcmp(argv[1], "sync-child")) return sync_child();
    if (argc == 2 && !strcmp(argv[1], "child")) return child(false, false);
    if (argc == 2 && !strcmp(argv[1], "job")) return child(true, false);
    if (argc == 1 && !strcmp(argv[0], "./sh")) return child(false, true);
    bool decorated_parking = argc == 5 && !strcmp(argv[3], "decorations");
    bool parking = decorated_parking || (argc == 5 && !strcmp(argv[3], "parking"));
    bool history = argc == 4 && !strcmp(argv[3], "history");
    bool sync_test = argc == 4 && !strcmp(argv[3], "sync");
    bool title_test = argc == 4 && !strcmp(argv[3], "title");
    assert((parking || history || sync_test || title_test || argc == 3 || (argc == 4 && (!strcmp(argv[3], "clipboard") || !strcmp(argv[3], "paste")))) &&
           atexit(cleanup) == 0);
    image_reader();
    assert(chdir(argv[2]) == 0 && setenv("WAYLAND_DISPLAY", "striker-close", 1) == 0);
    assert(setenv("CLOSE_TEST", argv[0], 1) == 0 && setenv("SHELL", "/bin/bash", 1) == 0);
    if (title_test) {
        test_title(argv[1], argv[0]);
        eglTerminate(dpy);
        return 0;
    }
    if (sync_test) {
        test_padded_zoom(argv[1], argv[0]);
        test_sync(argv[1], argv[0]);
        eglTerminate(dpy);
        return 0;
    }
    if (parking) {
        if (decorated_parking) {
#if __has_include(<libdecor-0/libdecor.h>)
            void *library = dlopen("libdecor-0.so.0", RTLD_NOW | RTLD_LOCAL);
            if (!library) { puts("Decorations: skipped (libdecor unavailable)"); eglTerminate(dpy); return 0; }
            dlclose(library);
#else
            puts("Decorations: skipped (libdecor headers unavailable)"); eglTerminate(dpy); return 0;
#endif
        }
        test_parking(argv[1], argv[4], decorated_parking);
        if (decorated_parking) puts("Decorations: server-side negotiation, minimum size, title, close guard and same-connection reattach verified");
        eglTerminate(dpy);
        puts("Parking: hint delay/expiry, private labels, alternate screen and mouse resume, scroll/click resume, old peers, hidden output, clipboard and close guard verified");
        return 0;
    }
    char no_fonts_path[PATH_MAX];
    int path_len = snprintf(no_fonts_path, sizeof no_fonts_path, "%s/no-fonts.conf", argv[2]);
    assert(path_len > 0 && (size_t)path_len < sizeof no_fonts_path);
    FILE *fontless = fopen(no_fonts_path, "w");
    assert(fontless && fprintf(fontless, "<fontconfig><dir>%s/no-fonts</dir><cachedir>%s/cache</cachedir></fontconfig>",
                              argv[2], argv[2]) > 0 && fclose(fontless) == 0);
    if (history) {
        assert(symlink(argv[0], "history-fixture") == 0);
        test_history(argv[1], no_fonts_path, false, false);
        test_history(argv[1], no_fonts_path, true, false);
        test_history(argv[1], no_fonts_path, true, true);
        struct Test t = {.history = true, .fontconfig = no_fonts_path};
        char *direct[] = {argv[1], "-e", argv[0], "child", NULL};
        start(&t, direct, NULL, true);
        hide_no_history(&t);
        marker("exit-child"); finish(&t, 7);
        eglTerminate(dpy);
        puts("History: private Wayland, interactive Bash and fish, filtered editing, cancellation, foreground and private-state isolation verified");
        return 0;
    }
    if (argc == 4 && !strcmp(argv[3], "paste")) {
        test_paste(argv[1], argv[0], no_fonts_path);
        eglTerminate(dpy);
        puts("Paste: private Wayland MIME negotiation and exact PTY bytes, malformed/empty/oversize rejection, slow writer, repeat, focus, modal, mode and foreground isolation verified");
        return 0;
    }
    if (argc == 4) {
        for (int enabled = -1; enabled <= 1; ++enabled) test_clipboard(argv[1], argv[0], no_fonts_path, enabled);
        eglTerminate(dpy);
        puts("Selection: private Wayland clipboard serials and bytes, copy-on-select and search, immutable ownership, slow reader, Ctrl+C and wide GPU highlight verified");
        return 0;
    }
    assert(symlink(argv[0], "sh") == 0); // Known shell entry point, but no usable fg PGID.
    char *detached[] = {argv[1], "-e", "./sh", NULL};
    char *idle[] = {argv[1], NULL};
    char *bash[] = {argv[1], "-e", "/bin/bash", "--noprofile", "--norc", NULL};
    char *fish[] = {argv[1], "-e", "/usr/bin/fish", "--no-config", NULL};
    char *direct[] = {argv[1], "-e", argv[0], "child", NULL};
    char *silent[] = {argv[1], "-e", "/bin/sh", "-c", "read -r line; exit 7", NULL};
    char *command[] = {argv[1], "-e", "/bin/bash", "-ic", "exec \"$CLOSE_TEST\" child", NULL};
    struct Test t = {0};

    start(&t, silent, NULL, false);
    key(&t, KEY_ENTER, false, true); finish(&t, 7);
    t = (struct Test){0};
    start(&t, idle, "unset PROMPT_COMMAND; : >ready", true);
    xdg_toplevel_send_close(t.top); finish(&t, 0);
    t = (struct Test){0};
    start(&t, bash, "unset PROMPT_COMMAND; sleep 8 & echo $! >background; disown; : >ready", true);
    xdg_toplevel_send_close(t.top); finish(&t, 0);
    t = (struct Test){0};
    FILE *background = fopen("background", "r");
    int background_pid;
    assert(background && fscanf(background, "%d", &background_pid) == 1 && fclose(background) == 0);
    assert(background_pid > 1 && kill(background_pid, 0) == 0 && kill(background_pid, SIGTERM) == 0);
    start(&t, fish, NULL, false);
    xdg_toplevel_send_close(t.top); finish(&t, 0);

    t = (struct Test){.inspect = true};
    start(&t, bash, "unset PROMPT_COMMAND; \"$CLOSE_TEST\" job", true);
    assert(!t.painted);
    guard(&t);
    stayed(&t);
    unsigned n = t.commits;
    marker("output"); frame_after(&t, n);
    for (int i = 0; i < 300; ++i) xdg_toplevel_send_close(t.top);
    key(&t, KEY_Q, false, true);
    key(&t, KEY_A, false, true);
    stayed(&t);
    n = t.commits;
    key(&t, KEY_ENTER, false, false); // A held dialog key must not repeat into the PTY.
    frame_after(&t, n); stayed(&t);
    assert(!t.painted);
    wl_keyboard_send_key(t.keyboard, serial(&t), 0, KEY_ENTER, WL_KEYBOARD_KEY_STATE_RELEASED);
    key(&t, KEY_X, false, true);
    for (int i = 0; i < 150 && t.process && !exists("resumed"); ++i) tick(&t);
    assert(exists("resumed"));
    guard(&t);
    n = t.commits;
    key(&t, KEY_ESC, false, true);
    frame_after(&t, n); stayed(&t);
    guard(&t);
    key(&t, KEY_Q, true, true); finish(&t, 0);

    t = (struct Test){0};
    start(&t, direct, NULL, true);
    xdg_toplevel_send_close(t.top);
    key(&t, KEY_Q, true, true); // Queued before any prompt frame, never consent.
    frame_after(&t, 1); stayed(&t);
    // Buttons are centered in a 312x132 panel on the 656x376 surface.
    click_btn(&t, 410, 204, BTN_RIGHT, 1); click_btn(&t, 410, 204, BTN_RIGHT, 0); stayed(&t);
    click(&t, 410, 204, 1); click(&t, 260, 204, 0); stayed(&t);
    n = t.commits;
    click(&t, 260, 204, 1); click(&t, 260, 204, 0);
    frame_after(&t, n); stayed(&t);
    guard(&t);
    click(&t, 410, 204, 1); click(&t, 410, 204, 0); finish(&t, 0);

    t = (struct Test){0};
    start(&t, command, NULL, true);
    guard(&t); stayed(&t);
    marker("exit-child"); finish(&t, 7);
    t = (struct Test){0};
    start(&t, direct, NULL, true);
    marker("exit-child"); finish(&t, 7);
    t = (struct Test){.inspect = true, .fontconfig = no_fonts_path};
    start(&t, detached, NULL, true);
    guard(&t); stayed(&t);
    key(&t, KEY_Q, true, true); finish(&t, 0);
    t = (struct Test){0};
    start(&t, direct, NULL, true);
    guard(&t); stayed(&t);
    wl_display_destroy_clients(t.display); finish(&t, 1);
    eglTerminate(dpy);
    puts("Close guard: isolated Wayland requests, real PTY jobs, rendered dialog, input and child/compositor exit verified");
    return 0;
}
