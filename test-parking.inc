/* Shares the close suite's private compositor and deterministic keyboard. */
static void park_chord(struct Test *t)
{ key_mods(t, KEY_J, t->ctrl_mask | t->shift_mask, true); }

static pid_t launch(char *const argv[])
{
    pid_t pid = fork();
    assert(pid >= 0);
    if (!pid) { execv(argv[0], argv); _exit(127); }
    return pid;
}

static void assert_registry(unsigned expected, struct sockaddr_un *addr, char id[19])
{
    struct stat st;
    assert(stat("striker-jobs", &st) == 0 && st.st_uid == geteuid() && (st.st_mode & 0777) == 0700);
    DIR *d = opendir("striker-jobs");
    assert(d);
    unsigned count = 0;
    for (struct dirent *e; (e = readdir(d)); ) {
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
        assert(strlen(e->d_name) == 18 && !strncmp(e->d_name, "j-", 2));
        assert(fstatat(dirfd(d), e->d_name, &st, AT_SYMLINK_NOFOLLOW) == 0 &&
               st.st_uid == geteuid() && S_ISSOCK(st.st_mode) && (st.st_mode & 0777) == 0600);
        if (id) memcpy(id, e->d_name, 19);
        if (addr) {
            *addr = (struct sockaddr_un){.sun_family = AF_UNIX};
            int n = snprintf(addr->sun_path, sizeof addr->sun_path, "%s/striker-jobs/%.18s", getenv("XDG_RUNTIME_DIR"), e->d_name);
            assert(n > 0 && (size_t)n < sizeof addr->sun_path);
        }
        ++count;
    }
    closedir(d);
    assert(count == expected);
}

static void send_text(struct Test *t, const char *text)
{
    static const unsigned letters[] = {KEY_A,KEY_B,KEY_C,KEY_D,KEY_E,KEY_F,KEY_G,KEY_H,KEY_I,KEY_J,KEY_K,KEY_L,
        KEY_M,KEY_N,KEY_O,KEY_P,KEY_Q,KEY_R,KEY_S,KEY_T,KEY_U,KEY_V,KEY_W,KEY_X,KEY_Y,KEY_Z};
    for (; *text; ++text) {
        if (*text >= 'a' && *text <= 'z') key(t, letters[*text-'a'], false, true);
        else if (*text == ' ') key(t, KEY_SPACE, false, true);
        else if (*text == '>') key(t, KEY_DOT, true, true);
        else if (*text == '<') key(t, KEY_COMMA, true, true);
        else if (*text == '$') key(t, KEY_4, true, true);
        else if (*text == '/') key(t, KEY_SLASH, false, true);
        else if (*text == '.') key(t, KEY_DOT, false, true);
        else if (*text == '\'') key(t, KEY_APOSTROPHE, false, true);
        else if (*text == '-') key(t, KEY_MINUS, false, true);
        else if (*text == ';') key(t, KEY_SEMICOLON, false, true);
        else if (*text == '\n') key(t, KEY_ENTER, false, true);
        else assert(false);
    }
}

static void await_file(struct Test *root, const char *name)
{
    for (int i = 0; i < 250 && !exists(name); ++i) tick(root);
    if (!exists(name)) fprintf(stderr, "Parking fixture timed out at %s\n", name);
    assert(exists(name));
}

static struct Test *await_peer(struct Test *root, unsigned index)
{
    for (int i = 0; i < 250 && (peer_count <= index || peers[index].commits == 0); ++i) tick(root);
    if (peer_count <= index || !peers[index].top || !peers[index].commits)
        fprintf(stderr, "Parking: peer %u did not map (saw %u)\n", index, peer_count);
    assert(peer_count > index && peers[index].top && peers[index].commits);
    return &peers[index];
}

static void await_closed(struct Test *root, struct Test *t)
{
    for (int i = 0; i < 250 && t->top; ++i) tick(root);
    if (t->top) fprintf(stderr, "Parking: peer %td (gui=%d) did not close\n", t-peers, t->gui);
    assert(!t->top);
}

static void await_panel(struct Test *root, struct Test *t, bool visible)
{
    for (int i = 0; i < 250 && t->jobs_frame != visible; ++i) tick(root);
    assert(t->jobs_frame == visible);
}

