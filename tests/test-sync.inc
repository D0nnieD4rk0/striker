/* Sample the actual attached dma-buf on every private compositor commit. The
 * pattern includes every row's paper and a cursor away from the overlay. */
enum { RED = 0xffa03446U, BLUE = 0xff306ec0U, GREEN = 0xff30905bU };
struct SyncFrame { unsigned paper[ROWS], cursor, width, height; bool modal; };
struct SyncTest { struct SyncFrame frames[64]; unsigned len; };

static void sync_capture(struct Test *t, const struct Image *image)
{
    struct SyncTest *s = t->sync;
    assert(s->len < sizeof s->frames/sizeof *s->frames);
    struct SyncFrame *f = &s->frames[s->len++];
    f->width = image->w;
    f->height = image->h;
    for (int row = 0; row < ROWS; ++row) f->paper[row] = color_at(PAD+CW/2, PAD+row*CH+CH/2);
    f->modal = picker_frame(image).shown || color_at((image->w-312)/2+2, (image->h-132)/2+2) == 0xff182335;
    for (int row = 0; row <= 1; ++row) {
        unsigned pixel = color_at(PAD+CW/2, PAD+(row+1)*CH-3);
        // The cursor is brighter than any fixture paper, including under dimming.
        if (((pixel >> 16) & 255) > (f->modal ? 82U : 180U)) f->cursor = (unsigned)row+1;
    }
}

static void sync_write(int fd, const char *bytes, size_t len)
{
    assert(write(fd, bytes, len) == (ssize_t)len);
}
#define SEND(fd, bytes) sync_write(fd, bytes, sizeof(bytes)-1)
#define QUERY "\033[?2026$p"
#define ON "\033[?2026h"
#define OFF "\033[?2026l"
#define TOP "\033[1;9r\033[H\033[48;2;48;110;192m" // blue in top nine rows
#define BOTTOM "\033[10;18r\033[10;1H\033[48;2;48;110;192m"
#define ROW "\033[2K"
#define NINE ROW "\n" ROW "\n" ROW "\n" ROW "\n" ROW "\n" ROW "\n" ROW "\n" ROW "\n" ROW
#define BLUE_TOP TOP NINE "\033[r\033[?25l"
#define BLUE_BOTTOM BOTTOM NINE "\033[r\033[2;1H\033[?25h"
#define OLD "\033[r\033[48;2;160;52;70m\033[2J\033[1;1H\033[?25h"
#define GREEN_TOP "\033[1;9r\033[H\033[48;2;48;144;91m" NINE "\033[r\033[1;1H"

static int sync_child(void)
{
    struct termios mode;
    assert(tcgetattr(0, &mode) == 0);
    cfmakeraw(&mode);
    assert(tcsetattr(0, TCSANOW, &mode) == 0);
    int commands = open("sync-commands", O_RDONLY | O_NONBLOCK);
    int ack = open("sync-replies", O_WRONLY | O_CREAT | O_TRUNC, 0600);
    assert(commands >= 0 && ack >= 0);
    SEND(1, OLD);
    marker("ready");
    struct pollfd p[] = {{commands, POLLIN, 0}, {0, POLLIN, 0}};
    for (;;) {
        assert(poll(p, 2, 5000) > 0);
        char bytes[4096];
        if (p[0].revents & POLLIN) {
            ssize_t n = read(commands, bytes, sizeof bytes);
            assert(n > 0);
            if (n == 1 && !bytes[0]) {
                // Close the last slave without exiting yet. Force actual PTY EOF.
                assert(signal(SIGHUP, SIG_IGN) != SIG_ERR && ioctl(0, TIOCNOTTY) == 0);
                close(0); close(1); close(2);
                p[1].fd = -1;
            } else if (n == 1 && bytes[0] == 1) return 7;
            else if (n == 1 && bytes[0] == 2) {
                struct winsize ws;
                assert(ioctl(0, TIOCGWINSZ, &ws) == 0);
                assert(dprintf(ack, "%u %u %u %u", ws.ws_col, ws.ws_row, ws.ws_xpixel, ws.ws_ypixel) > 0);
            } else sync_write(1, bytes, (size_t)n);
        }
        if (p[1].fd >= 0 && (p[1].revents & POLLIN)) {
            ssize_t n = read(0, bytes, sizeof bytes);
            assert(n > 0);
            sync_write(ack, bytes, (size_t)n);
        }
    }
}

