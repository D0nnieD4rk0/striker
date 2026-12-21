// Real shell editors behind the private Wayland fixture. History is seeded
// with synthetic records in the private HOME/XDG tree, never the caller's.
static unsigned history_letters[] = {
    KEY_A, KEY_B, KEY_C, KEY_D, KEY_E, KEY_F, KEY_G, KEY_H, KEY_I, KEY_J, KEY_K, KEY_L, KEY_M,
    KEY_N, KEY_O, KEY_P, KEY_Q, KEY_R, KEY_S, KEY_T, KEY_U, KEY_V, KEY_W, KEY_X, KEY_Y, KEY_Z,
};
static void type_text(struct Test *t, const char *text)
{
    unsigned batch = 0;
    for (; *text; ++text) {
        if (*text >= 'a' && *text <= 'z') key(t, history_letters[*text-'a'], false, true);
        else if (*text >= 'A' && *text <= 'Z') key(t, history_letters[*text-'A'], true, true);
        else if (*text == ' ') key(t, KEY_SPACE, false, true);
        else if (*text == '.') key(t, KEY_DOT, false, true);
        else if (*text == '/') key(t, KEY_SLASH, false, true);
        else if (*text == '-') key(t, KEY_MINUS, false, true);
        else if (*text == '_') key(t, KEY_MINUS, true, true);
        else if (*text == '>') key(t, KEY_DOT, true, true);
        else if (*text == '|') key(t, KEY_BACKSLASH, true, true);
        else if (*text == ';') key(t, KEY_SEMICOLON, false, true);
        else if (*text == '+') key(t, KEY_EQUAL, true, true);
        else if (*text == '=') key(t, KEY_EQUAL, false, true);
        else if (*text == '\'') key(t, KEY_APOSTROPHE, false, true);
        else assert(false);
        if (++batch % 12 == 0) { tick(t); tick(t); }
    }
}
static void issue(struct Test *t, const char *text)
{
    type_text(t, text);
    key(t, KEY_ENTER, false, true);
}
static void await_history_file(struct Test *t, const char *path)
{
    for (int i = 0; i < 140 && t->process && !exists(path); ++i) tick(t);
    if (!exists(path)) fprintf(stderr, "Missing synthetic marker: %s\n", path);
    assert(t->process && exists(path));
}
static void history_chord(struct Test *t)
{
    key_mods(t, KEY_H, t->ctrl_mask | t->shift_mask, true);
}
static void await_history(struct Test *t, bool selected)
{
    for (int i = 0; i < 140 && t->process && !(t->history_frame && t->history_selected == selected); ++i) tick(t);
    if (!t->history_frame || t->history_selected != selected)
        fprintf(stderr, "History frame=%d selected=%d expected selected=%d\n", t->history_frame, t->history_selected, selected);
    assert(t->process && t->history_frame && t->history_selected == selected);
}
static void await_closed_history(struct Test *t)
{
    for (int i = 0; i < 140 && t->process && t->history_frame; ++i) tick(t);
    assert(t->process && !t->history_frame);
}
static void history_stayed(struct Test *t, int line)
{
    for (int i = 0; i < 18 && t->process; ++i) tick(t);
    if (!t->process || exists("leaked")) fprintf(stderr, "History fixture line %d: status=%d stray input=%d\n", line, t->status, exists("leaked"));
    assert(t->process && !exists("leaked"));
}
#define history_stayed(t) history_stayed((t), __LINE__)

