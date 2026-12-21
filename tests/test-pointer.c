/* Exercise the actual Wayland listeners without a compositor or input device. */
#include "view.c"
#include <assert.h>

static struct Input take(struct View *v, int kind, int64_t delta)
{
    struct Input input;
    assert(st_view_input((uintptr_t)v, &input) == 1);
    assert(input.kind == kind && input.delta == delta);
    return input;
}

static void empty(struct View *v)
{
    struct Input input;
    assert(!st_view_input((uintptr_t)v, &input));
}

static void check_compose(void)
{
    // No personal Compose file or system layout is needed by the listener test.
    struct View v = {0};
    const char table[] = "<dead_acute> <e> : \"é\" eacute\n";
    struct xkb_context *xkb = xkb_context_new(XKB_CONTEXT_NO_DEFAULT_INCLUDES);
    assert(xkb);
    struct xkb_compose_table *t = xkb_compose_table_new_from_buffer(xkb, table, sizeof table-1,
        "C.UTF-8", XKB_COMPOSE_FORMAT_TEXT_V1, XKB_COMPOSE_COMPILE_NO_FLAGS);
    assert(t);
    v.compose = xkb_compose_state_new(t, XKB_COMPOSE_STATE_NO_FLAGS);
    assert(v.compose);
    assert(!compose_key(&v, XKB_KEY_dead_acute, 0, 81));
    empty(&v);
    assert(!compose_key(&v, XKB_KEY_e, 0, 82));
    assert(take(&v, INPUT_KEY, 0).key.ch == 0xe9);
    assert(!compose_key(&v, XKB_KEY_dead_acute, 0, 81));
    leave(&v, NULL, 0, NULL);
    assert(compose_key(&v, XKB_KEY_e, 0, 82));
    assert(take(&v, INPUT_KEY, 0).key.ch == 'e');
    assert(!compose_key(&v, XKB_KEY_dead_acute, 0, 81));
    assert(compose_key(&v, XKB_KEY_e, VTERM_MOD_CTRL, 83));
    struct Key key = take(&v, INPUT_KEY, 0).key;
    assert(key.ch == 'e' && key.mods == VTERM_MOD_CTRL);
    empty(&v);
    xkb_compose_state_unref(v.compose);
    xkb_compose_table_unref(t);
    xkb_context_unref(xkb);
    puts("Wayland keyboard: dead key composition, focus reset and Ctrl isolation verified");
}