static int64_t sync_ms(void)
{
    struct timespec ts;
    assert(clock_gettime(CLOCK_MONOTONIC, &ts) == 0);
    return (int64_t)ts.tv_sec*1000 + ts.tv_nsec/1000000;
}

static void sync_reply(struct Test *t, const char *expected)
{
    const size_t len = strlen(expected);
    for (int i = 0; i < 100 && t->process; ++i) {
        char buf[64];
        int fd = open("sync-replies", O_RDONLY);
        assert(fd >= 0);
        ssize_t n = pread(fd, buf, sizeof buf, t->captured);
        close(fd);
        assert(n >= 0 && (size_t)n <= len && !memcmp(buf, expected, (size_t)n));
        if ((size_t)n == len) { t->captured += n; return; }
        tick(t);
    }
    assert(!"missing PTY reply");
}

static void sync_pattern(const struct SyncFrame *f, unsigned top, unsigned bottom, unsigned cursor, int line)
{
    for (int row = 0; row < ROWS; ++row) {
        unsigned expected = row < 9 ? top : bottom, actual = f->paper[row];
        // A Jobs/close overlay dims the whole surface. Account for GLES's
        // integer blend rounding without letting any new row color slip by.
        unsigned dim = 0xff000000;
        if (f->modal) {
            const unsigned tint[] = {24, 14, 8};
            for (unsigned n = 0; n < 3; ++n) {
                unsigned shift = n*8, c = (expected >> shift) & 255;
                dim |= ((c*101+tint[n]*154+127)/255) << shift;
                assert(abs((int)((actual >> shift) & 255) - (int)((dim >> shift) & 255)) <= 1);
            }
        } else {
            if (actual != expected)
                fprintf(stderr, "sync fixture line %d, row %d: got %08x want %08x (top %08x bottom %08x cursor %u)\n",
                        line, row, actual, expected, top, bottom, cursor);
            assert(actual == expected);
        }
    }
    if (f->cursor != cursor)
        fprintf(stderr, "sync fixture line %d: cursor %u, expected %u (modal %d)\n", line, f->cursor, cursor, f->modal);
    assert(f->cursor == cursor);
}

static void sync_next(struct Test *t, unsigned n, unsigned top, unsigned bottom, unsigned cursor, int line)
{
    frame_after(t, n);
    assert(t->sync->len > n);
    for (; n < t->sync->len; ++n) sync_pattern(&t->sync->frames[n], top, bottom, cursor, line);
}

static void sync_hold(struct Test *t, unsigned n, int64_t until, unsigned top, unsigned bottom, unsigned cursor, int line)
{
    // Service several compositor opportunities during a deliberate split write.
    while (t->process && sync_ms() < until) tick(t);
    assert(t->process);
    for (; n < t->sync->len; ++n) sync_pattern(&t->sync->frames[n], top, bottom, cursor, line);
}

#define sync_next(...) sync_next(__VA_ARGS__, __LINE__)
#define sync_hold(...) sync_hold(__VA_ARGS__, __LINE__)

