/* A real Wayland xdg-toplevel, launched as a foreground shell job. It also
   exposes deterministic PTY state and a pre/post-park Wayland round trip. */
#define _GNU_SOURCE
#include <assert.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdint.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <termios.h>
#include <unistd.h>
#include <wayland-client.h>
#include "xdg-shell-client.h"

static struct wl_compositor *compositor;
static struct wl_shm *shm;
static struct xdg_wm_base *wm;
static struct wl_surface *surface;
static struct wl_buffer *pixels;
static bool ready;

static void global(void *d, struct wl_registry *registry, uint32_t name, const char *iface, uint32_t v)
{
    (void)d; (void)v;
    if (!strcmp(iface, "wl_compositor")) compositor = wl_registry_bind(registry, name, &wl_compositor_interface, 1);
    if (!strcmp(iface, "wl_shm")) shm = wl_registry_bind(registry, name, &wl_shm_interface, 1);
    if (!strcmp(iface, "xdg_wm_base")) wm = wl_registry_bind(registry, name, &xdg_wm_base_interface, 1);
}
static void remove_global(void *d, struct wl_registry *r, uint32_t n) { (void)d; (void)r; (void)n; }
static void ping(void *d, struct xdg_wm_base *base, uint32_t serial) { (void)d; xdg_wm_base_pong(base, serial); }
static void configured(void *data, struct xdg_surface *xdg, uint32_t serial)
{
    (void)data;
    xdg_surface_ack_configure(xdg, serial);
    wl_surface_attach(surface, pixels, 0, 0);
    wl_surface_damage(surface, 0, 0, 64, 64);
    wl_surface_commit(surface);
    ready = true;
}
static void resize(void *d, struct xdg_toplevel *t, int32_t w, int32_t h, struct wl_array *s)
{ (void)d; (void)t; (void)w; (void)h; (void)s; }
static void closed(void *d, struct xdg_toplevel *t) { (void)d; (void)t; _exit(9); }

static void marker(const char *name)
{
    int fd = open(name, O_WRONLY|O_CREAT|O_CLOEXEC, 0600);
    assert(fd >= 0 && close(fd) == 0);
}