int main(void)
{
    check_compose();
    char surface_token;
    const char *trace = getenv("STRIKER_SCROLL_TRACE");
    struct View v = {.pointer_frames = 1, .surface = (void *)&surface_token,
                     .scroll_trace = trace && !strcmp(trace, "1")};
    const uint32_t vertical = WL_POINTER_AXIS_VERTICAL_SCROLL;
    const uint32_t horizontal = WL_POINTER_AXIS_HORIZONTAL_SCROLL;
    const wl_fixed_t x = wl_fixed_from_int(36), y = wl_fixed_from_int(52);
    pointer_axis(&v, NULL, 0, vertical, 256);
    pointer_frame(&v, NULL);
    empty(&v); /* no focus */
    pointer.enter(&v, NULL, 0, v.surface, 0, 0);
    pointer.motion(&v, NULL, 0, x, y);
    pointer.axis_source(&v, NULL, WL_POINTER_AXIS_SOURCE_WHEEL);
    pointer.axis_value120(&v, NULL, vertical, -30);
    pointer.axis(&v, NULL, 0, vertical, -256);
    pointer.axis_value120(&v, NULL, vertical, -90);
    pointer.axis(&v, NULL, 0, vertical, -768);
    pointer.axis_value120(&v, NULL, horizontal, 120);
    pointer.axis(&v, NULL, 0, horizontal, 4096);
    assert(take(&v, INPUT_MOTION, 0).x == x);
    empty(&v);
    pointer.frame(&v, NULL);
    struct Input wheel = take(&v, INPUT_WHEEL, -120);
    assert(wheel.x == x && wheel.y == y);
    empty(&v); /* never count the coupled axis distance as a second event */

    /* Alternating detents in separate frames stay separate even if drained in
       one dispatch batch. value120 remains authoritative without axis_source. */
    const int reversals[] = {-120, -30, 120, -120, 30, -120, 120};
    for (size_t i = 0; i < sizeof reversals/sizeof *reversals; i++) {
        pointer.axis_value120(&v, NULL, vertical, reversals[i]);
        pointer.axis(&v, NULL, 0, vertical, reversals[i] < 0 ? -500 : 500);
        pointer.frame(&v, NULL);
    }
    for (size_t i = 0; i < sizeof reversals/sizeof *reversals; i++) take(&v, INPUT_WHEEL, reversals[i]);
    empty(&v);

    /* Opposite motion *within* a frame can still normalize to zero. */
    pointer.axis_value120(&v, NULL, vertical, -120);
    pointer.axis(&v, NULL, 0, vertical, -500);
    pointer.axis_value120(&v, NULL, vertical, 120);
    pointer.axis(&v, NULL, 0, vertical, 500);
    pointer.frame(&v, NULL);
    empty(&v);

    pointer.axis_discrete(&v, NULL, vertical, 2);
    pointer.axis_source(&v, NULL, WL_POINTER_AXIS_SOURCE_WHEEL);
    pointer.axis(&v, NULL, 0, vertical, 4096);
    pointer.frame(&v, NULL);
    take(&v, INPUT_WHEEL, 240);
    empty(&v);

    /* Frame-local source can arrive after the axis. No distance-to-click scale. */
    pointer.axis(&v, NULL, 0, vertical, -256);
    pointer.axis_source(&v, NULL, WL_POINTER_AXIS_SOURCE_WHEEL);
    empty(&v);
    pointer.frame(&v, NULL);
    take(&v, INPUT_WHEEL, -120);
    empty(&v);
    pointer.axis(&v, NULL, 0, vertical, -256);
    pointer.frame(&v, NULL);
    take(&v, INPUT_AXIS, -256); /* source not sticky */
    empty(&v);

    pointer.axis_value120(&v, NULL, vertical, 30);
    pointer.axis_source(&v, NULL, WL_POINTER_AXIS_SOURCE_WHEEL_TILT);
    pointer.axis(&v, NULL, 0, vertical, 256);
    pointer.frame(&v, NULL);
    take(&v, INPUT_WHEEL, 30); /* metadata beats fallback, without rounding */
    empty(&v);
    pointer.axis_source(&v, NULL, WL_POINTER_AXIS_SOURCE_WHEEL_TILT);
    pointer.axis(&v, NULL, 0, vertical, 256);
    pointer.frame(&v, NULL);
    take(&v, INPUT_WHEEL, 120);
    empty(&v);

    pointer.axis_source(&v, NULL, WL_POINTER_AXIS_SOURCE_WHEEL);
    pointer.axis(&v, NULL, 0, horizontal, 4096);
    pointer.axis_stop(&v, NULL, 0, horizontal);
    pointer.frame(&v, NULL);
    empty(&v);
    pointer.axis_source(&v, NULL, WL_POINTER_AXIS_SOURCE_FINGER);
    pointer.axis(&v, NULL, 0, vertical, -1700);
    pointer.axis(&v, NULL, 0, vertical, -1200);
    pointer.axis_stop(&v, NULL, 0, horizontal);
    empty(&v);
    pointer.frame(&v, NULL);
    take(&v, INPUT_AXIS, -2900);
    empty(&v);
    pointer.axis_source(&v, NULL, WL_POINTER_AXIS_SOURCE_FINGER);
    pointer.axis_stop(&v, NULL, 0, vertical);
    pointer.frame(&v, NULL);
    take(&v, INPUT_AXIS_STOP, 0);
    empty(&v);

    pointer.axis_source(&v, NULL, WL_POINTER_AXIS_SOURCE_CONTINUOUS);
    pointer.axis(&v, NULL, 0, vertical, 1024);
    pointer.frame(&v, NULL);
    take(&v, INPUT_AXIS, 1024);
    empty(&v);

    pointer.axis_source(&v, NULL, WL_POINTER_AXIS_SOURCE_WHEEL);
    pointer.axis_value120(&v, NULL, vertical, 60);
    pointer.axis(&v, NULL, 0, vertical, 1024);
    pointer.leave(&v, NULL, 0, v.surface);
    take(&v, INPUT_POINTER_RESET, 0);
    pointer.enter(&v, NULL, 0, v.surface, x, y);
    pointer.axis(&v, NULL, 0, vertical, 256);
    pointer.frame(&v, NULL);
    take(&v, INPUT_AXIS, 256); /* no source, distance or metadata from old focus */
    empty(&v);
    pointer.leave(&v, NULL, 0, v.surface);
    take(&v, INPUT_POINTER_RESET, 0);
    v.pointer_frames = 0; /* pre-v5 pointers do not send frame */
    pointer.enter(&v, NULL, 0, v.surface, x, y);
    pointer.axis(&v, NULL, 0, vertical, 256);
    take(&v, INPUT_AXIS, 256);
    empty(&v);
    for (unsigned i = 0; i < 10000; ++i) pointer.motion(&v, NULL, i, x+i, y);
    pointer.button(&v, NULL, 123, 42, BTN_MIDDLE, WL_POINTER_BUTTON_STATE_PRESSED);
    for (unsigned i = 0; i < 10000; ++i) pointer.motion(&v, NULL, i, x, y+i);
    pointer.button(&v, NULL, 124, 43, BTN_MIDDLE, WL_POINTER_BUTTON_STATE_RELEASED);
    queue_symbol(&v, XKB_KEY_C, VTERM_MOD_CTRL | VTERM_MOD_SHIFT, 125, true);
    assert(take(&v, INPUT_MOTION, 0).x == x+9999);
    struct Input down = take(&v, INPUT_BUTTON_DOWN, 0);
    assert(down.x == x+9999 && down.button == 2 && down.buttons == 2 && down.time == 42 && down.serial == 123);
    struct Input motion = take(&v, INPUT_MOTION, 0);
    assert(motion.y == y+9999 && motion.buttons == 2);
    struct Input up = take(&v, INPUT_BUTTON_UP, 0);
    assert(up.y == y+9999 && up.button == 2 && !up.buttons && up.serial == 124);
    struct Input key = take(&v, INPUT_KEY, 0);
    assert(key.key.ch == 'C' && key.serial == 125 && key.physical && !v.failed);
    empty(&v);
    int fds[2];
    assert(pipe2(fds, O_NONBLOCK | O_CLOEXEC) == 0);
    close(fds[0]);
    assert(clip_write(fds[1], "x", 1) == -1 && errno == EPIPE);
    close(fds[1]);
    puts("Wayland pointer: frames, metadata, focus reset, motion flood and ordered edges verified; clipboard EPIPE survived");
}