static void verify_file(struct Test *t, const char *path, const char *expected)
{
    size_t size = strlen(expected);
    for (int i = 0; i < 120 && t->process; ++i) {
        char data[256];
        int fd = open(path, O_RDONLY);
        if (fd >= 0) {
            ssize_t n = read(fd, data, sizeof data);
            close(fd);
            if (n == (ssize_t)size && !memcmp(data, expected, size)) return;
        }
        tick(t);
    }
    fprintf(stderr, "Unexpected synthetic result in %s\n", path);
    assert(false);
}
static void populate(const char *path, bool fish, const char *const *entries, size_t count)
{
    FILE *f = fopen(path, "w");
    assert(f);
    for (size_t i = 0; i < count; ++i) {
        if (fish) {
            assert(fputs("- cmd: ", f) >= 0);
            for (const char *c = entries[i]; *c; ++c) {
                if (*c == '\n') assert(fputs("\\n", f) >= 0);
                else if (*c == '\\') assert(fputs("\\\\", f) >= 0);
                else assert(fputc(*c, f) != EOF);
            }
            assert(fprintf(f, "\n  when: %zu\n", i+1) > 0);
        } else assert(fprintf(f, "#%zu\n%s\n", 1000000000+i, entries[i]) > 0);
    }
    assert(fclose(f) == 0);
}
static void hide_no_history(struct Test *t)
{
    history_chord(t);
    await_history(t, false);
    history_stayed(t);
    assert(!t->history_selected);
    key(t, KEY_ESC, false, true);
    await_closed_history(t);
}
static void history_opt_out(char *client, const char *fontconfig, bool fish)
{
    unlink("configured");
    const char *prompt = fish ? "fish-prompt" : "bash-prompt";
    unlink(prompt);
    char *argv[] = {client, "-e", fish ? "/usr/bin/fish" : "/bin/bash", fish ? "--no-config" : "--norc", NULL};
    struct Test t = {.history = true, .fontconfig = fontconfig};
    start(&t, argv, NULL, false);
    history_stayed(&t);
    issue(&t, "touch configured");
    await_history_file(&t, "configured");
    history_stayed(&t);
    assert(!exists(prompt));
    hide_no_history(&t);
    issue(&t, "exit"); finish(&t, 0);
}
static void test_history(char *client, const char *fontconfig, bool fish, bool private)
{
    unlink("ready"); unlink("history-job-exited"); unlink("switched"); unlink("result"); unlink("cancelled");
    unlink("cancellexd"); unlink("disabled"); unlink("prefix"); unlink("second"); unlink("unsafe"); unlink("multi"); unlink("first"); unlink("other"); unlink("empty");
    const char *prompt = fish ? "fish-prompt" : "bash-prompt";
    unlink(prompt);
    const char *hist[257] = {
        "echo beyondlimit", "echo oldestkept",
        [253] = "printf 'first' >first #needle",
        "printf '%s %s' '中 \\ $' '\"literal\"' >second; : needle",
        "printf 'unsafe' >unsafe #needle\033[201~",
        "printf 'multi\\n' >multi #newlines\nprintf 'continued\\n' >>multi",
    };
    char filler[251][24];
    for (int i = 0; i < 251; ++i) {
        snprintf(filler[i], sizeof filler[i], "echo filler%d", i);
        hist[i+2] = filler[i];
    }
    const char *other[] = {"printf 'different' >other #other"};
    assert(setenv("INPUTRC", "/dev/null", 1) == 0);
    if (fish) {
        const char *data = getenv("XDG_DATA_HOME");
        assert(data && chdir(data) == 0);
        if (mkdir("fish", 0700) < 0) assert(errno == EEXIST);
        if (private) populate("fish/fish_history", true, hist, 257);
        else {
            populate("fish/synthetic_history", true, hist, 257);
            populate("fish/different_history", true, other, 1);
        }
        assert(chdir("..") == 0);
    } else {
        populate("synthetic", false, hist, 257);
        populate("different", false, other, 1);
        assert(setenv("HISTFILE", "synthetic", 1) == 0);
    }
    char *bash[] = {client, NULL};
    char *fish_argv[] = {client, "-e", "/usr/bin/fish", private ? "--private" : "--interactive", NULL};
    if (fish && !private) assert(setenv("fish_history", "synthetic", 1) == 0);
    else unsetenv("fish_history");
    struct Test t = {.history = true, .fontconfig = fontconfig};
    start(&t, fish ? fish_argv : bash, NULL, false);
    await_history_file(&t, prompt);
    history_stayed(&t);
    if (private) { hide_no_history(&t); issue(&t, "exit"); finish(&t, 0); return; }

    history_chord(&t); await_history(&t, true);
    type_text(&t, "oldestkept"); history_stayed(&t); assert(t.history_selected);
    for (size_t i = 0; i < strlen("oldestkept"); ++i) key(&t, KEY_BACKSPACE, false, true);
    type_text(&t, "beyondlimit"); history_stayed(&t); assert(!t.history_selected);
    key(&t, KEY_ESC, false, true); await_closed_history(&t);

    // An existing draft and cursor survive Escape unchanged.
    type_text(&t, "touch unwanted");
    key_mods(&t, KEY_BACKSPACE, t.ctrl_mask, true);
    type_text(&t, "cancelled");
    key(&t, KEY_LEFT, false, true);
    history_stayed(&t);
    history_chord(&t); await_history(&t, true);
    key(&t, KEY_DOWN, false, false);
    for (int i = 0; i < 100 && t.history_selection_y < 2; ++i) tick(&t);
    assert(t.history_selected && t.history_selection_y >= 2);
    wl_keyboard_send_key(t.keyboard, serial(&t), 0, KEY_DOWN, WL_KEYBOARD_KEY_STATE_RELEASED);
    key(&t, KEY_UP, false, false);
    for (int i = 0; i < 100 && t.history_selection_y != 0; ++i) tick(&t);
    assert(t.history_selected && t.history_selection_y == 0);
    key(&t, KEY_ESC, false, true); await_closed_history(&t);
    history_stayed(&t);
    wl_keyboard_send_key(t.keyboard, serial(&t), 0, KEY_UP, WL_KEYBOARD_KEY_STATE_RELEASED);
    key(&t, KEY_X, false, true);
    key(&t, KEY_ENTER, false, true);
    await_history_file(&t, "cancellexd"); unlink("cancellexd");
    assert(!exists("cancelled"));
    history_stayed(&t);

    // A filtered result is inserted *between* the draft prefix/suffix; no
    // command can run until another real Enter at the shell.
    type_text(&t, "touch prefix; ; touch result");
    key(&t, KEY_HOME, false, true);
    for (int i = 0; i < 14; ++i) key(&t, KEY_RIGHT, false, true);
    history_stayed(&t);
    history_chord(&t); await_history(&t, true);
    uint32_t before = t.history_query_ink;
    type_text(&t, "needle");
    history_stayed(&t);
    assert(t.history_selected && t.history_query_ink != before);
    key(&t, KEY_DOWN, false, true); history_stayed(&t); assert(t.history_selection_y == 1);
    key(&t, KEY_UP, false, true); history_stayed(&t); assert(t.history_selection_y == 0);
    key(&t, KEY_ENTER, false, false); await_closed_history(&t);
    history_stayed(&t);
    assert(!exists("first") && !exists("second") && !exists("unsafe") && !exists("prefix") && !exists("result"));
    wl_keyboard_send_key(t.keyboard, serial(&t), 0, KEY_ENTER, WL_KEYBOARD_KEY_STATE_RELEASED);
    key(&t, KEY_ENTER, false, true);
    await_history_file(&t, "second"); verify_file(&t, "second", "中 \\ $ \"literal\"");
    await_history_file(&t, "result");
    assert(exists("prefix") && !exists("unsafe") && !exists("first"));
    history_stayed(&t);

    history_chord(&t); await_history(&t, true);
    type_text(&t, "newlines"); history_stayed(&t);
    assert(t.history_selected);
    key(&t, KEY_ENTER, false, true); await_closed_history(&t);
    history_stayed(&t); assert(!exists("multi"));
    key(&t, KEY_ENTER, false, true);
    await_history_file(&t, "multi"); verify_file(&t, "multi", "multi\ncontinued\n");
    history_stayed(&t);

    history_chord(&t); await_history(&t, true);
    type_text(&t, "unsafe"); history_stayed(&t); assert(!t.history_selected);
    key(&t, KEY_ESC, false, true); await_closed_history(&t);
    history_chord(&t); await_history(&t, true);
    type_text(&t, "zzzzz"); history_stayed(&t); assert(!t.history_selected);
    key(&t, KEY_ESC, false, true); await_closed_history(&t);

    issue(&t, "./history-fixture job | cat"); await_history_file(&t, "ready");
    hide_no_history(&t);
    marker("exit-child"); await_history_file(&t, "history-job-exited"); history_stayed(&t);
    if (fish) issue(&t, "set -g fish_history different; touch switched");
    else issue(&t, "export HISTFILE=different; touch switched");
    await_history_file(&t, "switched"); history_stayed(&t);
    history_chord(&t); await_history(&t, true);
    type_text(&t, "needle"); history_stayed(&t); assert(!t.history_selected);
    for (size_t i = 0; i < strlen("needle"); ++i) key(&t, KEY_BACKSPACE, false, true);
    type_text(&t, "other"); history_stayed(&t); assert(t.history_selected);
    key(&t, KEY_ENTER, false, true); await_closed_history(&t); history_stayed(&t); assert(!exists("other"));
    key(&t, KEY_ENTER, false, true); await_history_file(&t, "other"); history_stayed(&t);
    if (fish) issue(&t, "set -g fish_history ''; touch disabled");
    else issue(&t, "set +o history; touch disabled");
    await_history_file(&t, "disabled"); unlink("disabled"); history_stayed(&t); hide_no_history(&t);
    if (!fish) {
        issue(&t, "set -o history; unset HISTFILE; touch disabled");
        await_history_file(&t, "disabled"); unlink("disabled"); history_stayed(&t); hide_no_history(&t);
        issue(&t, "touch empty; HISTFILE=empty");
        await_history_file(&t, "empty"); history_stayed(&t); hide_no_history(&t);
        populate("empty", false, other, 1);
        history_chord(&t); await_history(&t, true);
        key(&t, KEY_ESC, false, true); await_closed_history(&t);
    }
    issue(&t, "exit"); finish(&t, 0);
    history_opt_out(client, fontconfig, fish);
}