int main(int argc, char **argv)
{
    assert(isatty(0) && isatty(1));
    const char *fixture = getenv("XDG_RUNTIME_DIR");
    assert(fixture && chdir(fixture) == 0);
    bool reports_cwd = !getenv("PARK_WITHOUT_OSC7");
    struct termios tty;
    assert(tcgetattr(0, &tty) == 0);
    cfmakeraw(&tty);
    assert(tcsetattr(0, TCSANOW, &tty) == 0);
    struct wl_display *display = wl_display_connect(NULL);
    assert(display);
    const struct wl_registry_listener registry_listener = {global, remove_global};
    struct wl_registry *reg = wl_display_get_registry(display);
    wl_registry_add_listener(reg, &registry_listener, NULL);
    assert(wl_display_roundtrip(display) >= 0 && compositor && wm && shm);
    const struct xdg_wm_base_listener wm_listener = {ping};
    xdg_wm_base_add_listener(wm, &wm_listener, NULL);
    int fd = memfd_create("parking-test-pixels", MFD_CLOEXEC);
    uint32_t color[64*64];
    for (size_t i = 0; i < 64*64; ++i) color[i] = 0xff118cd0;
    assert(fd >= 0 && write(fd, color, sizeof color) == sizeof color);
    struct wl_shm_pool *pool = wl_shm_create_pool(shm, fd, sizeof color);
    close(fd);
    pixels = wl_shm_pool_create_buffer(pool, 0, 64, 64, 256, WL_SHM_FORMAT_XRGB8888);
    wl_shm_pool_destroy(pool);
    surface = wl_compositor_create_surface(compositor);
    struct xdg_surface *xdg = xdg_wm_base_get_xdg_surface(wm, surface);
    const struct xdg_surface_listener xdg_listener = {configured};
    xdg_surface_add_listener(xdg, &xdg_listener, NULL);
    struct xdg_toplevel *top = xdg_surface_get_toplevel(xdg);
    const struct xdg_toplevel_listener top_listener = {.configure = resize, .close = closed};
    xdg_toplevel_add_listener(top, &top_listener, NULL);
    xdg_toplevel_set_app_id(top, "striker.acceptance.gui");
    xdg_toplevel_set_title(top, "Real foreground GUI fixture");
    wl_surface_commit(surface);
    while (!ready) assert(wl_display_dispatch(display) >= 0);
    assert(wl_display_roundtrip(display) >= 0);
    // Start in alternate-screen/mouse mode to check that no hint is shown.
    fputs("\033[?1049h\033[?1000h\033[?1006h\033[H\033[48;2;255;0;255m \033[0m", stdout);
    fflush(stdout);
    marker("gui-ready");
    int received = 0;
    char mouse[32];
    size_t mouse_len = 0;
    bool mouse_down = false;
    bool moved = false, output = false;
    for (;;) {
        if (!moved && access("gui-primary", F_OK) == 0) {
            assert(chdir("job-cwd") == 0);
            fputs("\033[?1006l\033[?1000l\033[?1049l\033[2J\033[HCLIP", stdout);
            if (reports_cwd) printf("\033]7;file://%s/job-cwd\007", fixture);
            fputs("\033]2;Foreground fixture\007", stdout);
            fflush(stdout);
            moved = true;
            marker("../gui-primary-ready");
        }
        if (moved && !output && access("../gui-emit", F_OK) == 0) {
            if (argc > 1) memset(argv[1], 'x', strlen(argv[1]));
            // More than a PTY buffer, then a visual marker that must survive resume.
            memset(color, 'x', sizeof color);
            for (int i = 0; i < 16; ++i) assert(write(1, color, sizeof color) == sizeof color);
            fputs("\033[2J\033[H\033[48;2;255;0;255m \033[0m Original hidden output\033]2;Hidden fixture\007", stdout);
            fflush(stdout);
            wl_surface_damage(surface, 0, 0, 64, 64);
            wl_surface_attach(surface, pixels, 0, 0);
            wl_surface_commit(surface);
            assert(wl_display_roundtrip(display) >= 0);
            marker("../gui-emitted");
            output = true;
        }
        if (access(moved ? "../gui-exit" : "gui-exit", F_OK) == 0) break;
        struct pollfd fds[] = {{0, POLLIN, 0}, {wl_display_get_fd(display), POLLIN, 0}};
        int n = poll(fds, 2, 15);
        if (n < 0) continue;
        assert(!(fds[1].revents & (POLLHUP|POLLERR)));
        if (fds[1].revents & POLLIN) assert(wl_display_dispatch(display) >= 0);
        if (fds[0].revents & POLLIN) {
            char ch;
            assert(read(0, &ch, 1) == 1);
            if (!moved && access("gui-probe-mouse", F_OK) == 0) {
                assert(mouse_len+1 < sizeof mouse);
                mouse[mouse_len++] = ch;
                if (ch == 'M' || ch == 'm') {
                    int button, col, row, end = 0;
                    mouse[mouse_len] = '\0';
                    assert(sscanf(mouse, "\033[<%d;%d;%d%*c%n", &button, &col, &row, &end) == 3 &&
                           end == (int)mouse_len && button == 0 && col > 0 && row > 0);
                    assert((ch == 'm') == mouse_down);
                    mouse_down = !mouse_down;
                    mouse_len = 0;
                    if (!mouse_down) marker("gui-mouse-resumed");
                }
            } else if (ch == 'z' && moved && !output) marker("../gui-pasted");
            else if (ch == 'x' && moved && output) {
                struct winsize size;
                assert(ioctl(0, TIOCGWINSZ, &size) == 0 && size.ws_col == 70 && size.ws_row == 20);
                marker("../gui-resumed");
            } else {
                int log = open(moved ? "../gui-input" : "gui-input", O_WRONLY|O_CREAT|O_APPEND|O_CLOEXEC, 0600);
                assert(log >= 0 && write(log, &ch, 1) == 1 && close(log) == 0);
                ++received;
            }
        }
        assert(received < 64);
    }
    wl_display_disconnect(display);
    return 0;
}