static void sync_zoom(struct Test *t, int fd, bool padded)
{
    unsigned keys[] = {KEY_EQUAL, KEY_EQUAL, KEY_MINUS, KEY_0};
    const char *sizes[] = {"58 16 656 376", "53 15 656 376", "58 16 656 376", "64 18 656 376"};
    const char *padded_sizes[] = {"57 16 656 376", "52 15 656 376", "57 16 656 376", "63 18 656 376"};
    for (unsigned i = 0; i < sizeof keys/sizeof *keys; ++i) {
        unsigned n = t->commits;
        key_mods(t, keys[i], t->ctrl_mask | (i == 1 ? t->shift_mask : 0), true);
        frame_after(t, n);
        const struct SyncFrame *f = &t->sync->frames[t->sync->len-1];
        assert(f->width == WIDTH && f->height == HEIGHT);
        SEND(fd, "\2");
        sync_reply(t, padded ? padded_sizes[i] : sizes[i]);
        key(t, KEY_X, false, true);
        sync_reply(t, "x");
    }
    key_mods(t, KEY_EQUAL, t->ctrl_mask, true);
    frame_after(t, t->commits);
    struct wl_array states;
    wl_array_init(&states);
    unsigned n = t->commits;
    xdg_toplevel_send_configure(t->top, WIDTH+2*CW, HEIGHT, &states);
    xdg_surface_send_configure(t->xdg, serial(t));
    frame_after(t, n);
    SEND(fd, "\2");
    sync_reply(t, padded ? "59 16 676 376" : "60 16 676 376");
    n = t->commits;
    xdg_toplevel_send_configure(t->top, WIDTH, HEIGHT, &states);
    xdg_surface_send_configure(t->xdg, serial(t));
    frame_after(t, n);
    n = t->commits;
    key_mods(t, KEY_0, t->ctrl_mask, true);
    frame_after(t, n);
    puts("Zoom: Wayland shortcuts, unchanged buffer dimensions, real PTY winsize and input isolation verified");
}

static void expect_title(struct Test *t, unsigned count, const char *expected)
{
    for (int i = 0; i < 100 && t->process && t->titles < count; ++i) tick(t);
    assert(t->process && t->titles == count && !strcmp(t->title, expected));
}