static int64_t parking_ms(void)
{
    struct timespec now;
    assert(clock_gettime(CLOCK_MONOTONIC, &now) == 0);
    return now.tv_sec*1000LL+now.tv_nsec/1000000;
}

static int parking_connect(const struct sockaddr_un *addr, const char *message, size_t len)
{
    int fd = socket(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
    assert(fd >= 0 && connect(fd, (const struct sockaddr *)addr, sizeof *addr) == 0);
    if (len) assert(send(fd, message, len, MSG_NOSIGNAL) == (ssize_t)len);
    return fd;
}

static ssize_t parking_read(struct Test *root, int fd, char *out, size_t cap)
{
    for (int64_t until = parking_ms()+2000; parking_ms() < until; tick(root)) {
        ssize_t n = recv(fd, out, cap, MSG_TRUNC);
        if (n >= 0 || errno == ECONNRESET) return n;
        assert(errno == EAGAIN || errno == EINTR);
    }
    assert(!"Parking IPC timed out");
    return -1;
}

static int old_listener(char name[19], const char *real, char nibble)
{
    struct sockaddr_un addr = {.sun_family = AF_UNIX};
    memcpy(name, real, 19);
    name[17] = nibble;
    assert(snprintf(addr.sun_path, sizeof addr.sun_path, "striker-jobs/%s", name) > 0);
    int fd = socket(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
    assert(fd >= 0 && bind(fd, (struct sockaddr *)&addr, sizeof addr) == 0);
    assert(chmod(addr.sun_path, 0600) == 0 && listen(fd, 4) == 0);
    return fd;
}

static void resize_parking(struct Test *t, int w, int h)
{
    struct wl_array states;
    wl_array_init(&states);
    t->width = w;
    t->height = h;
    xdg_toplevel_send_configure(t->top, w, h, &states);
    xdg_surface_send_configure(t->xdg, serial(t));
}

static void test_shell_directory(struct Test *root, char *client, bool fish, bool removed, bool report)
{
    const char *files[] = {"gui-ready", "gui-primary-ready", "gui-primary", "gui-exit", "job-cwd/direct-cwd"};
    for (size_t i = 0; i < sizeof files/sizeof *files; ++i) unlink(files[i]);
    unsigned index = peer_count;
    char *args[] = {client, "--config-file", "park.toml", "-e", fish ? "/usr/bin/fish" : "/bin/bash",
                    fish ? "--no-config" : "--noprofile", fish ? "--private" : "--norc", NULL};
    assert(unsetenv("PARK_WITHOUT_OSC7") == 0);
    if (!report) assert(setenv("PARK_WITHOUT_OSC7", "1", 1) == 0);
    current = root->process = launch(args);
    struct Test *old = await_peer(root, index);
    focus(old);
    send_text(old, removed ? "cd gone-cwd; run-app\n" : "cd shell-cwd; run-app\n");
    struct Test *app = await_peer(root, index+1);
    await_file(root, "gui-ready");
    marker("gui-primary");
    await_file(root, "gui-primary-ready");
    for (int i = 0; i < 250 && strcmp(old->title, "Foreground fixture"); ++i) tick(root);
    assert(!strcmp(old->title, "Foreground fixture"));
    if (removed) assert(rmdir("gone-cwd") == 0);
    park_chord(old);
    await_panel(root, old, true);
    key(old, KEY_P, false, true);
    struct Test *fresh = await_peer(root, index+2);
    await_closed(root, old);
    assert_registry(1, NULL, NULL);
    focus(fresh);
    send_text(fresh, "pwd >check-cwd\n");
    const char *result = !removed ? "shell-cwd/check-cwd" : report ? "job-cwd/check-cwd" : "check-cwd";
    await_file(root, result);
    assert(unlink(result) == 0);
    marker("gui-exit");
    await_closed(root, app);
    xdg_toplevel_send_close(fresh->top);
    await_closed(root, fresh);
    int status;
    assert(waitpid(fresh->peer_pid, &status, 0) == fresh->peer_pid && WIFEXITED(status) && WEXITSTATUS(status) == 0);
    struct sockaddr_un addr;
    char id[19];
    assert_registry(1, &addr, id);
    int resume = parking_connect(&addr, "J", 1);
    char answer;
    assert(parking_read(root, resume, &answer, 1) == 1 && answer == 'J');
    close(resume);
    assert(old->top);
    await_closed(root, app);
    focus(old);
    send_text(old, "exit\n");
    await_closed(root, old);
    exit_as(root, 0);
    assert_registry(0, NULL, NULL);
    wl_display_destroy_clients(root->display);
    peer_count = 0;
}

static void test_shell_park(struct Test *root, char *client, bool short_job)
{
    char *args[] = {client, "--config-file", "park.toml", "-e", "/bin/bash", "--noprofile", "--norc", NULL};
    current = root->process = launch(args);
    struct Test *old = await_peer(root, 0);
    focus(old);
    send_text(old, "cd shell-cwd; echo $$ >original-shell\n");
    await_file(root, "shell-cwd/original-shell");
    if (short_job) {
        // Keep a just-launched foreground command alive until Park has spawned
        // the replacement, but hold its first frame until the shell is back.
        send_text(old, "/bin/sh -c 'echo ready >short-ready; read line <../short-job'; echo back >short-back\n");
        await_file(root, "shell-cwd/short-ready");
        xdg_toplevel_send_close(old->top);
        await_panel(root, old, true);
    } else {
        // This complete command is still a draft; only the user's Enter after
        // resume may execute it. Its output identifies the original shell.
        send_text(old, "echo $$ >resumed-shell");
        park_chord(old);
        await_panel(root, old, true);
        assert(old->parked_panel && old->job_current_ink > 0);
        // The initial list reply invalidates picker click/key frame gating.
        // Let that redraw settle before the one physical Park keypress.
        for (int i = 0; i < 10; ++i) tick(root);
    }
    assert(!old->hint);
    root->hold_frame = true;
    key(old, KEY_P, false, true);
    struct Test *fresh = await_peer(root, 1);
    assert(fresh->frame && old->top && !exists("shell-cwd/resumed-shell"));
    if (short_job) {
        int pipe = -1;
        for (int i = 0; i < 250; ++i) {
            pipe = open("short-job", O_WRONLY | O_NONBLOCK);
            if (pipe >= 0) break;
            assert(errno == ENXIO);
            tick(root);
        }
        assert(pipe >= 0 && write(pipe, "\n", 1) == 1 && close(pipe) == 0);
        await_file(root, "shell-cwd/short-back");
    }
    wl_callback_send_done(fresh->frame, fresh->commits);
    wl_resource_destroy(fresh->frame);
    fresh->frame = NULL;
    fresh->hold_frame = root->hold_frame = false;
    await_closed(root, old);
    struct sockaddr_un addr;
    assert_registry(1, &addr, NULL);
    if (!short_job) {
        int probe = parking_connect(&addr, "L", 1);
        char label[ST_JOB_LABEL+1];
        const char expected[] = "LInteractive shell";
        assert(parking_read(root, probe, label, sizeof label) == sizeof expected-1 &&
               !memcmp(label, expected, sizeof expected-1));
        close(probe);
    }
    focus(fresh);
    send_text(fresh, "pwd >manual-cwd\n");
    const char *replacement_cwd = short_job ? "shell-cwd/manual-cwd" : "manual-cwd";
    await_file(root, replacement_cwd);
    assert(!exists("shell-cwd/resumed-shell"));
    park_chord(fresh);
    for (int i = 0; i < 250 && fresh->job_selected != 0; ++i) tick(root);
    assert(fresh->parked_panel && fresh->job_selected == 0);
    unsigned prior = old->commits;
    key(fresh, KEY_ENTER, false, true);
    for (int i = 0; i < 250 && (!old->top || old->commits == prior); ++i) tick(root);
    assert(old->top && old->commits > prior && !old->hint);
    assert_registry(0, NULL, NULL);
    focus(old);
    if (short_job) send_text(old, "echo $$ >resumed-shell\n");
    else key(old, KEY_ENTER, false, true);
    await_file(root, "shell-cwd/resumed-shell");
    long before, after;
    FILE *first = fopen("shell-cwd/original-shell", "r"), *second = fopen("shell-cwd/resumed-shell", "r");
    assert(first && second && fscanf(first, "%ld", &before) == 1 && fscanf(second, "%ld", &after) == 1 && before == after);
    assert(fclose(first) == 0 && fclose(second) == 0);
    xdg_toplevel_send_close(old->top); // Idle close must still bypass the guard.
    await_closed(root, old);
    exit_as(root, 0);
    key(fresh, KEY_ESC, false, true);
    await_panel(root, fresh, false);
    xdg_toplevel_send_close(fresh->top);
    await_closed(root, fresh);
    int status;
    assert(waitpid(fresh->peer_pid, &status, 0) == fresh->peer_pid && WIFEXITED(status) && WEXITSTATUS(status) == 0);
    assert(unlink("shell-cwd/original-shell") == 0 && unlink("shell-cwd/resumed-shell") == 0 &&
           unlink(replacement_cwd) == 0);
    wl_display_destroy_clients(root->display);
    peer_count = 0;
}

static void test_parking(char *client, const char *gui, bool decorated)
{
    // Detached replacement is adopted here, not by init. All clients use
    // the private socket and the test target's fresh environment.
    assert(prctl(PR_SET_CHILD_SUBREAPER, 1) == 0);
    assert(mkdir("job-cwd", 0700) == 0 && mkdir("shell-cwd", 0700) == 0);
    assert(setenv("PARK_GUI_TEST", gui, 1) == 0);
    FILE *conf = fopen("park.toml", "w");
    assert(conf);
    if (decorated) assert(fputs("[window]\ndecorations = 'auto'\n", conf) >= 0);
    assert(fclose(conf) == 0);
    struct Test root = {.parking = true};
    root.display = wl_display_create();
    assert(root.display && wl_display_add_socket(root.display, "striker-close") == 0);
    assert(wl_display_init_shm(root.display) == 0);
    assert(wl_global_create(root.display, &wl_compositor_interface, 4, &root, bind_compositor));
    assert(wl_global_create(root.display, &xdg_wm_base_interface, 1, &root, bind_wm));
    if (decorated) assert(wl_global_create(root.display, &zxdg_decoration_manager_v1_interface, 1, &root, bind_decoration));
    assert(wl_global_create(root.display, &wl_seat_interface, 5, &root, bind_seat));
    assert(wl_global_create(root.display, &wl_data_device_manager_interface, 2, &root, bind_clipboard));
    assert(wl_global_create(root.display, &zwp_linux_dmabuf_v1_interface, 3, &root, bind_dmabuf));
    char *original[] = {client, "--config-file", "park.toml", "-e", "/bin/bash", "--noprofile", "--norc", NULL};
    // An isolated one-shot hook starts the actual graphical application in bash.
    assert(setenv("PROMPT_COMMAND", "unset PROMPT_COMMAND; if [ ! -e \"$HOME/gui-launched\" ]; then : >\"$HOME/gui-launched\"; cd shell-cwd && \"$PARK_GUI_TEST\" visible --password fake-value --api-token=fake-token; fi", 1) == 0);
    current = root.process = launch(original);
    struct Test *old = await_peer(&root, 0);
    struct Test *app = await_peer(&root, 1);
    assert(app->gui && app->peer_pid != old->peer_pid);
    if (decorated) assert(old->decorations == 1 && old->min_width >= 312 && old->min_height >= 132 && !app->decorations);
    struct wl_client *initial_app = app->peer;
    struct wl_resource *initial_app_top = app->top;
    await_file(&root, "gui-ready");
    unsetenv("PROMPT_COMMAND");
    focus(old);
    assert_registry(0, NULL, NULL);
    for (int i = 0; i < 295; ++i) tick(&root);
    assert(!old->hint);
    assert(old->titles == 2 && !strcmp(old->title, "test-park-gui"));
    park_chord(old);
    await_panel(&root, old, true);
    key(old, KEY_ESC, false, true);
    await_panel(&root, old, false);
    assert(old->top && peer_count == 2 && !exists("gui-input"));
    int64_t primary_at = parking_ms();
    marker("gui-primary");
    await_file(&root, "gui-primary-ready");
    while (!old->hint && parking_ms()-primary_at < 6000) tick(&root);
    int64_t hint_at = parking_ms();
    assert(old->hint && hint_at-primary_at >= 3900 && old->titles == 3 && !strcmp(old->title, "Foreground fixture"));
    while (parking_ms()-hint_at < 12000) {
        tick(&root);
        int64_t elapsed = parking_ms()-hint_at;
        if (elapsed < 9700) assert(old->hint);
        if (elapsed > 10600) assert(!old->hint);
    }
    // Published copy still owns its compositor source after unmapping.
    click(old, 10, 15, 1);
    click(old, 45, 15, 0);
    key_mods(old, KEY_C, old->ctrl_mask | old->shift_mask, true);
    for (int i = 0; i < 250 && !old->source; ++i) tick(&root);
    assert(old->source);
    const char *mimes[] = {"text/plain", NULL};
    old->paste_writer = -1;
    offer_selection(old, mimes, "text/plain");
    paste_chord(old, true);
    for (int i = 0; i < 250 && old->paste_writer < 0; ++i) tick(&root);
    assert(old->paste_writer >= 0);
    park_chord(old); // Must neither open Jobs nor cancel the async read.
    for (int i = 0; i < 15; ++i) tick(&root);
    assert(!old->jobs_frame);
    // WM close -> Keep preserves an in-flight paste for an eligible job. No input used to decline the modal reaches the app.
    xdg_toplevel_send_close(old->top);
    await_panel(&root, old, true);
    key(old, KEY_P, false, true); // Cannot park until the original paste is done.
    for (int i = 0; i < 15; ++i) tick(&root);
    assert(peer_count == 2 && old->top);
    fill_paste(old, "z", 1);
    close_paste(old);
    await_file(&root, "gui-pasted");
    key(old, KEY_ESC, false, true);
    await_panel(&root, old, false);
    assert(old->top && !exists("gui-input"));
    park_chord(old);
    await_panel(&root, old, true);
    assert(old->parked_panel && old->job_current_ink > 0);
    // Force replacement startup failure using the explicitly named config.
    assert(rename("park.toml", "park.saved") == 0);
    key(old, KEY_P, false, true);
    for (int i = 0; i < 60; ++i) tick(&root);
    assert(old->top && peer_count == 2);
    assert_registry(0, NULL, NULL);
    assert(rename("park.saved", "park.toml") == 0);
    key(old, KEY_P, false, true);
    struct Test *fresh = await_peer(&root, 2);
    await_closed(&root, old);
    assert(old->peer && app->peer == initial_app && app->top == initial_app_top);
    if (decorated) assert(fresh->decorations == 1);
    assert_registry(1, NULL, NULL);
    int copy = receive(old);
    char clip[16];
    size_t copied = read_clip(&root, copy, clip, sizeof clip);
    assert(copied == 4 && !memcmp(clip, "CLIP", 4));
    focus(fresh);
    send_text(fresh, "pwd >fresh-cwd\n");
    for (int i = 0; i < 250 && !exists("shell-cwd/fresh-cwd") && !exists("job-cwd/fresh-cwd") && !exists("fresh-cwd"); ++i) tick(&root);
    assert(!exists("job-cwd/fresh-cwd") && "replacement followed the foreground application's OSC 7");
    assert(!exists("fresh-cwd") && "replacement stayed in Striker's launch directory");
    assert(exists("shell-cwd/fresh-cwd"));
    FILE *where = fopen("shell-cwd/fresh-cwd", "r");
    char path[PATH_MAX], want[PATH_MAX];
    assert(where && fgets(path, sizeof path, where) && fclose(where) == 0);
    int len = snprintf(want, sizeof want, "%s/shell-cwd\n", getenv("XDG_RUNTIME_DIR"));
    assert(len > 0 && (size_t)len < sizeof want && !strcmp(path, want));
    assert(!fresh->hint && !exists("gui-input"));
    xdg_toplevel_send_close(fresh->top);
    await_closed(&root, fresh);
    assert(!old->top && !fresh->top && app->top == initial_app_top);
    unsigned app_commits = app->commits;
    unsigned old_commits = old->commits;
    marker("gui-emit");
    await_file(&root, "gui-emitted");
    assert(app->peer == initial_app && app->top == initial_app_top && app->commits > app_commits);
    assert(!old->top && old->commits == old_commits && old->titles == 3);
    char *reopen[] = {client, NULL};
    pid_t reopened = launch(reopen);
    struct Test *later = await_peer(&root, 3);
    assert(!later->hint);
    if (decorated) assert(!later->decorations);
    focus(later);
    struct sockaddr_un stale = {.sun_family = AF_UNIX, .sun_path = "striker-jobs/j-0000000000000001"};
    struct sockaddr_un addr;
    char real_id[19], reply[ST_JOB_LABEL+1];
    assert_registry(1, &addr, real_id);
    int dead = socket(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0);
    assert(dead >= 0 && bind(dead, (struct sockaddr *)&stale, sizeof stale) == 0);
    assert(chmod(stale.sun_path, 0600) == 0 && close(dead) == 0);
    int probe = parking_connect(&addr, "L", 1);
    const char label[] = "Ltest-park-gui visible --password *** --api-token=***";
    ssize_t len_label = parking_read(&root, probe, reply, sizeof reply);
    assert(len_label == sizeof label-1 && !memcmp(reply, label, sizeof label-1));
    close(probe);
    assert(!old->top && app->top == initial_app_top);
    probe = parking_connect(&addr, "LJ", 2);
    assert(parking_read(&root, probe, reply, sizeof reply) <= 0 && !old->top);
    close(probe);
    probe = parking_connect(&addr, NULL, 0);
    assert(parking_read(&root, probe, reply, sizeof reply) <= 0 && !old->top);
    close(probe);
    resize_parking(later, 446, 180);
    for (int i = 0; i < 250 && later->job_rows != 2; ++i) tick(&root);
    assert(later->job_rows == 2);
    const char *hex = "0123456789abcdef";
    int legacy[10], before = 0, nlegacy = 0;
    char names[10][19];
    int digit = (int)(strchr(hex, real_id[17])-hex);
    char base_id[19];
    memcpy(base_id, real_id, sizeof base_id);
    if (digit < 2 && memcmp(real_id+2, "000000000000000", 15)) {
        for (int i = 16; i >= 2; --i) {
            if (base_id[i] == '0') { base_id[i] = 'f'; continue; }
            base_id[i] = hex[strchr(hex, base_id[i])-hex-1];
            break;
        }
    }
    int start = digit > 10 ? digit-10 : 0;
    for (int i = start; i < start+11 && nlegacy < 10; ++i) {
        if (!memcmp(base_id, real_id, 17) && i == digit) continue;
        legacy[nlegacy] = old_listener(names[nlegacy], base_id, hex[i]);
        before += strcmp(names[nlegacy], real_id) < 0;
        ++nlegacy;
    }
    assert(nlegacy == 10 && !old->top);
    park_chord(later);
    for (int i = 0; i < 250 && later->job_selected != 0; ++i) tick(&root);
    assert(!exists(stale.sun_path) && later->parked_panel && later->job_selected == 0 && !old->top);
    for (int i = 0; i < nlegacy; ++i) {
        int fd = accept4(legacy[i], NULL, NULL, SOCK_CLOEXEC | SOCK_NONBLOCK);
        assert(fd >= 0 && recv(fd, reply, sizeof reply, MSG_TRUNC) == 1 && reply[0] == 'L');
        close(fd);
    }
    key(later, KEY_DOWN, false, true);
    for (int i = 0; i < 250 && later->job_selected != 1; ++i) tick(&root);
    assert(later->job_selected == 1);
    key(later, KEY_UP, false, true);
    for (int i = 0; i < 250 && later->job_selected != 0; ++i) tick(&root);
    assert(later->job_selected == 0);
    int wanted_first = before ? before-1 : 0;
    for (int i = 0; i < wanted_first; ++i) {
        int way = WL_POINTER_AXIS_VERTICAL_SCROLL;
        wl_pointer_send_axis_source(later->pointer, WL_POINTER_AXIS_SOURCE_WHEEL);
        wl_pointer_send_axis_discrete(later->pointer, way, 1);
        wl_pointer_send_axis(later->pointer, 0, way, wl_fixed_from_int(10));
        wl_pointer_send_frame(later->pointer);
    }
    unsigned scrolled = later->commits;
    if (wanted_first) for (int i = 0; i < 250 && later->commits == scrolled; ++i) tick(&root);
    int row = before-wanted_first;
    int x = later->job_first_x+2, y = later->job_first_y+row*25;
    click(later, x, y, 1);
    click(later, x, later->job_first_y+(1-row)*25, 0);
    for (int i = 0; i < 8; ++i) tick(&root);
    assert(!old->top);
    click(later, x, y, 1);
    click(later, x, y, 0);
    for (int i = 0; i < 250 && !old->top; ++i) tick(&root);
    assert(old->top && old->titles == 4 && !strcmp(old->title, "Hidden fixture"));
    // The fresh surface is not configured yet: a concurrent request may
    // connect but cannot acquire a second window or get a success reply.
    int contender = socket(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
    assert(contender >= 0 && connect(contender, (struct sockaddr *)&addr, sizeof addr) == 0 && send(contender, "J", 1, 0) == 1);
    for (int i = 0; i < 250 && !old->hidden_ink; ++i) tick(&root);
    assert(old->hidden_ink && old->commits > old_commits && app->top == initial_app_top);
    if (decorated) assert(old->decorations == 2);
    char answer;
    ssize_t rival = recv(contender, &answer, 1, 0);
    assert(rival == 0 || (rival < 0 && errno == ECONNRESET));
    close(contender);
    assert_registry(10, NULL, NULL);
    for (int i = 0; i < nlegacy; ++i) {
        int fd = accept4(legacy[i], NULL, NULL, SOCK_CLOEXEC | SOCK_NONBLOCK);
        if (fd >= 0) {
            assert(recv(fd, reply, sizeof reply, MSG_TRUNC) == 1 && reply[0] == 'L');
            close(fd);
        } else { assert(errno == EAGAIN); }
        char name[64];
        assert(snprintf(name, sizeof name, "striker-jobs/%s", names[i]) > 0);
        assert(close(legacy[i]) == 0 && unlink(name) == 0);
    }
    assert_registry(0, NULL, NULL);
    resize_parking(old, 716, 416);
    unsigned n = old->commits;
    for (int i = 0; i < 250 && old->commits <= n; ++i) tick(&root);
    assert(old->commits > n);
    assert(!old->hint);
    focus(old);
    key(old, KEY_X, false, true);
    await_file(&root, "gui-resumed");
    assert(!exists("gui-input"));
    marker("gui-exit");
    await_closed(&root, app);
    // The shell must actually have reclaimed the slave, not merely received
    // its child's Wayland disconnect. A shell command is the synchronization.
    send_text(old, "pwd >original-prompt\n");
    await_file(&root, "shell-cwd/original-prompt");
    xdg_toplevel_send_close(old->top);
    await_closed(&root, old);
    key(later, KEY_ESC, false, true);
    await_panel(&root, later, false);
    xdg_toplevel_send_close(later->top);
    await_closed(&root, later);
    exit_as(&root, 0);
    int status;
    assert(waitpid(reopened, &status, 0) == reopened && WIFEXITED(status) && WEXITSTATUS(status) == 0);
    assert(waitpid(fresh->peer_pid, &status, 0) == fresh->peer_pid && WIFEXITED(status) && WEXITSTATUS(status) == 0);

    // Direct -e GUI: opt in from WM Close, then verify a child exiting while
    // hidden retires its endpoint. No shell process keeps this PTY alive.
    assert(unlink("gui-ready") == 0 && unlink("gui-primary") == 0 && unlink("gui-primary-ready") == 0 &&
           unlink("gui-exit") == 0 && unlink("gui-emit") == 0);
    char *direct[] = {client, "--config-file", "park.toml", "-e", (char *)gui, "synthetic-argv", NULL};
    current = root.process = launch(direct);
    struct Test *program = await_peer(&root, 4);
    struct Test *direct_app = await_peer(&root, 5);
    assert(direct_app->gui);
    await_file(&root, "gui-ready");
    focus(program);
    xdg_toplevel_send_close(program->top);
    await_panel(&root, program, true);
    // Close's third button is below the established Keep/Quit boxes.
    click(program, 435, 235, 1);
    click(program, 435, 235, 0);
    struct Test *direct_fresh = await_peer(&root, 6);
    await_closed(&root, program);
    assert_registry(1, NULL, NULL);
    struct sockaddr_un direct_addr;
    assert_registry(1, &direct_addr, NULL);
    int alt_label = parking_connect(&direct_addr, "L", 1);
    const char basename[] = "Ltest-park-gui";
    assert(parking_read(&root, alt_label, reply, sizeof reply) == sizeof basename-1 &&
           !memcmp(reply, basename, sizeof basename-1));
    close(alt_label);
    focus(direct_fresh);
    park_chord(direct_fresh);
    for (int i = 0; i < 250 && direct_fresh->job_selected != 0; ++i) tick(&root);
    assert(direct_fresh->parked_panel && direct_fresh->job_selected == 0);
    unsigned prior = program->commits;
    key(direct_fresh, KEY_ENTER, false, true);
    for (int i = 0; i < 250 && (!program->top || program->commits == prior); ++i) tick(&root);
    assert(program->top && program->commits > prior && program->hidden_ink && direct_app->top);
    assert_registry(0, NULL, NULL);
    await_panel(&root, direct_fresh, true);
    key(direct_fresh, KEY_ESC, false, true);
    await_panel(&root, direct_fresh, false);
    xdg_toplevel_send_close(direct_fresh->top);
    await_closed(&root, direct_fresh);
    assert(waitpid(direct_fresh->peer_pid, &status, 0) == direct_fresh->peer_pid && WIFEXITED(status) && WEXITSTATUS(status) == 0);
    assert(!exists("gui-input"));
    marker("gui-probe-mouse");
    focus(program);
    click(program, 45, 45, 1);
    click(program, 45, 45, 0);
    await_file(&root, "gui-mouse-resumed");
    assert(unlink("gui-probe-mouse") == 0);
    marker("gui-primary");
    await_file(&root, "gui-primary-ready");
    park_chord(program);
    await_panel(&root, program, true);
    assert(program->parked_panel && program->job_current_ink > 0 && !exists("gui-input"));
    key(program, KEY_P, false, true);
    struct Test *last_fresh = await_peer(&root, 7);
    await_closed(&root, program);
    assert_registry(1, NULL, NULL);
    focus(last_fresh);
    send_text(last_fresh, "pwd >direct-cwd\n");
    await_file(&root, "job-cwd/direct-cwd");
    marker("gui-exit");
    await_closed(&root, direct_app);
    exit_as(&root, 0);
    assert_registry(0, NULL, NULL);
    xdg_toplevel_send_close(last_fresh->top);
    await_closed(&root, last_fresh);
    assert(waitpid(last_fresh->peer_pid, &status, 0) == last_fresh->peer_pid && WIFEXITED(status) && WEXITSTATUS(status) == 0);
    wl_display_destroy_clients(root.display);
    peer_count = 0;
    if (!decorated) {
        test_shell_park(&root, client, false);
        assert(mkfifo("short-job", 0600) == 0);
        test_shell_park(&root, client, true);
        puts("Parking: idle draft, short foreground exit during startup, replacement cwd, and ordinary idle close verified");
        assert(symlink(gui, "run-app") == 0);
        const char *path = getenv("PATH"), *scratch = getenv("XDG_RUNTIME_DIR");
        char fixture_path[PATH_MAX];
        int n = snprintf(fixture_path, sizeof fixture_path, "%s:%s", scratch, path);
        assert(n > 0 && (size_t)n < sizeof fixture_path && setenv("PATH", fixture_path, 1) == 0);
        test_shell_directory(&root, client, access("/usr/bin/fish", X_OK) == 0, false, false);
        for (int report = 0; report <= 1; ++report) {
            assert(mkdir("gone-cwd", 0700) == 0);
            test_shell_directory(&root, client, false, true, report);
        }
    }
    wl_display_destroy(root.display);
}