static void test_title(char *client, char *self)
{
    struct Test t = {.hold_frame = true};
    assert(mkfifo("sync-commands", 0600) == 0);
    int fd = open("sync-commands", O_RDWR | O_CLOEXEC);
    assert(fd >= 0);
    char *argv[] = {client, "-e", self, "sync-child", NULL};
    start(&t, argv, NULL, true);
    expect_title(&t, 1, "Striker");

    SEND(fd, "\033]0;bel\007");
    expect_title(&t, 2, "bel");
    SEND(fd, "\033]2;split \342");
    for (int i = 0; i < 5; ++i) tick(&t);
    expect_title(&t, 2, "bel");
    SEND(fd, "\230\203\033");
    for (int i = 0; i < 5; ++i) tick(&t);
    expect_title(&t, 2, "bel");
    SEND(fd, "\\");
    expect_title(&t, 3, "split \342\230\203");
    SEND(fd, "\033]0;split \342\230\203\007\033]1;ignored\007\033]2;cancel\030" QUERY);
    sync_reply(&t, "\033[?2026;2$y");
    expect_title(&t, 3, "split \342\230\203");

    SEND(fd, "\033]2;a\t\177\377\302\205\342\200\256b\007");
    expect_title(&t, 4, "ab");
    char large[TITLE_LIMIT+16], truncated[TITLE_LIMIT];
    memset(large, 'z', sizeof large);
    memcpy(large, "\033]2;", 4);
    memcpy(large+4+TITLE_LIMIT-1, "\342\230\203", 3);
    large[sizeof large-1] = '\a';
    memset(truncated, 'z', sizeof truncated-1);
    truncated[sizeof truncated-1] = 0;
    sync_write(fd, large, sizeof large);
    expect_title(&t, 5, truncated);
    SEND(fd, "\033]2;\033\\");
    expect_title(&t, 6, "Striker");
    SEND(fd, "\033]0;Striker\007" QUERY);
    sync_reply(&t, "\033[?2026;2$y");
    expect_title(&t, 6, "Striker");
    SEND(fd, "\033]0;\007" QUERY);
    sync_reply(&t, "\033[?2026;2$y");
    expect_title(&t, 6, "Striker");
    SEND(fd, "\033]2;before reset\007");
    expect_title(&t, 7, "before reset");
    SEND(fd, "\033");
    for (int i = 0; i < 5; ++i) tick(&t);
    SEND(fd, "c");
    expect_title(&t, 8, "Striker");
    SEND(fd, "\033c\033]2;after reset\007");
    expect_title(&t, 9, "after reset");
    SEND(fd, "\033]2;\302\205\377\007");
    expect_title(&t, 10, "Striker");

    SEND(fd, "\033]0;before entry\007\033[?1049h" QUERY);
    sync_reply(&t, "\033[?2026;2$y");
    expect_title(&t, 11, "test-close");
    SEND(fd, "\033[?1049l");
    expect_title(&t, 12, "before entry");
    SEND(fd, "\033]75");
    for (int i = 0; i < 5; ++i) tick(&t);
    SEND(fd, "01;state=working:app=maki:title=Zml4IG");
    for (int i = 0; i < 5; ++i) tick(&t);
    SEND(fd, "J1Zw==:kind=serve:id=test:msg=not-even-base64\033");
    for (int i = 0; i < 5; ++i) tick(&t);
    expect_title(&t, 12, "before entry");
    SEND(fd, "\\");
    expect_title(&t, 13, "maki — fix bug [working]");
    SEND(fd, "\033[?1049h\033]2;app OSC\007" QUERY);
    sync_reply(&t, "\033[?2026;2$y");
    expect_title(&t, 13, "maki — fix bug [working]");
    SEND(fd, "\033]7501;state=clear\007");
    expect_title(&t, 14, "app OSC");
    SEND(fd, "\033]7501;state=blocked:app=other\007");
    expect_title(&t, 15, "other [blocked]");

    const char *invalid[] = {
        "\033]7501;state=busy:app=bad\007", "\033]7501;state=done\007",
        "\033]7501;state=idle:app=bad app\007", "\033]7501;state=idle:app=bad:state=done\007",
        "\033]7501;state=error:app=bad:title=Y===\007", "\033]7501;state=error:app=bad:title=Zh==\007",
        "\033]7501;state=error:app=bad:title=/w==\007", "\033]7501;state=error:app=bad:title=YQo=\007",
        "\033]7501;state=error:app=bad:title=AA==\007", "\033]7501;state=error:app=bad:title=4oCu\007",
        "\033]7501;state=do\tne:app=bad\007", "\033]7501;state=do\177ne:app=bad\007",
        "\033]7501;state=done:app=bad:msg=bad\030\007", "\033]7501;state=done:app=bad\033\033\\",
        "\033]7501state=done:app=bad\007", "\033]07501;state=done:app=bad\007",
        "\033]75\t01;state=error:app=bad\007", "\033]7501;state=done:app=bad\033\007",
        "\033]7501;state=done:app=bad:\007", "\033]7501;state=done:app=bad:msg=x:msg=y\007",
    };
    for (size_t i = 0; i < sizeof invalid/sizeof *invalid; ++i) sync_write(fd, invalid[i], strlen(invalid[i]));
    SEND(fd, "\033]7501;state=do\0ne:app=bad\007" QUERY);
    sync_reply(&t, "\033[?2026;2$y");
    expect_title(&t, 15, "other [blocked]");

    SEND(fd, "\033]7501;state=done:app=bad:title=");
    char encoded[256];
    for (size_t i = 0; i < sizeof encoded; i += 4) memcpy(encoded+i, "enp6", 4);
    sync_write(fd, encoded, sizeof encoded);
    SEND(fd, "eg==\007" QUERY);
    sync_reply(&t, "\033[?2026;2$y");
    expect_title(&t, 15, "other [blocked]");
    SEND(fd, "\033]7501;state=done:app=bad:msg=");
    char ignored[1024];
    memset(ignored, 'a', sizeof ignored);
    for (int i = 0; i < 9; ++i) {
        sync_write(fd, ignored, sizeof ignored);
        tick(&t);
    }
    SEND(fd, "\007" QUERY);
    sync_reply(&t, "\033[?2026;2$y");
    expect_title(&t, 15, "other [blocked]");

    SEND(fd, "\033]7501;app=other:state=done:title=");
    sync_write(fd, encoded, sizeof encoded);
    SEND(fd, "\007");
    char full[sizeof "other — "-1+192+sizeof " [done]"] = "other — ";
    memset(full+sizeof "other — "-1, 'z', 192);
    memcpy(full+sizeof full-sizeof " [done]", " [done]", sizeof " [done]");
    expect_title(&t, 16, full);
    SEND(fd, "\033[?1049l");
    expect_title(&t, 17, "before entry");
    SEND(fd, "\033[?1049h");
    expect_title(&t, 18, "test-close");
    SEND(fd, "\033]2;tui\007");
    expect_title(&t, 19, "tui");
    SEND(fd, "\033]7501;state=idle:app=maki:title=4piD\033\\");
    expect_title(&t, 20, "maki — ☃ [idle]");
    SEND(fd, "\033[!p");
    expect_title(&t, 21, "tui");
    SEND(fd, "\033[?1049l");
    expect_title(&t, 22, "before entry");
    SEND(fd, "\033[?1049h\033[?1003h\033]7501;state=error:app=maki\007");
    expect_title(&t, 23, "maki [error]");
    SEND(fd, "\033c");
    expect_title(&t, 24, "Striker");
    SEND(fd, "\033[?1049h\033[?1049l" QUERY);
    sync_reply(&t, "\033[?2026;2$y");
    expect_title(&t, 24, "Striker");
    SEND(fd, "\033]7501;state=idle:app=maki\007\033]0;new shell\007");
    expect_title(&t, 25, "maki [idle]");
    SEND(fd, "\033]7501;state=clear\033\\");
    expect_title(&t, 26, "new shell");
    SEND(fd, "\033]0;\007\033[?1003h");
    expect_title(&t, 27, "test-close");
    SEND(fd, "\033[?1003l");
    expect_title(&t, 28, "Striker");
    assert(t.commits == 1 && t.frame);
    SEND(fd, "\1");
    finish(&t, 7);
    close(fd);
    puts("Titles: private Wayland OSC 0/2 and 7501, split framing, bounds and sanitization, alternate-screen restore and reset verified without frame callbacks");
}

static void test_padded_zoom(char *client, char *self)
{
    struct SyncTest samples = {0};
    struct Test t = {.sync = &samples};
    assert(mkfifo("sync-commands", 0600) == 0);
    int fd = open("sync-commands", O_RDWR | O_CLOEXEC);
    assert(fd >= 0);
    FILE *config = fopen("padding.toml", "w");
    assert(config && fputs("[window]\nopacity = 255\npadding = { x = 12, y = 6 }\n", config) >= 0 && fclose(config) == 0);
    char *argv[] = {client, "--config-file", "padding.toml", "-e", self, "sync-child", NULL};
    start(&t, argv, NULL, true);
    SEND(fd, "\2");
    sync_reply(&t, "63 18 656 376");
    sync_zoom(&t, fd, true);
    SEND(fd, "\1");
    finish(&t, 7);
    close(fd);
    assert(unlink("sync-commands") == 0);
    puts("Padding: asymmetric config applied to real PTY winsize at startup, zoom and resize");
}

static void test_sync(char *client, char *self)
{
    struct SyncTest samples = {0};
    struct Test t = {.sync = &samples};
    assert(mkfifo("sync-commands", 0600) == 0);
    int fd = open("sync-commands", O_RDWR | O_CLOEXEC);
    assert(fd >= 0);
    FILE *config = fopen("sync.toml", "w");
    assert(config && fputs("window.opacity = 255\nwindow.cursor_shape = 'underline'\nwindow.cursor_animation = 'off'\n", config) >= 0 && fclose(config) == 0);
    char *argv[] = {client, "--config-file", "sync.toml", "-e", self, "sync-child", NULL};
    start(&t, argv, NULL, true);
    SEND(fd, QUERY);
    sync_reply(&t, "\033[?2026;2$y");
    if (samples.frames[samples.len-1].paper[0] != RED) frame_after(&t, t.commits);
    sync_pattern(&samples.frames[samples.len-1], RED, RED, 1, __LINE__);
    sync_zoom(&t, fd, false);
    sync_pattern(&samples.frames[samples.len-1], RED, RED, 1, __LINE__);

    // Unwrapped positive control: compositor must see a genuine split image.
    unsigned n = samples.len;
    SEND(fd, BLUE_TOP);
    sync_next(&t, n, BLUE, RED, 0);
    unsigned control = samples.len-n;
    n = samples.len;
    SEND(fd, BLUE_BOTTOM);
    sync_next(&t, n, BLUE, BLUE, 2);
    n = samples.len;
    SEND(fd, "\033[?1049h" OLD);
    sync_next(&t, n, RED, RED, 1);

    // Simulate a full-page Maki session swap. Feed SET in separate PTY reads
    // (the earlier query is acknowledged first), plus DEL inside the CSI.
    SEND(fd, QUERY "\033[?20");
    sync_reply(&t, "\033[?2026;2$y");
    n = samples.len;
    int64_t began = sync_ms();
    SEND(fd, "26\177h" BLUE_TOP QUERY);
    sync_reply(&t, "\033[?2026;1$y");
    key(&t, KEY_X, false, true);
    sync_reply(&t, "x");
    int64_t ack_ms = sync_ms()-began;
    assert(ack_ms < 120);
    // Jobs shows and hides while the PTY is held: force new buffers from an
    // overlay, not just absence of damage. Their terminal layers must be old.
    // Wait specifically for the overlay; an older completed job can also
    // arrive here. Check every commit, not just the expected overlay.
    key_mods(&t, KEY_J, t.ctrl_mask | t.shift_mask, true);
    while (!samples.frames[samples.len-1].modal && t.process && sync_ms()-began < 175) tick(&t);
    sync_next(&t, n, RED, RED, 1);
    assert(samples.frames[samples.len-1].modal);
    sync_hold(&t, n, began+75, RED, RED, 1);
    unsigned held = samples.len-n;
    n = samples.len;
    // The complete blue frame must survive RESET + SET in one write; the
    // first half of the next transaction (green) must not reach a commit.
    SEND(fd, BLUE_BOTTOM OFF ON GREEN_TOP QUERY);
    sync_reply(&t, "\033[?2026;1$y");
    sync_next(&t, n, BLUE, BLUE, 2);
    unsigned reopen = samples.len;
    int64_t reopened = sync_ms();
    key(&t, KEY_ESC, false, true);
    while (samples.frames[samples.len-1].modal && t.process && sync_ms()-reopened < 150) tick(&t);
    assert(!samples.frames[samples.len-1].modal);
    sync_hold(&t, n, reopened+40, BLUE, BLUE, 2);
    held += samples.len-reopen;
    n = samples.len;
    SEND(fd, "\033[48;2;48;144;91m\033[2J\033[1;1H" OFF QUERY);
    sync_reply(&t, "\033[?2026;2$y");
    sync_next(&t, n, GREEN, GREEN, 1);

    // Main-screen scroll: establish history, scroll the live grid under a
    // wrapper, and exercise the local scrollback/key path while held.
    n = samples.len;
    SEND(fd, "\033[?1049l\033[18;1H\n" OLD);
    sync_next(&t, n, RED, RED, 1);
    n = samples.len;
    began = sync_ms();
    SEND(fd, ON "\033[48;2;48;110;192m\033[9S" QUERY);
    sync_reply(&t, "\033[?2026;1$y");
    key(&t, KEY_PAGEUP, true, true);
    sync_hold(&t, n, began+45, RED, RED, 1);
    key(&t, KEY_X, false, true);
    sync_reply(&t, "x");
    sync_hold(&t, n, began+75, RED, RED, 1);
    SEND(fd, "\033[9S\033[2;1H" OFF);
    sync_next(&t, n, BLUE, BLUE, 2);

    // Repeated SET cannot keep the frame held. No reset, and no fd events
    // after the second query: the display loop must wake on the deadline.
    n = samples.len;
    began = sync_ms();
    SEND(fd, ON OLD QUERY);
    sync_reply(&t, "\033[?2026;1$y");
    sync_hold(&t, n, began+100, BLUE, BLUE, 2);
    SEND(fd, ON QUERY);
    sync_reply(&t, "\033[?2026;1$y");
    sync_next(&t, n, RED, RED, 1);
    int64_t expired_ms = sync_ms()-began;
    assert(expired_ms >= 175 && expired_ms < 285);
    SEND(fd, QUERY);
    sync_reply(&t, "\033[?2026;2$y");

    n = samples.len;
    SEND(fd, ON BLUE_TOP BLUE_BOTTOM QUERY);
    sync_reply(&t, "\033[?2026;1$y");
    struct wl_array states;
    wl_array_init(&states);
    xdg_toplevel_send_configure(t.top, WIDTH+CW, HEIGHT, &states);
    xdg_surface_send_configure(t.xdg, serial(&t));
    sync_next(&t, n, BLUE, BLUE, 2);
    assert(samples.frames[samples.len-1].width == WIDTH+CW);
    SEND(fd, QUERY);
    sync_reply(&t, "\033[?2026;2$y");

    // Canceled CSI, colon subparams and a marker inside OSC aren't mode
    // changes. Split DECSTR and RIS release real updates.
    SEND(fd, "\033[?2026\030h\033[?2026:1h\033]0;x2026h\007" QUERY);
    sync_reply(&t, "\033[?2026;2$y");
    n = samples.len;
    SEND(fd, "\033[?2026;25h" OLD QUERY);
    sync_reply(&t, "\033[?2026;1$y");
    SEND(fd, QUERY "\033[!");
    sync_reply(&t, "\033[?2026;1$y");
    SEND(fd, "p" QUERY);
    sync_reply(&t, "\033[?2026;2$y");
    sync_next(&t, n, RED, RED, 1);
    n = samples.len;
    SEND(fd, ON QUERY);
    sync_reply(&t, "\033[?2026;1$y");
    SEND(fd, "\033c" QUERY);
    sync_reply(&t, "\033[?2026;2$y");
    frame_after(&t, n);

    // More checkpoints than one pump can process, with no later write to
    // wake it for the user-space remainder. The tail query must still arrive.
    n = samples.len;
    SEND(fd, BLUE_TOP BLUE_BOTTOM ON OFF ON OFF ON OFF ON OFF ON OFF ON OFF ON OFF ON OFF ON OFF ON OLD QUERY);
    sync_reply(&t, "\033[?2026;1$y");
    sync_next(&t, n, BLUE, BLUE, 2);
    sync_hold(&t, n, sync_ms()+25, BLUE, BLUE, 2);
    n = samples.len;
    int64_t eof = sync_ms();
    SEND(fd, "\0");
    sync_next(&t, n, RED, RED, 1);
    assert(sync_ms()-eof < 150);
    SEND(fd, "\1");
    finish(&t, 7);
    close(fd);
    printf("DEC 2026: %u unwrapped split commit(s), %u coherent commits while held (including Jobs overlay); "
           "key ACK by %jd ms, missing-reset commit at %jd ms; wrapped page swap, scroll, reset/reopen, resize and EOF verified\n",
           control, held, (intmax_t)ack_ms, (intmax_t)expired_ms);
}
