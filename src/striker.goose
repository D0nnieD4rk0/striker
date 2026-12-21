import os;
import jobs;
import history;

const columns = 64;
const rows = 18;
const slots = 3;
const paper_rgb = 0x182838 as u32;
const default_opacity = 128 as u32;
const default_lines_per_tick = 3 as i32;
const default_history = 2000 as i32;
const default_paper = (default_opacity << 24) | paper_rgb;
const typing_off = 0 as i32;
const typing_bounce = 1 as i32;
const typing_pop = 2 as i32;
const typing_fade = 3 as i32;
const bounce_ns = 220_000_000;
const pop_fade_ns = 140_000_000;
const echo_ns = 120_000_000;
const cursor_neovide = 1 as i32;
const cursor_weak = 0 as i32;
const cursor_medium = 1 as i32;
const cursor_strong = 2 as i32;
const cursor_underline = 0 as i32;
const cursor_block = 1 as i32;
const cursor_beam = 2 as i32;
const notice_interval_ns = 2_000_000_000;
const notice_backoff_ns = 10_000_000_000;
const escape = 0xff1b as u32; // XKB_KEY_Escape
const shift = 1 as u32; // VTERM_MOD_SHIFT
const ctrl = 4 as u32; // VTERM_MOD_CTRL
const alt_or_ctrl = 6 as u32; // VTERM_MOD_ALT | VTERM_MOD_CTRL
const cell_w = 10;
const cell_h = 2*cell_w;
const min_cell_w = 6;
const max_cell_w = 20;
const default_font_size = 12.0 as f32;
const font_style_shift = 3;
const font_styles = 4;
const config_poll_ms = 250;
const config_error_ns = 5_000_000_000;
const render_commit_fonts = -3;
const render_discard_fonts = -4;
const render_prepare_fonts = -5;
const config_ready = 1;
const config_stale = 2;
const padding = 8;
const default_padding = Padding { x: padding, y: padding };
const initial_size = Size { width: columns*cell_w+2*padding, height: rows*cell_h+2*padding };
const fixed = 256; // Wayland surface coordinates have eight fractional bits.
const input_key = 0;
const input_wheel = 1;
const input_axis = 2;
const input_axis_stop = 3;
const input_pointer_reset = 4;
const input_close = 5;
const input_button_down = 6;
const input_button_up = 7;
const input_motion = 8;
const route_local = 1;
const route_app = 2;
const route_ignore = 3;
const mouse_drag = 2; // VTERM_PROP_MOUSE_DRAG; MOVE (3) also reports hover.
const mouse_move = 3;
const select_paper = 0xff365c84;
const clip_limit = 8*1024*1024;
const guard_w = 312;
const guard_h = 132;
const guard_margin = 8;
const guard_job = 1;
const guard_program = 2;
const guard_unknown = 3;
const prompt_jobs = 4;
const prompt_history = 5;
const fg_exited = -2;
const fg_shell = 0;
const fg_job = 1;
const burst_bytes = 524288;
const sample_x = 18;
const sample_y = 10;
const sample_w = 24*cell_w;
const sample_h = 5*cell_h;

// libvterm supplies a base plus up to five marks. Width 0 is a trailing cell.
struct Cell { glyph: u32, fg: u32, bg: u32, flags: u32, width: u32, marks: u32[5] }
struct Paint { glyph: u32, ink: u32, paper: u32, rise: f32, scale: f32 = 1.0, width: u8, style: u8, reserved: u16, marks: u32[5] }
struct Dma { fd: i32, format: u32, stride: u32, offset: u32, hi: u32, lo: u32 }
struct Probe {
    clear: u32, default_bg: u32, ansi_bg: u32, truecolor_bg: u32, reverse_bg: u32,
    truecolor_ink: u32, reverse_ink: u32, concealed_diff: u32,
    ink: u32, edges: u32, ack_ink: u32, echo_y: u32, echo_pixels: u32, echo_alpha: u32,
}
struct Size { width: i32, height: i32 }
struct Padding { x: i32, y: i32 }
struct Grid { size: Size, cols: i32, rows: i32, cell: Size, inset: Padding }
struct Key { sym: u32, ch: u32, mods: u32 }
struct Input { key: Key, kind: i32, x: i32, y: i32, delta: i64, serial: u32 = 0, time: u32 = 0,
               button: i32 = 0, buttons: u32 = 0, physical: u32 = 0, selection_epoch: u32 = 0 }
struct Terminal { end: i64, history: i32, alternate: i32, mouse: i32, epoch: u32, mouse_epoch: u32,
                  edit_epoch: u32, edit_placed: i32, cursor_shape: i32, cursor_epoch: u32 }
struct Theme { fg: u32, bg: u32, palette: u32[256] }
struct FontFace { family: u8[256], style: u8[256] }
struct FontSettings { size: f32 = default_font_size, faces: FontFace[font_styles] }
struct RenderFont { settings: FontSettings, base_width: i32, strict_path: i32, path: u8[] }
struct Config {
    opacity: u32, typing_animation: i32, notifications: i32, lines_per_tick: i32, copy_on_select: i32,
    cursor_animation: i32, cursor_animation_strength: i32, cursor_shape: i32, padding: Padding,
    font_path: u8[4096], font: FontSettings, theme: Theme, history: i32, decorations: i32,
}
struct ConfigReport { path: u8[512], message: u8[768], line: i32, column: i32, font_lines: i32[font_styles+1] }
struct FontError { slot: i32, message: u8[768] }
struct ConfigCheck { stop: bool, accept: bool, validate: bool }
struct ConfigVerdict { status: i32 }
struct ConfigLoaded { changed: bool, ok: bool, config: Config, report: ConfigReport }
struct PrepareFont { font: RenderFont }
struct PreparedFont { ok: bool, error: FontError }
enum ReloadPhase { Idle, Reading, AwaitFont, Font, Ready, Validating, FinishFont }
struct Reload {
    worker: i64 = -1, phase: ReloadPhase, next: i64, active: Config, candidate: ConfigLoaded, accepted: bool,
}
struct Notice { title: u8[129], body: u8[1025] }
struct NoticeJob { send: bool, notice: Notice }
struct NoticeDone { retry_at: i64 }
struct Notifier { enabled: bool, worker: i64 = -1, busy: bool, next: i64 }
struct Overlay { x: i32, y: i32, w: i32, h: i32, color: u32, glyph: u32, cells: i32 = 0 }
struct Rect { x: i32, y: i32, w: i32, h: i32 }
struct GuardLayout { x: i32, y: i32, scale: i32 }
struct Cursor { x: i32, y: i32, w: i32, h: i32, filled: i32, trail_alpha: i32, corners: f32[8] }
struct CursorPreset { duration: i64, alpha: i32, limit_x: i32, limit_y: i32, jump_x: i32, jump_y: i32, stagger: f32 }
struct CursorMotion { target: Cursor, from: f32[8], at: i64 }
struct Job {
    slot: i32, grid: Grid, cursor: Cursor, revision: i32, reexport: i32, paper: u32,
    cells: Paint[], prompt_serial: i32, overlay: Overlay[], reset_targets: bool, zoom_serial: i32,
}
struct Done { slot: i32, revision: i32, dma: Dma, prompt_serial: i32, zoom_serial: i32 }
struct RenderReady { }
struct Pixels { probe: Probe, at: i64, values: u32[>..] }
struct Stalling { at: i64 }
struct Stamp { glyph: u32, width: u32, marks: u32[5], at: i64 }
struct EchoKey { glyph: u32, width: i32, before: u32, before_ink: u32, marks: u32[5] }
struct Echo { keys: EchoKey[..16], start: i32, end: i32, deadline: i64 }
// Inclusive cell intervals, in absolute row order (history and live share one space).
struct Span { lo: i64, hi: i64 }
struct Selection {
    active: bool, dragging: bool, moved: bool, clicks: i32,
    x: i32, y: i32, at: u32, point: i64, anchor: Span, range: Span,
}
enum PasteMode { Plain, Bracketed }
struct PasteTarget { group: i32, bracketed: i32, screen_epoch: u32, paste_epoch: u32, iflag: u32, lflag: u32 }
// Zero term means idle. Bind bytes to the PTY and its foreground context
// before asking the compositor; never infer their destination at completion.
struct PendingPaste { term: u64, target: PasteTarget }
const search_bytes = 256;
struct SearchHit { row: i64, last: i64, at: i64, skip: i64, lo: i32 = -1, hi: i32 }
struct SearchCell { at: i64, row: i64, col: i32, width: i32 }
struct Search {
    active: bool, backward: bool, origin_live: bool, pending: bool, scan_back: bool, manual_scroll: bool,
    origin: i64, origin_col: i32, hit: SearchHit, query: u8[..search_bytes], folded: u8[..2*search_bytes],
}
root struct Session {
    grid: Grid, padding: Padding = default_padding, base_cell_width: i32 = cell_w,
    fixture: bool, cursor: i32, edit_cursor: i32 = -1, revision: i32, slot_revision: i32[slots],
    busy: bool[slots], outstanding: bool, draw_slot: i32, dirty: bool, eof: bool, render_starting: bool,
    terminal: Terminal, sync_due: i64, scroll: i32, scroll_col: i32, scroll_request: i32 = -1,
    wheel_rest: i64, axis_rest: i64, scroll_trace: bool,
    lines_per_tick: i32 = default_lines_per_tick,
    cells: Cell[>..], wraps: i32[>..], last: Stamp[>..], echo: Echo,
    paper: u32 = default_paper, typing_animation: i32 = typing_bounce,
    cursor_animation: i32, cursor_animation_strength: i32 = cursor_medium, cursor_motion: CursorMotion,
    shell: bool, prompt: i32, guard_serial: i32, guard_frame: i32, pressed: i32,
    notices: Notifier,
    selection: Selection, mouse_route: i32, routed_mouse_epoch: u32, copy_on_select: bool, paste: PendingPaste,
    jobs: Jobs, history: History, search: Search, reset_targets: bool, zoom_serial: i32,
    config_error: bool, config_error_until: i64, config_report: ConfigReport, render_config_busy: bool,
}

extern "./striker_native" {
    fn st_pty_open(packed: const u8&, len: i32, grid: const Grid&, utf8_default: i32) -> u64;
    fn st_pty_open_history(packed: const u8&, len: i32, grid: const Grid&, utf8_default: i32, history_shell: i32, theme: const Theme&, cursor_shape: i32) -> u64;
    fn st_pty_close(term: u64);
    fn st_pty_fd(term: u64) -> i32;
    fn st_pty_child_fd(term: u64) -> i32;
    fn st_pty_status(term: u64) -> i32;
    fn st_pty_foreground(term: u64) -> i32;
    fn st_pty_job_group(term: u64, is_shell: i32) -> i32;
    fn st_pty_paste_pending(term: u64) -> i32;
    fn st_pty_resize(term: u64, grid: const Grid&, anchors: i64&, count: i32, history_limit: i32) -> i32;
    fn st_pty_set_history_limit(term: u64, limit: i32) -> i32;
    fn st_pty_read(term: u64, released: i32&) -> i32;
    fn st_pty_buffered(term: u64) -> i32;
    fn st_pty_sync_deadline(term: u64) -> i64;
    fn st_pty_sync_expire(term: u64, now: i64) -> i32;
    fn st_pty_set_notifications(term: u64, enabled: i32);
    fn st_pty_set_theme(term: u64, theme: const Theme&);
    fn st_pty_set_cursor_default(term: u64, shape: i32);
    fn st_pty_take_notice(term: u64, out: Notice&) -> i32;
    fn st_pty_take_title(term: u64, out: u8&, force: i32) -> i32;
    fn st_send_notice(notice: const Notice&) -> i32;
    fn st_pty_pending(term: u64) -> i32;
    fn st_pty_flush(term: u64) -> i32;
    fn st_pty_byte(term: u64, byte: i32) -> i32;
    fn st_pty_key(term: u64, key: const Key&) -> i32;
    fn st_pty_paste_target(term: u64, target: PasteTarget&) -> i32;
    fn st_pty_paste(term: u64, target: const PasteTarget&, bytes: const u8&, len: i32) -> i32;
    fn st_pty_state(term: u64, state: Terminal&);
    fn st_pty_cells(term: u64, first_row: i32, cells: Cell&) -> i32;
    fn st_pty_cursor(term: u64) -> i32;
    fn st_pty_echo_allowed(term: u64) -> i32;
    fn st_pty_row(term: u64, row: i32, cells: Cell&);
    fn st_pty_row_info(term: u64, row: i32, continuation: i32&) -> i32;
    fn st_word_class(cp: u32) -> i32;
    fn st_unicode_lower(cp: u32) -> u32;
    fn st_pty_mouse(term: u64, row: i32, col: i32, button: i32, down: i32, mods: u32) -> i32;
    fn st_pty_mouse_reset(term: u64) -> i32;
    fn st_pty_wheel(term: u64, row: i32, col: i32, down: i32, mods: u32, steps: i32) -> i32;
    fn st_fixture_raw() -> i32;
    fn st_fixture_byte() -> i32;
    fn st_fixture_write(bytes: const u8&, len: i32) -> i32;
    fn st_close_fd(fd: i32);
    fn st_signal_open() -> i32;
    fn st_signal(fd: i32) -> i32;
    fn st_config_watch_open() -> u64;
    fn st_config_watch_close(watch: u64);
    fn st_config_watch_changed(watch: u64) -> i32;
    fn st_config_watch_accept(watch: u64);
    fn st_config_watch_validate(watch: u64) -> i32;
    fn st_config_load(path: const u8&, required: i32, config: Config&, watch: u64, report: ConfigReport&) -> i32;
    fn st_fonts_prepare(settings: const FontSettings&, path: const u8&, strict_path: i32, base_width: i32, error: FontError&) -> u64;
    fn st_fonts_discard(fonts: u64);
    fn st_gpu_open(fonts: u64) -> u64;
    fn st_gpu_open_probe(fonts: u64) -> u64;
    fn st_gpu_install_fonts(gpu: u64, fonts: u64);
    fn st_gpu_close(gpu: u64);
    fn st_gpu_reset(gpu: u64);
    fn st_gpu_draw(gpu: u64, slot: i32, grid: const Grid&, cells: const Paint&, clear: u32, cursor: const Cursor&,
                   reexport: i32, overlay: const Overlay&, count: i32, dma: Dma&) -> i32;
    fn st_gpu_draw_probe(gpu: u64, slot: i32, grid: const Grid&, cells: const Paint&, clear: u32, cursor: const Cursor&,
                         reexport: i32, overlay: const Overlay&, count: i32, dma: Dma&, probe: Probe&, sample: u32&) -> i32;
    fn st_view_open(fixture: i32, initial: const Size&, min_width: i32, min_height: i32, scroll_trace: i32, decorations: i32) -> u64;
    fn st_view_close(view: u64);
    fn st_view_title(view: u64, title: const u8&);
    fn st_view_ready(view: u64) -> i32;
    fn st_view_frames(view: u64) -> i32;
    fn st_view_size(view: u64, size: Size&) -> i32;
    fn st_view_input(view: u64, input: Input&) -> i32;
    fn st_view_copy(view: u64, serial: u32, bytes: const u8&, len: i32) -> i32;
    fn st_view_paste_begin(view: u64, selection_epoch: u32) -> i32;
    fn st_view_paste_cancel(view: u64);
    fn st_view_paste_size(view: u64) -> i32;
    fn st_view_paste_take(view: u64, bytes: u8&, len: i32) -> i32;
    fn st_view_stop_repeat(view: u64, serial: u32);
    fn st_view_modal_input(view: u64, enabled: i32);
    fn st_view_release(view: u64) -> i32;
    fn st_view_discarded(view: u64) -> i32;
    fn st_view_submit(view: u64, slot: i32, size: const Size&, revision: i32, dma: const Dma&) -> i32;
    fn st_wait(view: u64, fd: i32, want_write: i32, child: i32, wake: i32, ms: i32) -> i32;
    fn st_wait_job(view: u64, fd: i32, want_write: i32, child: i32, wake: i32, ms: i32, job: i32) -> i32;
    fn st_view_hide(view: u64);
    fn st_view_show(view: u64) -> i32;
    fn st_view_reveal(view: u64) -> i32;
    fn st_view_activate(view: u64);
    fn st_view_reopen(initial: const Size&, min_width: i32, min_height: i32, scroll_trace: i32) -> u64;
}

fn require(ok: bool, msg: const u8[:]) { if !ok { abort(msg); } }

fn flag(b: bool) -> i32 { if b { 1 } else { 0 } }

fn emit(bytes: const u8[:]) {
    assert(st_fixture_write(bytes[0], bytes.len as i32) == 1);
}

// Real child behind forkpty: raw mode disables kernel echo, so ACK is only
// produced after this process reads a dispatched byte. The test depends
// on parsing ESC/SGR and cursor positioning, not on matching a read chunk.
fn fixture(config_gpu: bool) {
    assert(st_fixture_raw() == 1);
    let swatches = "\x1b[31;101m█ \x1b[38;5;255;48;5;16m█ \x1b[0;7m█ \x1b[0;38;2;224;192;96;48;2;28;82;140m█ \x1b[0m";
    if config_gpu {
        emit(swatches);
        emit("\x1b[18;1H\r\n");
    }
    emit("\x1b[2J\x1b[HSTRIKER  |  GLES PTY\x1b[3;1H\x1b[38;2;224;192;96;48;2;28;82;140m H      \x1b[0m  truecolor paper");
    emit("\x1b[4;1H\x1b[41m \x1b[0m \x1b[7;38;2;208;176;144;48;2;32;96;160m H\x1b[8mH\x1b[0m");
    emit("\x1b[11;19Héée\x1b[41m中\x1b[0mX\x1b[11;27H\xf4\x8f\xbf\xbd \xf0\xaf\xbf\xb0! 中");
    emit("\x1b[12;19H┌──┬─╮ ┏━━┓ ╔══╗\x1b[13;19H│  │ │ ┃  ┃ ║  ║\x1b[14;19H└──┴─┘ ┗━━┛ ╚══╝");
    emit("\x1b[15;19H█▀▄⣿⠁⢀ ┍┱╕⣄⣨┍");
    if config_gpu {
        emit("\x1b[15;35H");
        emit(swatches);
    }
    // Decoded on the same PTY path as the shell. Explicit cursor on the
    // wide continuation; DSR verifies libvterm's row/column too.
    emit("\x1b[11;23H\x1b[6n");
    expect_input("\x1b[11;23R");
    emit("\x1b[7;1HType ASCII to try typing animation. Esc closes.\x1b[18;1HREADY\x1b[11;23H");
    var col = 1;
    loop {
        let key = st_fixture_byte();
        if key < 0 { break; }
        if key == 1 {
            emit("\x1b[5;1HACK-A\x1b[9;1H");
            // NUL is ignored by libvterm. This exceeds the PTY buffer by
            // orders of magnitude, so the tail proves concurrent draining.
            var burst: u8[8192] = [0; 8192];
            for i in burst_bytes/8192 { emit(burst); }
            emit("\x1b[5;1HACK-Z/DRAINED");
        } else if key == 2 {
            expect_input("é中\x1bé");
            emit("\x1b[6;1HUTF8-IN\x1b[11;22H");
        } else if key == 13 || key == 10 || key == 8 || key == 127 {
            emit("\x1b[9;1H\x1b[2K");
            col = 1;
        } else if key >= 32 && key <= 126 {
            if col > columns { col = 1; emit("\x1b[9;1H\x1b[2K"); }
            let address = str("\x1b[9;", col, "H");
            let text = [key as u8];
            emit(address);
            emit(text);
            col += 1;
        }
    }
}

fn expect_input(bytes: const u8[:]) {
    for i in bytes.len { assert(st_fixture_byte() == bytes[i]); }
}

// Raw child for the scroll regression. A response is visible only after
// the child received and checked the actual bytes written to its PTY.
fn scroll_fixture() {
    assert(st_fixture_raw() == 1);
    emit("\x1b[41mA long line\x1b[0m\r\nB\r\nCé        \x1b[42m中\x1b[0m\r\nD\r\nE\r\nF\r\nG\r\nH");
    loop {
        let cmd = st_fixture_byte();
        if cmd < 0 { return; }
        if cmd == 1 { emit("\r\nI\r\nJ"); }
        else if cmd == 'x' { emit("\rTYPED"); }
        else if cmd == 2 { emit("\x1b[?1049h\x1b[?1006h\x1b[HTUI\r\nZ\r\nZ\r\nZ\r\nZ\r\nZ\r\nALT"); }
        else if cmd == 3 { emit("\x1b[?1000h\rTRACK"); }
        else if cmd == 4 { expect_input("\x1b[<81;3;2M"); emit("\rSGR  "); }
        else if cmd == 5 {
            emit("\x1b[?1006l\rLEGACY");
            expect_input("\x1b[M`!\""); // X10 wheel up at column 1, row 2.
            emit("\rX10   ");
        } else if cmd == 6 {
            emit("\x1b[?1000l\rNO MOUSE");
            expect_input("\x1b[5;2~");
            emit("\rPAGE    ");
        } else if cmd == 7 { emit("\x1b[?1049l"); }
        else if cmd == 8 {
            for i in 2200 { emit("\r\n#"); }
            emit("\rFULL");
        } else if cmd == 9 { emit("\x1b[3J\rCLEAR"); }
        else if cmd == 10 {
            let steps = st_fixture_byte()-128; // Signed report count biased into a byte.
            for i in abs(steps) {
                expect_input(if steps < 0 { "\x1b[<64;1;1M" } else { "\x1b[<65;1;1M" });
            }
            // Delimit the reports so duplicates and spurious fractional steps fail too.
            assert(st_fixture_byte() == 0);
            emit(str("\rWHEEL ", st_fixture_byte(), " "));
        } else { abort("unexpected input in scroll fixture"); }
    }
}

fn mouse_fixture() {
    assert(st_fixture_raw() == 1);
    emit("\x1b[?1049h\x1b[?1006h\x1b[?1000h\x1b[HCHECK MOUSE");
    expect_input("\x1b[<16;3;2M\x1b[<4;5;3m\x1b[<1;2;1M\x1b[<1;2;1m\x1b[<10;4;1M\x1b[<2;4;1m\x03");
    emit("\x1b[?1002h\x1b[HDRAG ");
    expect_input("\x1b[<0;1;1M\x1b[<36;5;2M\x1b[<0;5;2m\x03");
    emit("\x1b[?1003h\x1b[HMOVE ");
    expect_input("\x1b[<43;6;3M\x1b[<39;5;3M\x1b[<0;1;1M\x1b[<0;1;1m\x1b[<2;1;2M");
    emit("\x1b[?1003l\x1b[?1003h\x1b[HMODE ");
    expect_input("\x1b[<35;2;2M\x1b[<2;2;2M\x1b[<2;2;2m\x03");
    emit("\x1b[HDONE ");
    while st_fixture_byte() >= 0 { abort("extra mouse input"); }
}

fn notify(done: Done, wake: i32) {
    assert(qput(done));
    assert(st_signal(wake) == 1);
}

fn prepare_render_fonts(font: const RenderFont&) -> u64 {
    var error = FontError { .. };
    let fonts = st_fonts_prepare(font.settings, font.path[0], font.strict_path, font.base_width, error);
    if fonts == 0 { write_stderr(str("Striker: ", config_cstr(error.message), "\n")); }
    return fonts;
}

thread_fn render(mode: i32, wake: i32, font: RenderFont, prepared_fonts: u64) {
    let headless = developer_build && mode == 1;
    let offscreen = developer_build && mode == 2;
    let gpu = if headless {
        st_fonts_discard(prepared_fonts);
        0 as u64
    } else {
        let fonts = if prepared_fonts != 0 { prepared_fonts } else { prepare_render_fonts(font) };
        if developer_build && offscreen { st_gpu_open_probe(fonts) }
        else { st_gpu_open(fonts) }
    };
    if !headless && gpu == 0 {
        notify(Done { slot: -2, dma: Dma { fd: -1, .. }, .. }, wake);
        return;
    }
    if mode == 0 {
        assert(qput(RenderReady { }));
        assert(st_signal(wake) == 1);
    }
    var inject = headless || offscreen;
    var pending_fonts = 0 as u64;
    var pixels: u32[>..] = [];
    if offscreen { pixels.resize(sample_w*sample_h, 0); }
    loop {
        let job = qget<Job>();
        if job.slot == render_prepare_fonts {
            assert(!headless && pending_fonts == 0);
            let request = qget<PrepareFont>();
            let font = request.font;
            var error = FontError { .. };
            pending_fonts = st_fonts_prepare(font.settings, font.path[0], font.strict_path, font.base_width, error);
            assert(qput(PreparedFont { ok: pending_fonts != 0, error: error }));
            assert(st_signal(wake) == 1);
            if pending_fonts != 0 {
                let decision = qget<Job>();
                if decision.slot == render_commit_fonts { st_gpu_install_fonts(gpu, pending_fonts); }
                else { st_fonts_discard(pending_fonts); }
                pending_fonts = 0;
                if decision.slot == -1 { break; }
                assert(decision.slot == render_commit_fonts || decision.slot == render_discard_fonts);
                assert(qput(PreparedFont { ok: true, .. }));
                assert(st_signal(wake) == 1);
            }
            continue;
        }
        if job.slot < 0 { break; }
        if developer_build && inject {
            inject = false;
            assert(qput(Stalling { at: clock_ns() }));
            assert(st_signal(wake) == 1);
            sleep_ms(1000);
        }
        var dma = Dma { fd: -1, .. };
        var dummy = Overlay { .. };
        let overlay: const Overlay& = if job.overlay.len == 0 { dummy } else { job.overlay[0] };
        if !headless && job.reset_targets { st_gpu_reset(gpu); }
        var ok = true;
        if developer_build && (headless || offscreen) {
            var probe = Probe { .. };
            if offscreen {
                ok = st_gpu_draw_probe(gpu, job.slot, job.grid, job.cells[0], job.paper, job.cursor,
                                       job.reexport, overlay, job.overlay.len as i32, dma, probe, pixels[0]) == 1;
            }
            if ok { assert(qput(Pixels { probe: probe, at: clock_ns(), values: copy(pixels) })); }
        } else {
            ok = st_gpu_draw(gpu, job.slot, job.grid, job.cells[0], job.paper, job.cursor,
                             job.reexport, overlay, job.overlay.len as i32, dma) == 1;
        }
        notify(Done { slot: if ok { job.slot } else { -2 as i32 }, revision: job.revision,
                      dma: dma, prompt_serial: job.prompt_serial, zoom_serial: job.zoom_serial }, wake);
        if !ok { break; }
    }
    if !headless { st_gpu_close(gpu); }
}

// Deadbolt viewport.goose's bounce curve. Only parsed PTY output supplies
// ink and cursor position, never keystrokes. Fixture echo is row 9 only.
fn bounce(age: i64) -> f32 {
    let t = (clamp(age, 0, bounce_ns) as! f64)/bounce_ns;
    let l = (1.0-t)/0.65;
    let r = t/0.35;
    return (20.0*0.16*(if t < 0.35 { r*(2.0-r) } else { l*l })) as! f32;
}

fn apply_typing(p: Paint&, mode: i32, age: i64) {
    if mode == typing_bounce { p.rise = bounce(age); }
    else if mode == typing_pop || mode == typing_fade {
        let t = (clamp(age, 0, pop_fade_ns) as! f64)/pop_fade_ns;
        let left = 1.0-t;
        if mode == typing_pop {
            let start = 1.0-2.0*t;
            p.scale = (if t < 0.5 { 1.05-0.5*start*start } else { 1.0+0.1*left }) as! f32;
        } else {
            let alpha = (255.0*(1.0-0.68*left*left)+0.5) as! u32;
            p.ink = (p.ink & 0xffffff) | (alpha << 24);
        }
    }
}

fn paint_cell(c: Cell, background: u32 = default_paper) -> Paint {
    let reverse = (c.flags & 2) != 0;
    let explicit = reverse || (c.flags & 1) == 0;
    let glyph = visible_glyph(c);
    var marks: u32[5] = [0; 5];
    if glyph != 0 { marks = c.marks; }
    return Paint {
        glyph: glyph,
        ink: cell_ink(c),
        paper: if explicit { (background & 0xff000000) | (if reverse { c.fg } else { c.bg }) } else { 0 },
        width: c.width as u8, style: ((c.flags >> font_style_shift) & 3) as u8, marks: marks, ..
    };
}

fn dispatch(term: u64, key: i32) { assert(st_pty_byte(term, key) == 1); }

fn start_size(margins: Padding, width: i32) -> Size {
    return Size { width: columns*width+2*margins.x, height: rows*2*width+2*margins.y };
}

fn centered_inset(grid: const Grid&) -> Padding {
    return Padding { x: max(0, grid.size.width-grid.cols*grid.cell.width)/2,
                     y: max(0, grid.size.height-grid.rows*grid.cell.height)/2 };
}

fn grid_for(size: Size, width: i32 = cell_w, margins: Padding = default_padding) -> Grid {
    // libvterm 0.3 cannot safely handle a wide glyph on a one-column grid.
    // The framebuffer viewport clips the last column in very small windows.
    let cell = Size { width: width, height: 2*width };
    let reserved = Padding { x: min(margins.x, max(0, (size.width-2*cell.width)/2)),
                             y: min(margins.y, max(0, (size.height-cell.height)/2)) };
    var grid = Grid { size: size, cols: max(2, (size.width-2*reserved.x)/cell.width),
                      rows: max(1, (size.height-2*reserved.y)/cell.height), cell: cell, .. };
    grid.inset = centered_inset(grid);
    return grid;
}

fn visible_glyph(c: Cell) -> u32 { if c.width == 0 || (c.flags & 4) != 0 { 0 } else { c.glyph } }
fn cell_ink(c: Cell) -> u32 { 0xff000000 | (if (c.flags & 2) != 0 { c.bg } else { c.fg }) }

// Keys are only evidence for a same-row edit, never a source of painted ink.
// Anchor to the last completed edit position, not the draw cursor mid-repaint.
fn offer_echo(s: Session&, term: u64, key: Key, now: i64) {
    if s.typing_animation == typing_off || (developer_build && s.fixture) { return; }
    let e = &s.echo;
    if now >= e.deadline { e.keys.clear(); }
    if s.edit_cursor < 0 || s.sync_due != 0 || s.paste.term != 0 || st_pty_paste_pending(term) != 0 ||
       key.ch < 32 || (key.ch >= 127 && key.ch < 160) || (key.mods & alt_or_ctrl) != 0 || st_pty_echo_allowed(term) == 0 {
        e.keys.clear();
        return;
    }
    let width = st_history_width(key.ch);
    if width == 0 {
        // Match a combining key only when batched with its typed base. A
        // standalone zero-width edit has no advancing cursor to attest it.
        if e.keys.len > 0 {
            let last = &e.keys[e.keys.len-1];
            for i in last.marks.len {
                if last.marks[i] == 0 { last.marks[i] = key.ch; e.deadline = now+echo_ns; return; }
            }
        }
        e.keys.clear();
        return;
    }
    if e.keys.len == 0 { e.start = s.edit_cursor; e.end = e.start; }
    if e.keys.len == e.keys.cap || e.end%s.grid.cols+width >= s.grid.cols {
        e.keys.clear();
        return;
    }
    let before = s.cells[e.end];
    e.keys.push(EchoKey { glyph: key.ch, width: width, before: visible_glyph(before), before_ink: cell_ink(before), .. });
    e.end += width;
    e.deadline = now+echo_ns;
}

fn collect_echo(s: Session&, term: u64, now: i64) {
    let e = &s.echo;
    if e.keys.len == 0 { return; }
    if now >= e.deadline || s.edit_cursor < e.start || s.edit_cursor > e.end { e.keys.clear(); return; }
    var pos = e.start;
    var n = 0;
    for key in e.keys {
        let c = s.cells[pos];
        let glyph = visible_glyph(c);
        let unchanged = glyph == key.before && (glyph <= ' ' || cell_ink(c) == key.before_ink);
        if pos >= s.edit_cursor {
            // With no committed prefix, do not retain candidates across an
            // unrelated replacement at their site followed by cursor motion.
            if n == 0 && !unchanged { e.keys.clear(); return; }
        } else {
            let matches = glyph == key.glyph || (key.glyph == ' ' && glyph == 0 && (c.flags & 4) == 0);
            if pos+key.width > s.edit_cursor || !matches || c.width != key.width as u32 || c.marks != key.marks ||
               (key.glyph != ' ' && unchanged) { e.keys.clear(); return; }
            n += 1;
        }
        pos += key.width;
    }
    if n == 0 { return; }
    if st_pty_echo_allowed(term) == 0 { e.keys.clear(); return; }
    pos = e.start;
    for i in n {
        let key = e.keys[i];
        if key.glyph != ' ' { s.last[pos].at = now; }
        pos += key.width;
    }
    e.start = pos;
    // A partial insertion may have moved the right-hand text. Compare the
    // remaining queued keys with the new preimage at their predicted columns.
    for i in e.keys.len-n {
        var key = e.keys[n+i];
        key.before = visible_glyph(s.cells[pos]);
        key.before_ink = cell_ink(s.cells[pos]);
        e.keys[i] = key;
        pos += key.width;
    }
    e.keys.resize(e.keys.len-n);
}

fn scroll_trace_enabled() -> bool {
    var value: u8[>..] = [];
    return env("STRIKER_SCROLL_TRACE", value) && value == "1";
}

fn reset_scroll_input(s: Session&) { s.wheel_rest = 0; s.axis_rest = 0; }

fn cursor_rect(grid: const Grid&, at: i32, width: u32, shape: i32) -> Cursor {
    if at < 0 { return Cursor { .. }; }
    let col = at%grid.cols;
    let cw = grid.cell.width;
    let ch = grid.cell.height;
    let x = grid.inset.x+col*cw;
    let y = grid.inset.y+(at/grid.cols)*ch;
    let w = cw*(if width == 2 && col+1 < grid.cols { 2 } else { 1 });
    if shape == cursor_beam { return Cursor { x: x, y: y, w: 2, h: ch, .. }; }
    if shape == cursor_block { return Cursor { x: x, y: y, w: w, h: ch, filled: 1, .. }; }
    return Cursor { x: x, y: y+ch-3, w: w, h: 2, .. };
}

fn cursor_corners(c: const Cursor&) -> f32[8] {
    let x = c.x as f32;
    let y = c.y as f32;
    let r = (c.x+c.w) as f32;
    let b = (c.y+c.h) as f32;
    return [x,y,x,b,r,y,r,b];
}

const cursor_presets = [
    CursorPreset { duration: 90_000_000, alpha: 112, limit_x: 2, limit_y: 1, jump_x: 2, jump_y: 1, stagger: 1.0 },
    CursorPreset { duration: 120_000_000, alpha: 144, limit_x: 4, limit_y: 2, jump_x: 7, jump_y: 3, stagger: 1.2 },
    CursorPreset { duration: 160_000_000, alpha: 176, limit_x: 6, limit_y: 3, jump_x: 12, jump_y: 5, stagger: 1.5 },
];

fn cursor_frame(motion: const CursorMotion&, strength: i32, now: i64) -> Cursor {
    var frame = motion.target;
    frame.corners = cursor_corners(frame);
    let preset = cursor_presets[strength];
    if motion.at != 0 && now-motion.at < preset.duration {
        let age = clamp(now-motion.at, 0, preset.duration) as f32/preset.duration;
        frame.trail_alpha = preset.alpha;
        for i in 4 {
            let x = 2*i;
            let y = x+1;
            let dx = motion.from[x]-frame.corners[x];
            let dy = motion.from[y]-frame.corners[y];
            let faster = (dx != 0 && dy == 0 && i%2 == 0) || (dy != 0 && dx == 0 && i < 2);
            let t = 1.0-min(1.0, if faster { age*preset.stagger } else { age });
            let curve = if strength == cursor_weak { t } else if strength == cursor_strong { 3.0-2.0*t } else { 1.0 };
            let lag = t*t*curve;
            frame.corners[x] += dx*lag;
            frame.corners[y] += dy*lag;
        }
    }
    return frame;
}

fn cursor_trail(delta: f32, direction: i32, limit: i32) -> f32 {
    return if direction > 0 { clamp(delta, -limit, 0) } else { clamp(delta, 0, limit) };
}

fn retarget_cursor(motion: CursorMotion&, target: Cursor, cell: const Size&, strength: i32, now: i64, reset: bool) {
    let old = motion.target;
    let dx = target.x-old.x;
    let dy = target.y-old.y;
    let preset = cursor_presets[strength];
    if reset || old.w == 0 || target.w == 0 || abs(dx) > preset.jump_x*cell.width || abs(dy) > preset.jump_y*cell.height {
        motion = CursorMotion { target: target, .. };
    } else if dx != 0 || dy != 0 {
        let from = cursor_frame(motion, strength, now).corners;
        motion = CursorMotion { target: target, from: cursor_corners(target), at: now };
        for i in 4 {
            let x = 2*i;
            let y = x+1;
            let trail_x = (dx > 0 && i < 2) || (dx < 0 && i >= 2);
            let trail_y = (dy > 0 && i%2 == 0) || (dy < 0 && i%2 == 1);
            if trail_x {
                let limit = preset.limit_x*cell.width;
                let lag = if dy != 0 && !trail_y { 0.5 } else { 1.0 };
                motion.from[x] += cursor_trail(from[x]-motion.from[x], dx, limit)*lag;
            }
            if trail_y {
                let limit = preset.limit_y*cell.height;
                let lag = if dx != 0 && !trail_x { 0.5 } else { 1.0 };
                let delta = from[y]-motion.from[y];
                motion.from[y] += if strength == cursor_weak { cursor_trail(delta*lag, dy, limit) }
                                  else { cursor_trail(delta, dy, limit)*lag };
            }
        }
        if motion.from == cursor_corners(target) { motion.at = 0; }
    } else if old.w != target.w || old.h != target.h || old.filled != target.filled {
        motion = CursorMotion { target: target, .. };
    }
}

// The only live-to-presentation cell copy. Jobs own their paint arrays, so
// even a render or dma-buf import already in flight sees a completed snapshot.
fn snapshot(s: Session&, term: u64, now: i64, reset: bool, cursor_reset: bool = false) {
    assert(s.sync_due == 0);
    let count = s.grid.cols*s.grid.rows;
    if s.cells.len != count {
        s.cells.resize(count, Cell { .. });
        s.last.resize(count, Stamp { .. });
    }
    s.cursor = st_pty_cells(term, -s.scroll, s.cells[0]);
    s.wraps.resize(s.grid.rows, 0);
    for row in s.grid.rows { st_pty_row_info(term, row-s.scroll, s.wraps[row]); }
    var cursor = Cursor { .. };
    if s.cursor >= 0 && (!developer_build || !s.fixture || s.cursor/s.grid.cols == sample_y) {
        cursor = cursor_rect(s.grid, s.cursor, s.cells[s.cursor].width, s.terminal.cursor_shape);
    }
    retarget_cursor(s.cursor_motion, cursor, s.grid.cell, s.cursor_animation_strength, now,
                    reset || cursor_reset || s.eof || s.search.active || s.cursor_animation != cursor_neovide);
    let live = s.scroll == 0;
    for i in count {
        let c = s.cells[i];
        let glyph = visible_glyph(c);
        if reset || !live || glyph != s.last[i].glyph || c.width != s.last[i].width || c.marks != s.last[i].marks {
            s.last[i] = Stamp { glyph: glyph, width: c.width, marks: c.marks,
                               at: if developer_build && s.typing_animation != typing_off && !reset && live && s.fixture && i/s.grid.cols == 8 && glyph > 32 { now } else { 0 } };
        }
    }
    if reset || !live || s.eof { s.echo.keys.clear(); }
    s.edit_cursor = -1;
    if live {
        // A visible cursor is the ordinary edit anchor. A hidden alternate
        // cursor is eligible only after an explicit final repaint placement.
        s.edit_cursor = if s.cursor >= 0 { s.cursor }
                        else if s.terminal.alternate != 0 && s.terminal.edit_placed != 0 { st_pty_cursor(term) } else { -1 as i32 };
        collect_echo(s, term, now);
    }
    s.dirty = true;
}

fn refresh(s: Session&, term: u64, now: i64, resize: bool, mapped: bool = false) {
    s.sync_due = st_pty_sync_deadline(term);
    if s.sync_due != 0 {
        if s.cursor_motion.at != 0 { s.cursor_motion.at = 0; s.dirty = true; }
        return;
    }
    var terminal = Terminal { .. };
    st_pty_state(term, terminal);
    let changed = terminal.epoch != s.terminal.epoch;
    if changed || resize || terminal.mouse != s.terminal.mouse { reset_scroll_input(s); }
    route_mouse_epoch(s, terminal.mouse_epoch);
    // PTY writes may replace any live cell, shift rows or evict history. A
    // published clipboard survives, but never reinterpret an old highlight.
    if !mapped || changed { clear_selection(s); }
    let old_scroll = s.scroll;
    if s.scroll_request >= 0 {
        s.scroll = s.scroll_request;
        s.scroll_col = 0;
        s.scroll_request = -1;
    }
    if changed || terminal.alternate != 0 { s.scroll = 0; s.scroll_col = 0; }
    else if s.scroll > 0 && !mapped {
        let keep = s.scroll+terminal.end-s.terminal.end;
        s.scroll = clamp(keep, 0, terminal.history) as i32;
        if s.scroll != keep || s.scroll == 0 { s.scroll_col = 0; }
    }
    let moved = terminal.edit_epoch != s.terminal.edit_epoch || terminal.end != s.terminal.end;
    let old_end = s.terminal.end;
    let cursor_reset = terminal.cursor_epoch != s.terminal.cursor_epoch;
    s.terminal = terminal;
    if s.search.active { search_refresh(s, term, old_end, changed, resize, mapped); }
    snapshot(s, term, now, changed || moved || resize || old_scroll != s.scroll, cursor_reset);
}

fn resize_grid(s: Session&, term: u64, size: Size, width: i32, now: i64) -> bool {
    if s.eof {
        clear_selection(s);
        let old_inset = s.grid.inset;
        s.grid.size = size;
        s.grid.inset = centered_inset(s.grid);
        s.cursor_motion.target.x += s.grid.inset.x-old_inset.x;
        s.cursor_motion.target.y += s.grid.inset.y-old_inset.y;
        s.dirty = true;
    } else {
        let grid = grid_for(size, width, s.padding);
        if !reflow_grid(s, term, grid, now) { return false; }
    }
    return true;
}

fn reflow_grid(s: Session&, term: u64, grid: Grid, now: i64, publish: bool = true, history_limit: i32 = -1) -> bool {
    var actual = Terminal { .. };
    st_pty_state(term, actual);
    let current = actual.epoch == s.terminal.epoch;
    let cols = s.grid.cols;
    let top = if current && wanted_scroll(s) > 0 {
        (s.terminal.end-wanted_scroll(s))*cols+(if s.scroll_request >= 0 { 0 } else { s.scroll_col })
    } else { -1 };
    let origin = if current && s.search.active && !s.search.origin_live { s.search.origin*cols+s.search.origin_col } else { -1 };
    let keep_selection = current && s.sync_due == 0 && (s.selection.active || s.selection.dragging);
    let hit = s.search.hit;
    let keep_hit = current && hit.lo >= 0 && (s.sync_due == 0 || hit.row < min(s.terminal.end, actual.end));
    let first = if keep_hit { hit.row*cols+hit.lo } else { -1 };
    let last = if keep_hit { hit.last*cols+hit.hi-1 } else { -1 };
    var anchors: i64[9] = [top, origin, s.selection.range.lo, s.selection.range.hi,
                           s.selection.anchor.lo, s.selection.anchor.hi, s.selection.point, first, last];
    if st_pty_resize(term, grid, anchors[0], anchors.len as i32, history_limit) != 1 { return false; }
    var terminal = Terminal { .. };
    st_pty_state(term, terminal);
    s.grid = grid;
    s.scroll_request = -1;
    if top < 0 { s.scroll = 0; }
    else if anchors[0] < 0 { s.scroll = terminal.history; }
    else { s.scroll = clamp(terminal.end-anchors[0]/grid.cols, 0, terminal.history) as i32; }
    s.scroll_col = if s.scroll > 0 && anchors[0] >= 0 { (anchors[0]%grid.cols) as i32 } else { 0 };
    if origin >= 0 {
        s.search.origin = if anchors[1] < 0 { terminal.end-terminal.history } else { anchors[1]/grid.cols };
        s.search.origin_col = if anchors[1] < 0 { 0 } else { (anchors[1]%grid.cols) as i32 };
    }
    if keep_selection && anchors[2] >= 0 && anchors[3] >= anchors[2] &&
       (!s.selection.dragging || (anchors[4] >= 0 && anchors[5] >= anchors[4] && anchors[6] >= 0)) {
        s.selection.range = Span { lo: anchors[2], hi: anchors[3] };
        s.selection.anchor = Span { lo: anchors[4], hi: anchors[5] };
        s.selection.point = anchors[6];
        if !s.selection.dragging { s.selection.clicks = 0; }
    } else { clear_selection(s); }
    if keep_hit && anchors[7] >= 0 && anchors[8] >= anchors[7] {
        s.search.hit.row = anchors[7]/grid.cols;
        s.search.hit.lo = (anchors[7]%grid.cols) as i32;
        s.search.hit.last = anchors[8]/grid.cols;
        s.search.hit.hi = (anchors[8]%grid.cols+1) as i32;
    } else { s.search.hit = SearchHit { .. }; }
    if publish { refresh(s, term, now, true, true); }
    return true;
}

fn wanted_scroll(s: const Session&) -> i32 { if s.scroll_request >= 0 { s.scroll_request } else { s.scroll } }

fn shift_view(s: Session&, term: u64, now: i64, lines: i64) {
    let wanted = wanted_scroll(s);
    let scroll = clamp(wanted+lines, 0, s.terminal.history) as i32;
    if s.search.active && scroll != wanted { s.search.manual_scroll = true; }
    if s.sync_due != 0 {
        // Record scroll intent but don't read the changing live/history grid.
        s.scroll_request = scroll;
        return;
    }
    if scroll == s.scroll { return; }
    s.scroll = scroll;
    s.scroll_col = 0;
    snapshot(s, term, now, true);
}

fn clear_selection(s: Session&) {
    if s.selection.active { s.dirty = true; }
    s.selection = Selection { .. };
}

fn pointer_row(s: const Session&, input: Input) -> i32 {
    return clamp((input.y as i64-s.grid.inset.y*fixed)/(s.grid.cell.height*fixed), 0, s.grid.rows-1) as i32;
}

fn pointer_col(s: const Session&, input: Input) -> i32 {
    return clamp((input.x as i64-s.grid.inset.x*fixed)/(s.grid.cell.width*fixed), 0, s.grid.cols-1) as i32;
}

fn view_start(s: const Session&) -> i64 { (s.terminal.end-s.scroll)*s.grid.cols }

fn cell_lead(s: const Session&, row_start: i64, col: i32) -> i64 {
    let p = row_start+col;
    return if col > 0 && s.cells[p].width == 0 && s.cells[p-1].width == 2 { p-1 } else { p };
}

fn selection_unit(s: const Session&, row: i32, col: i32, clicks: i32) -> Span {
    let start = (row as i64)*s.grid.cols;
    let end = start+s.grid.cols-1;
    let lead = cell_lead(s, start, col);
    var lo = lead;
    var hi = min(end, lead+max(1, s.cells[lead].width)-1);
    if clicks == 3 { lo = start; hi = end; }
    if clicks == 2 {
        let kind = st_word_class(visible_glyph(s.cells[lead]));
        while lo > start {
            let prev = cell_lead(s, start, (lo-start-1) as i32);
            if st_word_class(visible_glyph(s.cells[prev])) != kind { break; }
            lo = prev;
        }
        while hi < end {
            let next = hi+1;
            if st_word_class(visible_glyph(s.cells[next])) != kind { break; }
            hi = min(end, next+max(1, s.cells[next].width)-1);
        }
    }
    let top = view_start(s);
    return Span { lo: top+lo, hi: top+hi };
}

fn begin_selection(s: Session&, row: i32, col: i32, input: Input) {
    let p = selection_unit(s, row, col, 1);
    let old = s.selection;
    let dt = (input.time as i64-old.at+4294967296) % 4294967296;
    let repeat = old.clicks > 0 && !old.moved && !old.dragging && old.point == p.lo && dt <= 400 &&
                 abs(input.x as i64-old.x) <= 5*fixed && abs(input.y as i64-old.y) <= 5*fixed;
    let clicks = if repeat && old.clicks < 3 { old.clicks+1 } else { 1 };
    let unit = selection_unit(s, row, col, clicks);
    s.selection = Selection { dragging: true, active: clicks > 1, clicks: clicks, at: input.time,
                              x: input.x, y: input.y, point: p.lo, anchor: unit, range: unit, .. };
    if old.active || s.selection.active { s.dirty = true; }
}

fn extend_selection(s: Session&, row: i32, col: i32, input: Input) {
    let sel = &s.selection;
    if !sel.dragging { return; }
    let unit = selection_unit(s, row, col, sel.clicks);
    let range = Span { lo: min(unit.lo, sel.anchor.lo), hi: max(unit.hi, sel.anchor.hi) };
    if range.lo != sel.anchor.lo || range.hi != sel.anchor.hi ||
       abs(input.x as i64-sel.x) > 3*fixed || abs(input.y as i64-sel.y) > 3*fixed { sel.moved = true; }
    if !sel.active && !sel.moved { return; }
    if !sel.active || range.lo != sel.range.lo || range.hi != sel.range.hi { s.dirty = true; }
    sel.active = true;
    sel.range = range;
}

fn append_utf8<T>(out: T&, cp: u32) {
    if cp < 0x80 { out.push(cp as u8); }
    else if cp < 0x800 {
        out.push((0xc0 | (cp >> 6)) as u8);
        out.push((0x80 | (cp & 63)) as u8);
    } else if cp < 0x10000 {
        if cp >= 0xd800 && cp <= 0xdfff { return; }
        out.push((0xe0 | (cp >> 12)) as u8);
        out.push((0x80 | ((cp >> 6) & 63)) as u8);
        out.push((0x80 | (cp & 63)) as u8);
    } else if cp <= 0x10ffff {
        out.push((0xf0 | (cp >> 18)) as u8);
        out.push((0x80 | ((cp >> 12) & 63)) as u8);
        out.push((0x80 | ((cp >> 6) & 63)) as u8);
        out.push((0x80 | (cp & 63)) as u8);
    }
}

fn search_lower(cp: u32) -> u32 {
    if cp >= 0x80 { return st_unicode_lower(cp); }
    return if cp >= 'A' && cp <= 'Z' { cp+32 } else { cp };
}

fn search_history(s: const Session&) -> i32 { if s.terminal.alternate == 0 { s.terminal.history } else { 0 } }

fn flow_row(s: const Session&, term: u64, row: i64) -> bool {
    if row <= s.terminal.end-search_history(s) || row >= s.terminal.end+s.grid.rows { return false; }
    var continuation = 0 as i32;
    st_pty_row_info(term, (row-s.terminal.end) as i32, continuation);
    return continuation != 0;
}

fn search_start(s: const Session&, term: u64, row: i64) -> i64 {
    var first = row;
    while flow_row(s, term, first) { first -= 1; }
    return first;
}

fn search_line(s: const Session&, term: u64, first: i64, cells: Cell[>..]&, text: u8[>..]&, positions: SearchCell[>..]&) -> i64 {
    text.clear(); positions.clear();
    var row = first;
    loop {
        let relative = (row-s.terminal.end) as i32;
        var continuation = 0 as i32;
        let used = st_pty_row_info(term, relative, continuation);
        if used > 0 {
            st_pty_row(term, relative, cells[0]);
            for col in used {
                let c: const Cell& = cells[col];
                if c.width == 0 { continue; }
                positions.push(SearchCell { at: text.len, row: row, col: col, width: c.width as i32 });
                if c.glyph == 0 { for i in c.width { text.push(' '); } }
                else {
                    append_utf8(text, search_lower(c.glyph));
                    for mark in c.marks { if mark != 0 { append_utf8(text, search_lower(mark)); } }
                }
            }
        }
        row += 1;
        if !flow_row(s, term, row) { return row; }
    }
}

fn search_cells(at: i64, len: i64, positions: const SearchCell[:]) -> SearchHit {
    var lo = 0;
    var hi = positions.len;
    while lo+1 < hi {
        let mid = (lo+hi)/2;
        if positions[mid].at <= at { lo = mid; } else { hi = mid; }
    }
    var last = lo;
    while last+1 < positions.len && positions[last+1].at < at+len { last += 1; }
    let a = positions[lo];
    let b = positions[last];
    return SearchHit { row: a.row, last: b.row, at: at, skip: at-a.at, lo: a.col, hi: b.col+b.width };
}

fn search_position(positions: const SearchCell[:], row: i64, col: i32, exact: bool) -> i64 {
    for c in positions {
        if c.row > row || (c.row == row && c.col >= col) {
            if !exact || (c.row == row && c.col == col) { return c.at; }
            break;
        }
    }
    return -1;
}

fn search_reveal(s: Session&) {
    if s.search.manual_scroll || s.search.hit.lo < 0 { return; }
    let row = (s.search.hit.row-s.terminal.end) as i32;
    let last = (s.search.hit.last-s.terminal.end) as i32;
    let bottom = if last-row < s.grid.rows { last } else { row };
    let scroll = clamp(s.scroll, max(0, -row), min(search_history(s), s.grid.rows-1-bottom));
    if scroll != s.scroll { s.scroll = scroll; s.scroll_col = 0; }
}

fn search_find(s: Session&, term: u64) {
    let h: Search& = s.search;
    h.pending = false;
    let previous = h.hit;
    h.hit = SearchHit { .. };
    let query = h.folded[..];
    if query.len == 0 { return; }
    let first = s.terminal.end-search_history(s);
    let last = s.terminal.end+s.grid.rows-1;
    let origin = clamp(h.origin, first, s.terminal.end);
    let start = if previous.lo >= 0 { previous.row } else if h.scan_back { min(last, origin+s.grid.rows-1) } else { origin };
    let start_col = if previous.lo >= 0 { previous.lo } else if h.scan_back { s.grid.cols } else if origin == h.origin { h.origin_col } else { 0 };
    let initial = search_start(s, term, start);
    var row = initial;
    var wrapped = false;
    var cells: Cell[>..] = [];
    cells.resize(s.grid.cols, Cell { .. });
    var text: u8[>..] = [];
    var positions: SearchCell[>..] = [];
    loop {
        let next = search_line(s, term, row, cells, text, positions);
        var lo = 0;
        var hi = text.len-query.len;
        if row == initial {
            var at = search_position(positions, start, start_col, previous.lo >= 0);
            if at < 0 { at = text.len; }
            if previous.lo >= 0 { at += previous.skip; }
            if h.scan_back {
                if wrapped { lo = at; } else { hi = min(hi, at-1); }
            } else {
                let from = at+flag(previous.lo >= 0);
                if wrapped { hi = min(hi, from-1); } else { lo = from; }
            }
        }
        if lo <= hi {
            let part = text[lo..hi+query.len];
            let at = if h.scan_back { rfind(part, query) } else { find(part, query) };
            if at >= 0 {
                h.hit = search_cells(lo+at, query.len, positions);
                search_reveal(s);
                return;
            }
        }
        if row == initial && wrapped { return; }
        row = if h.scan_back { search_start(s, term, if row == first { last } else { row-1 }) }
              else if next > last { first } else { next };
        wrapped = true;
    }
}

fn search_refresh(s: Session&, term: u64, old_end: i64, changed: bool, resize: bool, mapped: bool) {
    let h: Search& = s.search;
    if changed {
        h.origin = s.terminal.end;
        h.origin_col = 0;
        h.origin_live = true;
    }
    if h.hit.lo >= 0 {
        let row = h.hit.row-s.terminal.end;
        if changed || row < -search_history(s) || h.hit.last >= s.terminal.end+s.grid.rows { h.hit.lo = -1; }
        else if resize || h.hit.last >= min(old_end, s.terminal.end) {
            var cells: Cell[>..] = [];
            cells.resize(s.grid.cols, Cell { .. });
            var text: u8[>..] = [];
            var positions: SearchCell[>..] = [];
            search_line(s, term, search_start(s, term, h.hit.row), cells, text, positions);
            let base = search_position(positions, h.hit.row, h.hit.lo, true);
            let at = base+h.hit.skip;
            let end = at+h.folded.len;
            if base >= 0 && end <= text.len && text[at..end] == h.folded {
                let found = search_cells(at, h.folded.len, positions);
                if !mapped || (found.last == h.hit.last && found.hi == h.hit.hi) { h.hit = found; }
                else { h.hit.lo = -1; }
            } else { h.hit.lo = -1; }
        }
    }
    if h.pending { search_find(s, term); }
    else { search_reveal(s); }
}
fn selection_text(s: const Session&, term: u64, out: u8[>..]&) {
    if !s.selection.active { return; }
    let cols = s.grid.cols;
    let range = s.selection.range;
    let first = range.lo/cols-s.terminal.end;
    let last = range.hi/cols-s.terminal.end;
    if first < -search_history(s) || last >= s.grid.rows || range.hi-range.lo >= clip_limit { return; }
    var line: Cell[>..] = [];
    line.resize(cols, Cell { .. });
    if s.sync_due != 0 && (first < -s.scroll || last >= s.grid.rows-s.scroll) { return; }
    for i in last-first+1 {
        if s.sync_due == 0 { st_pty_row(term, (first+i) as i32, line[0]); }
        else {
            let pos = (first+i+s.scroll)*cols;
            for j in cols { line[j] = s.cells[pos+j]; }
        }
        let lo = if i == 0 { range.lo%cols } else { 0 };
        let hi = if first+i == last { range.hi%cols } else { cols-1 };
        var continuation = 0 as i32;
        if s.sync_due == 0 { st_pty_row_info(term, (first+i) as i32, continuation); }
        else { continuation = s.wraps[first+i+s.scroll]; }
        if i != 0 && continuation == 0 { out.push('\n'); }
        var end = out.len;
        for j in hi-lo+1 {
            let c = line[lo+j];
            if c.width == 0 { continue; }
            let glyph = visible_glyph(c);
            if glyph == 0 {
                for k in c.width { out.push(' '); }
            } else {
                append_utf8(out, glyph);
                for mark in c.marks { if mark != 0 { append_utf8(out, mark); } }
                end = out.len;
            }
            if out.len > clip_limit { out.clear(); return; }
        }
        // Drop unpainted cells at the line end without stripping literal spaces.
        out.resize(end);
    }
}

fn copy_selection(s: const Session&, term: u64, view: u64, input: Input) {
    // Repeats have no genuine input serial and don't replace clipboard ownership.
    if view == 0 || input.physical == 0 || !s.selection.active { return; }
    var bytes: u8[>..] = [];
    selection_text(s, term, bytes);
    if bytes.len > 0 { st_view_copy(view, input.serial, bytes[0], bytes.len as i32); }
}

fn cancel_paste(s: Session&, view: u64) {
    if s.paste.term == 0 { return; }
    st_view_paste_cancel(view);
    s.paste = PendingPaste { .. };
}

fn begin_paste(s: Session&, term: u64, view: u64, input: Input) {
    if view == 0 || input.physical == 0 { return; }
    s.echo.keys.clear();
    st_view_stop_repeat(view, input.serial);
    cancel_paste(s, view);
    var target = PasteTarget { .. };
    if st_pty_paste_target(term, target) == 1 && st_view_paste_begin(view, input.selection_epoch) == 1 {
        s.paste = PendingPaste { term, target };
    }
}

fn line_break(b: u8) -> bool { b == '\r' || b == '\n' }

// Validate UTF-8 as scalars so C1 controls (including CSI) aren't confused
// with legitimate continuation bytes. Drop the whole offer on malformed text
// or a control other than TAB/CR/LF; never strip ESC and forward its suffix.
// Whitelisted text is compacted in its own buffer, with no FFI per byte.
fn prepare_paste(bytes: u8[:], mode: PasteMode) -> i64 {
    var end = bytes.len;
    if mode == PasteMode.Plain {
        while end > 0 && line_break(bytes[end-1]) { end -= 1; }
    }
    var i = 0;
    var out = 0;
    while i < end {
        let b = bytes[i];
        if b < 0x80 {
            if line_break(b) && mode == PasteMode.Plain {
                if b == '\r' && i+1 < end && bytes[i+1] == '\n' { i += 1; }
                bytes[out] = ' ';
            } else {
                if (b < 0x20 && !line_break(b) && b != '\t') || b == 0x7f { return 0; }
                bytes[out] = b;
            }
            out += 1;
            i += 1;
            continue;
        }
        let width = if b >= 0xc2 && b <= 0xdf { 2 } else if b >= 0xe0 && b <= 0xef { 3 }
                    else if b >= 0xf0 && b <= 0xf4 { 4 } else { 0 };
        if width == 0 || i+width > end { return 0; }
        let first = bytes[i+1];
        if (b == 0xc2 && first < 0xa0) || (b == 0xe0 && first < 0xa0) || (b == 0xed && first >= 0xa0) ||
           (b == 0xf0 && first < 0x90) || (b == 0xf4 && first >= 0x90) { return 0; }
        for j in 1..width { if (bytes[i+j] & 0xc0) != 0x80 { return 0; } }
        // A byte-oriented app can recognize an 8-bit CSI even in a UTF-8
        // continuation. Reject that exact end marker as well as ESC and U+009B.
        if mode == PasteMode.Bracketed && i+width+4 <= end && bytes[i+width-1] == 0x9b &&
           bytes[i+width..i+width+4] == "201~" { return 0; }
        for j in width { bytes[out+j] = bytes[i+j]; }
        out += width;
        i += width;
    }
    return out;
}

fn history_load(h: History&, term: u64, now: i64) -> bool {
    h.data.resize(history_bytes, 0);
    let n = st_pty_history_read(term, h.data[0]);
    if n == 0 && now < h.deadline { return false; }
    if n <= 0 {
        h.data.clear();
        h.phase = if n == -1 { HistoryPhase.Disabled } else if n == -3 { HistoryPhase.Empty } else { HistoryPhase.Unavailable };
        let unused = 0 as u8;
        st_pty_history_finish(term, unused, 0);
        return true;
    }
    var start = 0;
    for i in n {
        if h.data[i] != 0 { continue; }
        if i > start && i-start <= history_entry {
            // Share clipboard UTF-8/control validation, but keep newlines and
            // tabs literal: the result goes to an editor API, not a tty paste.
            if prepare_paste(h.data[start..i], PasteMode.Bracketed) == i-start {
                h.rows.push(HistoryRow { lo: start, hi: i });
            }
        }
        start = i+1;
        if h.rows.len >= history_items { break; }
    }
    h.phase = if h.rows.len == 0 { HistoryPhase.Empty } else { HistoryPhase.Ready };
    h.deadline = now+history_lifetime;
    history_filter(h);
    if h.phase == HistoryPhase.Empty { st_pty_history_finish(term, h.data[0], 0); }
    return true;
}

fn finish_paste(s: Session&, term: u64, view: u64, now: i64) {
    if s.paste.term == 0 { return; }
    if s.eof || s.paste.term != term { cancel_paste(s, view); return; }
    let size = st_view_paste_size(view);
    if size < 0 { return; }
    let target = s.paste.target;
    s.paste = PendingPaste { .. };
    if size == 0 { return; }
    var text: u8[>..] = [];
    text.resize(size, 0);
    if st_view_paste_take(view, text[0], size) != 1 { st_view_paste_cancel(view); return; }
    let mode = if target.bracketed != 0 { PasteMode.Bracketed } else { PasteMode.Plain };
    let len = prepare_paste(text, mode);
    if len == 0 || st_pty_paste(term, target, text[0], len as i32) != 1 { return; }
    s.echo.keys.clear();
    s.selection.clicks = 0;
    if wanted_scroll(s) != 0 {
        reset_scroll_input(s);
        shift_view(s, term, now, -wanted_scroll(s));
    }
}

fn route_mouse_epoch(s: Session&, epoch: u32) {
    if epoch != s.routed_mouse_epoch && s.mouse_route == route_app { s.mouse_route = route_ignore; }
    s.routed_mouse_epoch = epoch;
}

fn input_terminal(s: Session&, term: u64) -> Terminal {
    if s.sync_due == 0 { return s.terminal; }
    // PTY control modes are live even while the display snapshot is held.
    var live = Terminal { .. };
    st_pty_state(term, live);
    route_mouse_epoch(s, live.mouse_epoch);
    return live;
}

fn handle_pointer(s: Session&, term: u64, input: Input, view: u64) -> bool {
    let row = pointer_row(s, input);
    let col = pointer_col(s, input);
    let terminal = input_terminal(s, term);
    let reports = !s.search.active && terminal.mouse != 0 && (terminal.alternate != 0 || wanted_scroll(s) == 0);
    let forced = (input.key.mods & shift) != 0;
    if input.kind == input_motion {
        if s.mouse_route == route_local { extend_selection(s, row, col, input); }
        else if reports && ((s.mouse_route == route_app && terminal.mouse >= mouse_drag) ||
                            (input.buttons == 0 && terminal.mouse == mouse_move)) {
            // Passive mouse motion is common during typing; it has no edit
            // anchor of its own. A drag, by contrast, can change the edit site.
            if input.buttons != 0 { s.echo.keys.clear(); }
            return st_pty_mouse(term, row, col, 0, 0, input.key.mods) == 1;
        }
        return true;
    }
    if input.button < 1 || input.button > 3 { return true; }
    let down = input.kind == input_button_down;
    let bit = (1 as u32) << (input.button-1);
    // The first press routes the entire button chord; modifier changes cannot
    // turn a local drag into app button reports or swallow an app release.
    if down && input.buttons == bit {
        s.mouse_route = if reports && !forced { route_app } else if input.button == 1 { route_local } else { route_ignore };
        if s.mouse_route == route_local { begin_selection(s, row, col, input); }
        else { s.selection.clicks = 0; }
    }
    let route = s.mouse_route;
    if !down && input.buttons == 0 { s.mouse_route = 0; }
    if !s.search.active && route == route_app {
        s.echo.keys.clear();
        return st_pty_mouse(term, row, col, input.button, flag(down), input.key.mods) == 1;
    }
    if route == route_local && input.button == 1 && !down && s.selection.dragging {
        extend_selection(s, row, col, input);
        s.selection.dragging = false;
        if s.copy_on_select { copy_selection(s, term, view, input); }
    }
    return true;
}

fn at_scroll_edge(s: const Session&, delta: i64) -> bool {
    return if delta < 0 { wanted_scroll(s) == s.terminal.history } else { wanted_scroll(s) == 0 };
}

fn zoom_input(s: Session&, term: u64, view: u64, now: i64, input: Input) -> i32 {
    if input.kind != input_key { return 0; }
    let key = input.key;
    let width = s.grid.cell.width;
    let next = if key.ch == '+' && (key.mods == ctrl || key.mods == (ctrl | shift)) { width+1 }
               else if key.mods != ctrl { return 0; }
               else if key.ch == '=' { width+1 }
               else if key.ch == '-' { width-1 }
               else if key.ch == '0' { s.base_cell_width }
               else { return 0; };
    if input.physical == 0 { return 1; }
    if view != 0 { st_view_stop_repeat(view, input.serial); }
    let bounded = clamp(next, min_cell_w, max_cell_w);
    if !s.eof && bounded != width {
        if !resize_grid(s, term, s.grid.size, bounded, now) { return -1; }
        s.zoom_serial += 1;
    }
    return 1;
}

fn search_direction(key: Key) -> i32 {
    if key.mods != (ctrl | shift) { return 0; }
    if key.ch == 'f' || key.ch == 'F' { return 1; }
    if key.ch == 'b' || key.ch == 'B' { return -1; }
    return 0;
}

fn close_search(s: Session&, term: u64, now: i64) {
    let scroll = if s.search.origin_live { 0 } else {
        clamp(s.terminal.end-s.search.origin, 0, search_history(s))
    };
    let col = if scroll > 0 && s.search.origin >= s.terminal.end-search_history(s) { s.search.origin_col } else { 0 };
    s.search = Search { .. };
    if s.selection.dragging { clear_selection(s); }
    s.selection.clicks = 0;
    if s.mouse_route == route_local { s.mouse_route = route_ignore; }
    reset_scroll_input(s);
    shift_view(s, term, now, scroll-wanted_scroll(s));
    if s.sync_due == 0 { s.scroll_col = col; }
    s.dirty = true;
}

fn search_erase<T>(text: T&) {
    var end = text.len-1;
    while end > 0 && (text[end] & 0xc0) == 0x80 { end -= 1; }
    text.resize(end);
}

fn search_input(s: Session&, term: u64, view: u64, now: i64, input: Input, dir: i32) -> bool {
    let h: Search& = s.search;
    let key = input.key;
    if dir != 0 {
        if input.physical == 0 { return true; }
        if view != 0 { st_view_stop_repeat(view, input.serial); }
        if !h.active {
            if st_pty_mouse_reset(term) != 1 { return false; }
            cancel_paste(s, view);
            clear_selection(s);
            s.mouse_route = route_ignore;
            s.echo.keys.clear();
            reset_scroll_input(s);
            h.active = true;
            s.cursor_motion.at = 0;
            h.origin_live = wanted_scroll(s) == 0;
            h.origin = s.terminal.end-wanted_scroll(s);
            h.origin_col = if s.scroll_request >= 0 { 0 } else { s.scroll_col };
        }
        h.backward = dir < 0;
        h.scan_back = h.backward;
    } else if key.sym == escape && key.mods == 0 {
        if view != 0 { st_view_modal_input(view, 0); }
        close_search(s, term, now);
        return true;
    } else if (key.sym == 0xff0d || key.sym == 0xff8d) && key.mods <= shift {
        h.scan_back = h.backward != (key.mods == shift);
    } else {
        if key.sym == 0xff08 && key.mods == 0 && h.query.len > 0 {
            search_erase(h.query);
            search_erase(h.folded);
        } else if (key.mods & alt_or_ctrl) == 0 && key.ch >= 32 && (key.ch < 127 || key.ch >= 160) {
            var encoded: u8[..4] = [];
            append_utf8(encoded, key.ch);
            if encoded.len == 0 || encoded.len > h.query.cap-h.query.len { return true; }
            h.query.append(encoded);
            append_utf8(h.folded, search_lower(key.ch));
        } else { return true; }
        h.hit = SearchHit { .. };
        h.scan_back = h.backward;
    }
    if h.manual_scroll { reset_scroll_input(s); }
    h.manual_scroll = false;
    h.pending = true;
    if s.sync_due == 0 {
        let scroll = s.scroll;
        search_find(s, term);
        if scroll != s.scroll { snapshot(s, term, now, true); }
    }
    s.dirty = true;
    return true;
}

fn page_scroll(s: Session&, term: u64, at: i64, key: Key) -> bool {
    if key.mods != shift { return false; }
    let up = key.sym == 0xff55 || key.sym == 0xff9a;
    if !up && key.sym != 0xff56 && key.sym != 0xff9b { return false; }
    reset_scroll_input(s);
    shift_view(s, term, at, if up { s.grid.rows } else { -s.grid.rows });
    return true;
}

fn handle_input(s: Session&, term: u64, at: i64, input: Input, view: u64 = 0) -> bool {
    if input.kind == input_pointer_reset {
        if s.selection.dragging { clear_selection(s); }
        s.selection.clicks = 0;
        s.mouse_route = 0;
        reset_scroll_input(s);
        return st_pty_mouse_reset(term) == 1;
    }
    if input.kind == input_key {
        let dir = search_direction(input.key);
        if dir != 0 { return search_input(s, term, view, at, input, dir); }
    }
    if input.kind == input_button_down || input.kind == input_button_up || input.kind == input_motion {
        return handle_pointer(s, term, input, view);
    }
    let terminal = input_terminal(s, term);
    let main_screen = terminal.alternate == 0;
    let key = input.key;
    if input.kind == input_key {
        if key.mods == (ctrl | shift) && (key.ch == 'c' || key.ch == 'C') {
            copy_selection(s, term, view, input);
            return true;
        }
        if s.search.active {
            if main_screen && page_scroll(s, term, at, key) { s.selection.clicks = 0; return true; }
            return search_input(s, term, view, at, input, 0);
        }
        if key.mods == (ctrl | shift) && (key.ch == 'v' || key.ch == 'V') {
            begin_paste(s, term, view, input);
            return true;
        }
        // Do not leave asynchronous text behind a user interrupt or submit.
        if key.sym == 0xff0d || key.sym == 0xff8d ||
           ((key.mods & ctrl) != 0 && (key.ch == 'c' || key.ch == 'C' || key.ch == 'd' || key.ch == 'D' ||
            key.ch == 'm' || key.ch == 'M' || key.ch == 'j' || key.ch == 'J')) { cancel_paste(s, view); }
        s.selection.clicks = 0;
        if main_screen && page_scroll(s, term, at, key) { return true; }
        let word_erase = main_screen && key.sym == 0xff08 && key.mods == ctrl;
        let outgoing = if word_erase { Key { sym: 'w', ch: 'w', mods: ctrl } } else { key };
        let sent = st_pty_key(term, outgoing);
        if sent < 0 { return false; }
        if sent == 1 {
            if wanted_scroll(s) != 0 {
                reset_scroll_input(s);
                shift_view(s, term, at, -wanted_scroll(s));
            }
            offer_echo(s, term, key, at);
        }
        return true;
    }
    let reports = !s.search.active && terminal.mouse != 0 && (!main_screen || wanted_scroll(s) == 0) && s.mouse_route != route_local;
    let old_scroll = wanted_scroll(s);
    let old_wheel = s.wheel_rest;
    let old_axis = s.axis_rest;
    var sent = 0 as i64;
    let ok = apply_scroll(s, term, at, input, reports, main_screen, sent);
    if sent != 0 { s.echo.keys.clear(); }
    if developer_build && s.scroll_trace && (input.kind == input_wheel || input.kind == input_axis || input.kind == input_axis_stop) {
        let route = if reports { "tui" } else if main_screen { "history" } else { "ignored" };
        let kind = if input.kind == input_wheel { "wheel" } else if input.kind == input_axis { "axis" } else { "stop" };
        // Signed steps are applied rows (history) or queued mouse reports (TUI); positive is down.
        let offset = wanted_scroll(s);
        write_stderr(str("striker scroll goose kind=", kind, " delta=", input.delta, " route=", route,
            " steps=", if reports { sent } else { old_scroll-offset }, " offset=", old_scroll, "->", offset,
            " wheel_rest=", old_wheel, "->", s.wheel_rest, " axis_rest=", old_axis, "->", s.axis_rest, "\n"));
    }
    return ok;
}

fn apply_scroll(s: Session&, term: u64, at: i64, input: Input, reports: bool, main_screen: bool, sent: i64&) -> bool {
    // A stop ends the compositor gesture, not our sub-row quantization.
    if input.kind == input_axis_stop || input.delta == 0 || (!reports && !main_screen) { return true; }
    let wheel = input.kind == input_wheel;
    let unit = if wheel { 120 } else { s.grid.cell.height*fixed };
    var delta = input.delta;
    // Switching between detents and surface distance starts a new accumulator.
    if wheel {
        s.axis_rest = 0;
        // A previous direction's fraction must not swallow a full detent on reversal.
        if (s.wheel_rest < 0) == (delta < 0) { delta += s.wheel_rest; }
    } else {
        s.wheel_rest = 0;
        // On reversal, don't let part of an earlier gesture delay this one.
        if (s.axis_rest < 0) == (delta < 0) { delta += s.axis_rest; }
    }
    if !reports && delta != 0 && at_scroll_edge(s, delta) {
        reset_scroll_input(s);
        return true;
    }
    let steps = delta/unit;
    let rest = delta-steps*unit;
    if wheel { s.wheel_rest = rest; }
    else { s.axis_rest = rest; }
    if steps == 0 { return true; }
    if reports {
        let row = pointer_row(s, input);
        let col = pointer_col(s, input);
        let count = min(abs(steps), 256) as i32;
        if st_pty_wheel(term, row, col, flag(steps > 0), input.key.mods, count) != 1 { return false; }
        sent = if steps > 0 { count } else { -count };
        return true;
    }
    shift_view(s, term, at, -steps*(if wheel { s.lines_per_tick } else { 1 }));
    if at_scroll_edge(s, delta) { reset_scroll_input(s); }
    return true;
}

thread_fn deliver_notices() {
    loop {
        let job = qget<NoticeJob>();
        if !job.send { return; }
        let ok = st_send_notice(job.notice) == 1;
        assert(qput(NoticeDone { retry_at: if ok { 0 } else { clock_ns()+notice_backoff_ns } }));
    }
}

fn enable_notices(n: Notifier&, term: u64) {
    n.enabled = true;
    st_pty_set_notifications(term, 1);
}

fn dispatch_notice(n: Notifier&, term: u64) {
    var notice = Notice { .. };
    if st_pty_take_notice(term, notice) == 0 { return; }
    if n.busy {
        let done, ready = qpoll<NoticeDone>();
        if !ready { return; } // One in flight, no backlog.
        n.busy = false;
        n.next = max(n.next, done.retry_at);
    }
    let now = clock_ns();
    if now < n.next { return; }
    if n.worker < 0 {
        qlimit<NoticeJob>(1);
        qlimit<NoticeDone>(1);
        n.worker = thread_spawn(deliver_notices);
    }
    assert(qput(NoticeJob { send: true, notice: notice }));
    n.busy = true;
    n.next = now+notice_interval_ns;
}

fn stop_notices(n: const Notifier&) {
    if n.worker < 0 { return; }
    // The view and PTY are already closed. Let the last bounded call finish.
    if n.busy { qget<NoticeDone>(); }
    assert(qput(NoticeJob { .. }));
    assert(thread_wait(n.worker));
}

// Write before draining a bounded chunk. A busy renderer never causes this
// lane to wait for its queue, a driver call, or a compositor release.
fn pump(s: Session&, term: u64, now: i64, snapshot_view: bool = true) -> i64 {
    if s.eof { return 0; }
    if st_pty_flush(term) < -1 { return -1; }
    if st_pty_sync_expire(term, now) != 0 && snapshot_view { refresh(s, term, now, false); }
    var drained = 0;
    var unpublished = false;
    for i in 8 {
        var released = 0 as i32;
        let n = st_pty_read(term, released);
        if n == -1 {
            s.eof = true;
            if s.cursor_motion.at != 0 { s.cursor_motion.at = 0; s.dirty = true; }
            unpublished = unpublished || s.sync_due != 0;
            break;
        }
        if n < 0 { return -1; }
        if n == 0 { break; }
        drained += n;
        unpublished = true;
        if released != 0 && snapshot_view {
            refresh(s, term, now, false);
            unpublished = false;
        }
        if s.notices.enabled { dispatch_notice(s.notices, term); }
    }
    if unpublished && snapshot_view { refresh(s, term, now, false); }
    s.sync_due = st_pty_sync_deadline(term);
    return drained;
}

fn sync_wait(term: u64, now: i64, due: i64) -> i32 {
    // A checkpoint can leave bytes in userspace with no readable fd event.
    if st_pty_buffered(term) != 0 { return 0; }
    let sync = st_pty_sync_deadline(term);
    let next = if due == 0 { sync } else if sync == 0 { due } else { min(due, sync) };
    return if next == 0 { -1 as i32 } else { job_timeout(now, next) };
}

const keep_box = Rect { x: 12, y: 68, w: 166, h: 32 };
const quit_box = Rect { x: 190, y: 68, w: 110, h: 32 };

fn guard_layout(size: Size) -> GuardLayout {
    // A compositor may configure below the requested minimum (e.g. tiled).
    let xroom = if size.width > guard_w { size.width-2*guard_margin } else { size.width };
    let yroom = if size.height > guard_h { size.height-2*guard_margin } else { size.height };
    let scale = max(1, min(256, min(xroom*256/guard_w, yroom*256/guard_h)));
    return GuardLayout { x: (size.width-guard_w*scale/256)/2,
                         y: (size.height-guard_h*scale/256)/2, scale: scale };
}

fn place(l: GuardLayout, r: Rect) -> Rect {
    return Rect { x: l.x+r.x*l.scale/256, y: l.y+r.y*l.scale/256,
                  w: r.w*l.scale/256, h: r.h*l.scale/256 };
}

fn overlay_rect(out: Overlay[>..]&, r: Rect, color: u32, glyph: u32 = 0, cells: i32 = 0) {
    out.push(Overlay { x: r.x, y: r.y, w: r.w, h: r.h, color: color, glyph: glyph, cells: cells });
}

fn overlay_text(out: Overlay[>..]&, l: GuardLayout, x: i32, y: i32, text: const u8[:], color: u32) {
    for i in text.len {
        if text[i] != ' ' {
            overlay_rect(out, place(l, Rect { x: x+(i*9) as i32, y: y, w: 10, h: 20 }), color, text[i]);
        }
    }
}

fn job_feedback(s: const Session&) -> const u8[:] {
    if s.jobs.feedback == JobFeedback.Paste { return "Paste in progress; try again."; }
    if s.jobs.feedback == JobFeedback.Failed { return "Could not complete; kept open."; }
    if s.jobs.feedback == JobFeedback.Unavailable { return "Jobs unavailable on this display."; }
    if s.jobs.feedback == JobFeedback.Resumed { return "Resumed in its original window."; }
    if s.jobs.feedback == JobFeedback.Waiting { return "Opening parked session..."; }
    if s.jobs.phase == JobPhase.Replacement { return "Opening a fresh shell..."; }
    return "";
}



fn hint_room(s: const Session&) -> bool {
    // Prefer not to cover terminal ink or the cursor. The chip lives in surface
    // coordinates and never changes the PTY's cell grid or input hit-testing.
    let col = max(0, (s.grid.size.width-256-s.grid.inset.x)/s.grid.cell.width);
    let first = max(0, (s.grid.size.height-20-s.grid.inset.y)/s.grid.cell.height);
    for row in first..s.grid.rows {
        for c in col..s.grid.cols {
            let i = row*s.grid.cols+c;
            if i == s.cursor || visible_glyph(s.cells[i]) > ' ' { return false; }
        }
    }
    return true;
}

const picker_pad = 16;
const picker_list_y = 76;
const picker_row_h = 25;
const picker_footer_h = 36;
const picker_chrome_h = picker_list_y+picker_footer_h;
const history_ink = 0xfff6f9ff;
const history_muted = 0xffacbbce;
const picker_accent = 0xff83b9ec;
const picker_selected = 0xff304e70;
struct PickerLayout { origin: GuardLayout, w: i32, h: i32, rows: i32 }

fn picker_layout(size: Size, ready: bool) -> PickerLayout {
    let room_w = size.width-2*min(picker_pad, size.width/24);
    let room_h = size.height-2*min(picker_pad, size.height/24);
    let scale = max(1, min(256, min(room_w*256/352, room_h*256/(picker_chrome_h+picker_row_h))));
    let w = min(700, room_w*256/scale);
    let rows = clamp((room_h*256/scale-picker_chrome_h)/picker_row_h, 1, 10);
    let h = if ready { picker_chrome_h+rows*picker_row_h } else { 116 };
    return PickerLayout { origin: GuardLayout { x: (size.width-w*scale/256)/2,
                                                   y: (size.height-h*scale/256)/2, scale: scale },
                           w: w, h: h, rows: rows };
}

fn history_text(out: Overlay[>..]&, l: GuardLayout, r: Rect, text: const u8[:], color: u32) {
    let step = r.h/2;
    let cols = r.w/step;
    if cols == 0 { return; }
    let clipped = history_columns(text, cols) > cols;
    let limit = if clipped { cols-1 } else { cols };
    var col = 0 as i32;
    var i = 0;
    var prev = Rect { .. };
    while i < text.len {
        let cp = history_next(text, i);
        let width = st_history_width(cp);
        if col+width > limit { break; }
        if width > 0 { prev = Rect { x: r.x+col*step, y: r.y, w: width*step, h: r.h }; }
        if cp != ' ' && prev.w > 0 {
            let glyph = if cp == 10 { 0x21b5 as u32 } else if cp == 13 { 0x240d as u32 } else if cp == 9 { 0x21e5 as u32 } else { cp };
            let cells = prev.w/step;
            overlay_rect(out, place(l, prev), color, glyph, if width == 0 { -cells } else { cells });
        }
        col += width;
    }
    if clipped { overlay_rect(out, place(l, Rect { x: r.x+col*step, y: r.y, w: step, h: r.h }), color, 0x2026, 1); }
}

fn history_field(h: const History&, l: GuardLayout, w: i32, out: Overlay[>..]&) {
    overlay_rect(out, place(l, Rect { x: picker_pad, y: 36, w: w, h: 31 }), 0xff0e1827);
    overlay_rect(out, place(l, Rect { x: picker_pad, y: 66, w: w, h: 1 }), 0xff547da3);
    let r = Rect { x: picker_pad+10, y: 41, w: w-20, h: 20 };
    if h.query.len == 0 {
        history_text(out, l, r, "Type to filter", history_muted);
        return;
    }
    field_text(out, l, r, h.query[..], history_ink);
}

fn field_text(out: Overlay[>..]&, l: GuardLayout, box: Rect, text: const u8[:], ink: u32) {
    var r = box;
    var start = 0;
    let step = r.h/2;
    let limit = r.w/step;
    if limit <= 0 { return; }
    var cols = history_columns(text, (text.len*2) as i32);
    if cols > limit {
        while cols > limit-1 { cols -= st_history_width(history_next(text, start)); }
        while start < text.len {
            var next = start;
            if st_history_width(history_next(text, next)) > 0 { break; }
            start = next;
        }
        overlay_rect(out, place(l, Rect { x: r.x, y: r.y, w: step, h: r.h }), history_muted, 0x2026, 1);
        r.x += step;
        r.w -= step;
    }
    history_text(out, l, r, text[start..], ink);
}

fn picker_chrome(out: Overlay[>..]&, layout: PickerLayout, title: const u8[:], footer: const u8[:]) {
    let l = layout.origin;
    let w = layout.w-2*picker_pad;
    overlay_rect(out, place(l, Rect { x: 0, y: 0, w: layout.w, h: layout.h }), 0xff516984);
    overlay_rect(out, place(l, Rect { x: 1, y: 1, w: layout.w-2, h: layout.h-2 }), 0xff182335);
    history_text(out, l, Rect { x: picker_pad, y: 9, w: w, h: 20 }, title, history_ink);
    overlay_rect(out, place(l, Rect { x: picker_pad, y: layout.h-32, w: w, h: 1 }), 0xff33465b);
    history_text(out, l, Rect { x: picker_pad, y: layout.h-26, w: w, h: 20 }, footer, 0xffd6e1f1);
}

fn picker_count(out: Overlay[>..]&, layout: PickerLayout, picked: i32, count: i32) {
    var text: u8[..12] = [];
    if count > 0 {
        picker_number(text, picked+1);
        text.append(" / ");
    }
    picker_number(text, count);
    let w = (text.len*10) as i32;
    history_text(out, layout.origin, Rect { x: layout.w-picker_pad-w, y: 9, w: w, h: 20 }, text, history_ink);
}

fn picker_number(out: u8[..12]&, n: i32) {
    if n >= 100 { out.push(('0'+n/100) as u8); }
    if n >= 10 { out.push(('0'+n/10%10) as u8); }
    out.push(('0'+n%10) as u8);
}

fn picker_row_box(layout: PickerLayout, row: i32) -> Rect {
    Rect { x: picker_pad, y: picker_list_y+picker_row_h*row, w: layout.w-2*picker_pad, h: picker_row_h-1 }
}

fn picker_row(out: Overlay[>..]&, layout: PickerLayout, row: i32, text: const u8[:], selected: bool) {
    let l = layout.origin;
    let box = picker_row_box(layout, row);
    if selected {
        overlay_rect(out, place(l, box), picker_selected);
        overlay_rect(out, place(l, Rect { x: box.x, y: box.y, w: 3, h: box.h }), picker_accent);
    }
    history_text(out, l, Rect { x: box.x+10, y: box.y+2, w: box.w-20, h: 20 }, text,
                 if selected { history_ink } else { 0xffd6e1f1 });
}

fn history_panel(h: const History&, layout: PickerLayout, out: Overlay[>..]&) {
    let l = layout.origin;
    let w = layout.w-2*picker_pad;
    let footer = if h.phase != HistoryPhase.Ready { "Enter / Esc Close" }
                 else if h.matches.len == 0 { "Esc Close" }
                 else { "Up/Down  Enter Insert  Esc Close" };
    picker_chrome(out, layout, "Command history", footer);
    if h.phase != HistoryPhase.Ready {
        let msg = if h.phase == HistoryPhase.Loading { "Waiting for the shell..." }
                  else if h.phase == HistoryPhase.Disabled { "History disabled or unavailable" }
                  else if h.phase == HistoryPhase.Empty { "No usable history entries" }
                  else { "Needs an enabled shell prompt" };
        history_text(out, l, Rect { x: picker_pad, y: 47, w: w, h: 20 }, msg, history_muted);
        return;
    }
    history_field(h, l, w, out);
    if h.matches.len == 0 {
        history_text(out, l, Rect { x: picker_pad+10, y: picker_list_y+2, w: w-20, h: 20 }, "No matching commands", history_muted);
        return;
    }
    picker_count(out, layout, h.position.picked, h.matches.len as i32);
    for i in min(layout.rows, h.matches.len as i32-h.position.first) {
        let index = h.position.first+i;
        let row = h.rows[h.matches[index]];
        picker_row(out, layout, i, h.data[row.lo..row.hi], index == h.position.picked);
    }
}

fn can_park(s: const Session&) -> bool {
    return s.jobs.available && !s.eof;
}

fn jobs_panel(s: const Session&, layout: PickerLayout, out: Overlay[>..]&) {
    let j: const Jobs& = s.jobs;
    let l = layout.origin;
    let w = layout.w-2*picker_pad;
    let feedback = job_feedback(s);
    let footer = if feedback.len > 0 { feedback }
                 else if j.count == 0 { "Esc Close" } else { "Up/Down  Enter Resume  Esc Close" };
    picker_chrome(out, layout, "Parked jobs", footer);
    picker_count(out, layout, j.position.picked, j.count);
    overlay_rect(out, place(l, Rect { x: picker_pad, y: 36, w: w, h: 31 }), 0xff0e1827);
    overlay_rect(out, place(l, Rect { x: picker_pad, y: 66, w: w, h: 1 }), 0xff547da3);
    if !can_park(s) {
        history_text(out, l, Rect { x: picker_pad+10, y: 41, w: w-20, h: 20 }, "Park unavailable", history_muted);
    } else {
        history_text(out, l, Rect { x: picker_pad+10, y: 41, w: 100, h: 20 }, "P Park:", picker_accent);
        let label = if j.shell_idle { shell_job } else if j.current_loading { "Reading command…" }
                    else if j.current.len > 0 { j.current[..] } else { unknown_job };
        history_text(out, l, Rect { x: picker_pad+100, y: 41, w: w-110, h: 20 }, label, history_ink);
    }
    if j.count == 0 {
        let text = if j.listing { "Loading parked jobs…" }
                   else if j.feedback == JobFeedback.Unavailable { "Parked jobs unavailable" } else { "No parked jobs" };
        picker_row(out, layout, 0, text, false);
    }
    for i in min(layout.rows, j.count-j.position.first) {
        let index = j.position.first+i;
        let label = &j.entries[index].label;
        picker_row(out, layout, i, if label.len > 0 { label[..] } else { unknown_job }, index == j.position.picked);
    }
}

fn history_layout_test() {
    let command = "printf '%s' 'é中' | sed 's/alpha/beta/' > one-two-three-four-five-six-seven-eight-nine-ten.txt";
    let normal = Size { width: 960, height: 540 };
    let compact = Size { width: 447, height: 234 };
    let large = picker_layout(normal, true);
    let small = picker_layout(compact, true);
    assert(large.w == 700 && large.rows == 10 && small.w >= 400 && small.rows == 4);
    assert(picker_layout(initial_size, true).rows == 9);
    var h = History { phase: HistoryPhase.Ready, .. };
    for i in 14 {
        let lo = h.data.len;
        h.data.append(command);
        h.rows.push(HistoryRow { lo: lo, hi: h.data.len });
    }
    history_filter(h);
    for i in 12 { history_move(h, 1, large.rows); }
    assert(h.position.picked == 12 && h.position.first == 3);
    history_reveal(h, small.rows);
    assert(h.position.picked == 12 && h.position.first == 9);
    var out: Overlay[>..] = [];
    for layout in [large, small] {
        history_reveal(h, layout.rows);
        history_panel(h, layout, out);
        let panel = out[0];
        var wide = false;
        var mark = false;
        var ellipsis_x = 0 as i32;
        var highlights = 0;
        for item in out {
            assert(item.x >= panel.x && item.x+item.w <= panel.x+panel.w &&
                   item.y >= panel.y && item.y+item.h <= panel.y+panel.h);
            if item.glyph != 0 { assert(item.h == 20 && (item.w == 10 || item.w == 20)); }
            wide = wide || (item.glyph == 0x4e2d && item.cells == 2 && item.w == 20);
            mark = mark || (item.glyph == 0x0301 && item.cells == -1);
            if item.glyph == 0x2026 { ellipsis_x = item.x-panel.x; }
            if item.color == picker_selected {
                assert(item.y-panel.y == picker_list_y+(h.position.picked-h.position.first)*picker_row_h);
                highlights += 1;
            }
        }
        assert(wide && mark && ellipsis_x >= layout.w-56 && highlights == 1);
        out.clear();
    }
    assert(h.position.picked == 12 && h.position.first == 9);
    history_reveal(h, large.rows);
    assert(h.position.picked == 12 && h.position.first == 4);
    for i in 30 { h.query.append("中"); }
    h.query.push('Z');
    history_field(h, small.origin, small.w-2*picker_pad, out);
    assert(out[2].glyph == 0x2026 && out[out.len-1].glyph == 'Z');
    out.clear();
    let edge = Rect { x: 0, y: 0, w: 30, h: 20 };
    let l = GuardLayout { scale: 256, .. };
    history_text(out, l, edge, "A中", history_ink);
    assert(out.len == 2 && out[1].glyph == 0x4e2d && out[1].x+out[1].w == edge.w);
    out.clear();
    history_text(out, l, edge, "AB中", history_ink);
    assert(out.len == 3 && out[2].glyph == 0x2026 && out[2].x+out[2].w == edge.w);
    print("History layout: adaptive geometry, resize selection and UTF-8 clipping verified");
}

fn jobs_layout_test() {
    var label: u8[..job_label_bytes] = [];
    argv_label(label, "curl", "/usr/bin/curl\0--Password\0synthetic-one\0--API_TOKEN=synthetic-two\0-uuser:synthetic\0https://user:synthetic@local.test/\0safe\0");
    assert(label == "curl --Password *** --API_TOKEN=*** -u*** https://***@local.test/ safe");
    argv_label(label, "curl", "curl\0-HAuthorization:synthetic\0--header=synthetic\0https://local.test/?token=synthetic\0safe\0");
    assert(label == "curl -H*** --header=*** *** safe");
    argv_label(label, "bash", "bash\0-lc\0not original shell text\0");
    assert(label == "bash -lc ***");
    var raw: u8[>..] = [];
    raw.append("tool\0A\n");
    raw.push(255);
    raw.push(27);
    raw.append("B\0partial");
    var exe: u8[>..] = [];
    exe.append("to");
    push_utf8(exe, 0x202e);
    exe.append("ol");
    argv_label(label, exe, raw);
    assert(label == "to?ol A?�?B…");
    raw.clear();
    raw.append("tool\0");
    for i in 80 { raw.append("中"); }
    raw.push(0);
    argv_label(label, "tool", raw);
    assert(label.len <= job_label_bytes && ends_with(label[..], "中…"));
    var wire: u8[..job_label_bytes] = [];
    job_label(wire, label[..]);
    assert(wire == label);
    argv_label(label, "", raw);
    assert(label.len == 0);

    var s = Session { grid: grid_for(Size { width: 300, height: 160 }), prompt: prompt_jobs, .. };
    let j: Jobs& = s.jobs;
    assert(job_hint(j, 10, true, 0) && j.hint_eligible && !j.hint);
    job_hint(j, 10, true, hint_ns-1);
    assert(!j.hint);
    job_hint(j, 10, true, hint_ns);
    assert(j.hint);
    job_hint(j, 10, true, hint_ns+hint_lifetime-1);
    assert(j.hint);
    job_hint(j, 10, true, hint_ns+hint_lifetime);
    assert(!j.hint);
    job_hint(j, 0, false, 20_000_000_000);
    job_hint(j, 10, true, 21_000_000_000);
    job_hint(j, 10, true, 30_000_000_000);
    assert(!j.hint);
    job_hint(j, 11, true, 31_000_000_000);
    job_hint(j, 11, true, 35_000_000_000);
    assert(j.hint);
    job_hint(j, 11, false, 36_000_000_000);
    job_hint(j, 11, true, 41_000_000_000);
    assert(!j.hint);
    let away = 42_000_000_000;
    job_hint(j, 0, false, away);
    job_hint(j, 11, true, away+hint_away);
    job_hint(j, 11, true, away+hint_away+hint_ns);
    assert(j.hint);

    let layout = picker_layout(s.grid.size, true);
    assert(layout.origin.scale < 256 && layout.rows >= 2);
    j.count = 14;
    for i in j.count { j.entries[i].id = (100+i) as u64; }
    copy_label(j.entries[7].label, "job七");
    picker_scroll(j.position, j.count, layout.rows, 6);
    var out: Overlay[>..] = [];
    jobs_panel(s, layout, out);
    var highlights = 0;
    var named = false;
    for item in out {
        assert(item.x >= 0 && item.y >= 0 && item.x+item.w <= s.grid.size.width && item.y+item.h <= s.grid.size.height);
        if item.color == picker_selected { highlights += 1; }
        if item.glyph == 0x4e03 { named = true; }
    }
    assert(highlights == 1 && named);
    let row = place(layout.origin, picker_row_box(layout, 1));
    let down = Input { kind: input_button_down, x: (row.x+1)*fixed, y: (row.y+1)*fixed, button: 1, .. };
    let up = Input { kind: input_button_up, x: down.x, y: down.y, button: 1, .. };
    assert(jobs_input(s, down, true) == 0);
    jobs_input(s, Input { kind: input_wheel, delta: 120, .. }, true);
    assert(jobs_input(s, up, true) == 0);
    assert(jobs_input(s, down, true) == 0 && jobs_input(s, up, true) == 4);
    assert(j.entries[j.position.picked].id == 108);
    print("Jobs: hint lifecycle, bounded redaction, scaled rows and click identity verified");
}

fn search_overlay(s: const Session&, out: Overlay[>..]&) {
    let h: const Search& = s.search;
    let size = s.grid.size;
    let ch = s.grid.cell.height;
    let hit_y = s.grid.inset.y+(h.hit.row-s.terminal.end+s.scroll)*ch;
    let bottom = max(0, size.height-24);
    let hit_end = min(hit_y+ch, size.height);
    let top_overlap = min(hit_end, 24)-max(hit_y, 0);
    let bottom_overlap = hit_end-max(hit_y, bottom);
    let y = if h.hit.lo >= 0 && bottom_overlap > max(0, top_overlap) { 0 } else { bottom };
    let layout = GuardLayout { x: 0, y: y, scale: 256 };
    let label = if h.backward { "Find back:" } else { "Find fwd:" };
    let status = if h.query.len == 0 { "" } else if h.pending { "Searching" }
                 else if h.hit.lo < 0 { "No match" } else { "" };
    overlay_rect(out, Rect { x: 0, y: y, w: size.width, h: 24 }, 0xff142237);
    let label_w = 10*(label.len as i32);
    let status_w = 10*(status.len as i32);
    let status_x = size.width-6-status_w;
    history_text(out, layout, Rect { x: 6, y: 2, w: min(label_w, max(0, status_x-12)), h: 20 }, label, 0xff83b9ec);
    if status_w <= size.width-12 {
        history_text(out, layout, Rect { x: status_x, y: 2, w: status_w, h: 20 }, status, 0xffffd398);
    }
    let start_x = label_w+12;
    let r = Rect { x: start_x, y: 2, w: max(0, status_x-start_x-6), h: 20 };
    if h.query.len == 0 { history_text(out, layout, r, "Type to search", history_muted); }
    else {
        var i = 0;
        if st_history_width(history_next(h.query, i)) == 0 {
            var text: u8[>..] = [];
            text.append("◌"); text.append(h.query);
            field_text(out, layout, r, text, history_ink);
        } else { field_text(out, layout, r, h.query[..], history_ink); }
    }
}

fn config_cstr(bytes: const u8[:]) -> const u8[:] {
    var end = 0;
    while end < bytes.len && bytes[end] != 0 { end += 1; }
    return bytes[..end];
}

fn config_text(text: const u8[:], out: u8[>..]&) {
    var i = 0;
    while i < text.len {
        let cp = history_next(text, i);
        if cp < 32 || (cp >= 127 && cp < 160) || cp == 0x2028 || cp == 0x2029 { out.push(' '); }
        else { append_utf8(out, cp); }
    }
}

fn config_error_overlay(s: const Session&, out: Overlay[>..]&) {
    if !s.config_error { return; }
    let size = s.grid.size;
    let width = min(720, size.width-8);
    if width < 38 || size.height < 28 { return; }
    let two_lines = size.height >= 48;
    let height: i32 = if two_lines { 44 } else { 24 };
    let x = (size.width-width)/2;
    let y = max(0, size.height-height-4);
    overlay_rect(out, Rect { x: x, y: y, w: width, h: height }, 0xff382326);
    let l = GuardLayout { x: x+6, y: y+2, scale: 256 };
    var label: u8[>..] = [];
    let report = &s.config_report;
    config_text(config_cstr(report.path), label);
    if report.line > 0 { label.append(str(":", report.line, ":")); }
    var text: u8[>..] = [];
    config_text(config_cstr(report.message), text);
    if two_lines {
        field_text(out, l, Rect { x: 0, y: 0, w: width-12, h: 20 }, label, 0xffffd3b8);
        history_text(out, l, Rect { x: 0, y: 20, w: width-12, h: 20 }, text, 0xffffe9dd);
    } else {
        label.append(" ");
        label.append(text);
        history_text(out, l, Rect { x: 0, y: 0, w: width-12, h: 20 }, label, 0xffffd3b8);
    }
}

fn guard_overlay(s: const Session&, out: Overlay[>..]&) {
    if s.prompt == 0 {
        if s.search.active { search_overlay(s, out); return; }
        if s.jobs.hint && s.scroll == 0 && s.grid.size.width >= 264 && hint_room(s) {
            let x = s.grid.size.width-251;
            let y = s.grid.size.height-20;
            overlay_rect(out, Rect { x: x-5, y: y+1, w: 252, h: 18 }, 0xff223040);
            overlay_text(out, GuardLayout { x: x, y: y, scale: 256 }, 0, 0, "Park job - Ctrl+Shift+J", 0xffacbbce);
        }
        return;
    }
    let size = s.grid.size;
    overlay_rect(out, Rect { x: 0, y: 0, w: size.width, h: size.height }, 0x9a080e18);
    if s.prompt == prompt_history {
        history_panel(s.history, picker_layout(size, s.history.phase == HistoryPhase.Ready), out);
        return;
    }
    if s.prompt == prompt_jobs { jobs_panel(s, picker_layout(size, true), out); return; }
    let l = guard_layout(size);
    overlay_rect(out, place(l, Rect { x: 0, y: 0, w: guard_w, h: guard_h }), 0xff657a95);
    overlay_rect(out, place(l, Rect { x: 1, y: 1, w: guard_w-2, h: guard_h-2 }), 0xff182335);
    overlay_text(out, l, 12, 8, "Close terminal?", 0xfff6f9ff);
    let detail = if s.prompt == guard_job { "A foreground job is running." }
                 else if s.prompt == guard_program { "A program is still running." }
                 else { "Could not verify the PTY is idle" };
    overlay_text(out, l, 12, 34, detail, 0xffd6e1f1);
    overlay_rect(out, place(l, keep_box), 0xff37608e);
    overlay_rect(out, place(l, quit_box), 0xff66343d);
    overlay_text(out, l, 41, 74, "Keep running", 0xffffffff);
    overlay_text(out, l, 227, 74, "Quit", 0xfffff3f3);
    let feedback = job_feedback(s);
    if feedback.len > 0 { overlay_text(out, l, 12, 104, feedback, 0xfff4cc93); }
    else if can_park(s) {
        overlay_rect(out, place(l, Rect { x: 230, y: 103, w: 70, h: 25 }), 0xff375d58);
        overlay_text(out, l, 12, 106, "Esc: Keep  Shift+Q: Quit", 0xffd6e1f1);
        overlay_text(out, l, 234, 106, "P: Park", 0xffffffff);
    } else { overlay_text(out, l, 12, 104, "Enter/Esc: Keep   Shift+Q: Quit", 0xffd6e1f1); }
}

fn inside(r: Rect, input: Input) -> bool {
    return input.x >= r.x*fixed && input.y >= r.y*fixed &&
           input.x < (r.x+r.w)*fixed && input.y < (r.y+r.h)*fixed;
}

// 0: consumed; 1: keep; 2: quit; 3: park; 4: resume. A click must start and end on the same
// button, after a compositor frame with this specific prompt.
fn guard_input(s: Session&, input: Input, visible: bool) -> i32 {
    if input.kind == input_key && input.key.mods == 0 {
        if input.key.sym == escape { return 1; }
        if input.key.sym == 0xff0d || input.key.sym == 0xff8d {
            return if s.prompt != prompt_jobs { 1 }
                   else if input.physical != 0 && visible && s.jobs.count > 0 && !s.jobs.listing { 4 } else { 0 };
        }
    }
    if input.kind == input_pointer_reset { s.pressed = 0; }
    if s.prompt == prompt_jobs { return jobs_input(s, input, visible); }
    if !visible { return 0; }
    if input.kind == input_key && input.physical != 0 {
        if input.key.mods == shift && (input.key.ch == 'Q' || input.key.ch == 'q') { return 2; }
        if input.key.mods == 0 && input.key.ch == 'p' && can_park(s) { return 3; }
    }
    if input.button == 1 && (input.kind == input_button_down || input.kind == input_button_up) {
        let l = guard_layout(s.grid.size);
        let hit = if inside(place(l, keep_box), input) { 1 as i32 }
               else if inside(place(l, quit_box), input) { 2 as i32 }
               else if can_park(s) && job_feedback(s).len == 0 &&
                       inside(place(l, Rect { x: 230, y: 103, w: 70, h: 25 }), input) { 3 as i32 }
               else { 0 as i32 };
        let click = input.kind == input_button_up && s.pressed == hit;
        s.pressed = if input.kind == input_button_down { hit } else { 0 };
        if click { return hit; }
    }
    return 0;
}

fn jobs_rows_changed(s: Session&) {
    s.guard_serial += 1;
    s.guard_frame = 0;
    s.pressed = 0;
    s.dirty = true;
}

fn jobs_input(s: Session&, input: Input, visible: bool) -> i32 {
    let j: Jobs& = s.jobs;
    let layout = picker_layout(s.grid.size, true);
    if input.kind == input_key && visible && input.physical != 0 && can_park(s) &&
       ((input.key.mods == 0 && input.key.ch == 'p') || (input.key.mods == shift && input.key.ch == 'P')) { return 3; }
    if input.kind == input_key && input.key.mods == 0 {
        let step = if input.key.sym == 0xff52 { -1 } else if input.key.sym == 0xff54 { 1 } else { 0 };
        if step != 0 && !j.listing {
            let first = j.position.first;
            let picked = j.position.picked;
            picker_move(j.position, j.count, layout.rows, step as i32);
            if first != j.position.first { jobs_rows_changed(s); }
            else if picked != j.position.picked { s.dirty = true; }
        }
    }
    if input.kind == input_axis_stop { reset_scroll_input(s); }
    if !j.listing && (input.kind == input_wheel || input.kind == input_axis) {
        let wheel = input.kind == input_wheel;
        let unit = if wheel { 120 } else { max(1, picker_row_h*layout.origin.scale) };
        var delta = input.delta;
        let rest = if wheel { s.wheel_rest } else { s.axis_rest };
        if (rest < 0) == (delta < 0) { delta += rest; }
        s.wheel_rest = if wheel { delta%unit } else { 0 };
        s.axis_rest = if wheel { 0 } else { delta%unit };
        let first = j.position.first;
        picker_scroll(j.position, j.count, layout.rows, clamp(delta/unit, -job_limit, job_limit) as i32);
        if first != j.position.first { jobs_rows_changed(s); }
    }
    if input.button == 1 && (input.kind == input_button_down || input.kind == input_button_up) {
        var hit = 0 as i32;
        if visible && !j.listing {
            for i in min(layout.rows, j.count-j.position.first) {
                if inside(place(layout.origin, picker_row_box(layout, i)), input) {
                    hit = j.position.first+i+1;
                    break;
                }
            }
        }
        let click = hit != 0 && input.kind == input_button_up && s.pressed == hit;
        s.pressed = if input.kind == input_button_down { hit } else { 0 };
        if click { j.position.picked = hit-1; return 4; }
    }
    return 0;
}

fn set_guard(s: Session&, view: u64, reason: i32, preserve_paste: bool = false) {
    if !preserve_paste { cancel_paste(s, view); }
    if s.prompt == prompt_jobs && reason != prompt_jobs { cancel_jobs_panel(s.jobs); }
    s.prompt = reason;
    if reason == 0 { s.jobs.feedback = JobFeedback.None; }
    clear_selection(s);
    s.mouse_route = route_ignore;
    s.guard_serial += 1;
    s.guard_frame = 0;
    s.pressed = 0;
    s.dirty = true;
    s.echo.keys.clear();
    reset_scroll_input(s);
    st_view_modal_input(view, if reason == prompt_history || reason == prompt_jobs { 2 } else { flag(reason != 0) });
}

fn close_history(s: Session&, term: u64, view: u64, now: i64, insert: bool) {
    let h: History& = s.history;
    if insert && h.phase == HistoryPhase.Ready && h.matches.len != 0 {
        let row = h.rows[h.matches[h.position.picked]];
        if st_pty_history_finish(term, h.data[row.lo], (row.hi-row.lo) as i32) == 1 && s.scroll != 0 {
            shift_view(s, term, now, -s.scroll);
        }
    } else {
        let unused = 0 as u8;
        st_pty_history_finish(term, unused, 0);
    }
    // Clear the working snapshot, including rows filtered out of view.
    for i in h.data.len { h.data[i] = 0; }
    s.history = History { .. };
    set_guard(s, view, 0);
}

fn history_input(s: Session&, term: u64, view: u64, now: i64, input: Input) -> bool {
    if input.kind == input_close || (input.kind == input_key && input.key.mods == 0 && input.key.sym == escape) {
        close_history(s, term, view, now, false);
        return true;
    }
    if input.kind != input_key { return false; }
    let h: History& = s.history;
    let key = input.key;
    if key.mods == 0 && (key.sym == 0xff0d || key.sym == 0xff8d) {
        if input.physical == 0 { return false; }
        if h.phase == HistoryPhase.Ready && (s.guard_frame == 0 || input.delta < s.guard_frame || h.matches.len == 0) { return false; }
        close_history(s, term, view, now, true);
        return true;
    }
    if h.phase != HistoryPhase.Ready { return false; }
    if key.mods == 0 && (key.sym == 0xff52 || key.sym == 0xff54) {
        history_move(h, if key.sym == 0xff52 { -1 } else { 1 }, picker_layout(s.grid.size, true).rows);
    } else if key.mods == 0 && key.sym == 0xff08 && h.query.len > 0 {
        var end = h.query.len-1;
        while end > 0 && (h.query[end] & 0xc0) == 0x80 { end -= 1; }
        h.query.resize(end, 0);
        history_filter(h);
    } else if (key.mods & alt_or_ctrl) == 0 && key.ch >= 32 && (key.ch < 127 || key.ch >= 160) && h.query.len <= history_query-4 {
        var encoded: u8[>..] = [];
        append_utf8(encoded, key.ch);
        h.query.append(encoded);
        history_filter(h);
    } else { return false; }
    s.dirty = true;
    return false;
}

fn search_span(s: const Session&) -> Span {
    let hit = s.search.hit;
    if !s.search.active || hit.lo < 0 { return Span { lo: 0, hi: -1 }; }
    return Span { lo: hit.row*s.grid.cols+hit.lo, hi: hit.last*s.grid.cols+hit.hi-1 };
}

fn schedule(s: Session&, now: i64, force: bool) -> bool {
    if s.outstanding || s.render_config_busy { return false; }
    var slot = -1 as i32;
    for i in slots {
        if !s.busy[i] { slot = i as i32; break; }
    }
    if slot < 0 { return false; }
    let duration = if s.typing_animation == typing_bounce { bounce_ns } else { pop_fade_ns };
    var animating = false;
    for i in s.last.len {
        if s.last[i].at != 0 {
            if now-s.last[i].at < duration { animating = true; }
            else { s.last[i].at = 0; s.dirty = true; }
        }
    }
    let cursor = if s.search.active { Cursor { .. } } else { cursor_frame(s.cursor_motion, s.cursor_animation_strength, now) };
    if s.cursor_motion.at != 0 && cursor.trail_alpha == 0 { s.cursor_motion.at = 0; s.dirty = true; }
    if !force && !s.dirty && !animating && cursor.trail_alpha == 0 { return false; }
    var cells: Paint[>..] = [];
    let top = view_start(s);
    let hit = search_span(s);
    for i in s.cells.len {
        let selected = s.selection.active && top+i >= s.selection.range.lo && top+i <= s.selection.range.hi;
        var paint = paint_cell(s.cells[i], s.paper);
        if selected { paint.ink = 0xfff5f8ff; paint.paper = select_paper; }
        else if top+i >= hit.lo && top+i <= hit.hi { paint.ink = 0xff201500; paint.paper = 0xffffca61; }
        else if s.last[i].at != 0 { apply_typing(paint, s.typing_animation, now-s.last[i].at); }
        cells.push(paint);
    }
    var overlay: Overlay[>..] = [];
    guard_overlay(s, overlay);
    config_error_overlay(s, overlay);
    let job = Job { slot: slot, grid: s.grid, cursor: cursor, revision: s.revision,
                    reexport: flag(s.slot_revision[slot] != s.revision), paper: s.paper, cells: copy(cells),
                    prompt_serial: s.guard_serial, overlay: copy(overlay), reset_targets: s.reset_targets, zoom_serial: s.zoom_serial };
    if !qput(job) { return false; }
    s.reset_targets = false;
    s.busy[slot] = true;
    s.draw_slot = slot;
    s.outstanding = true;
    s.dirty = false;
    return true;
}

fn stop_renderer(s: const Session&, worker: i64, wake: i32) {
    // If closing with a render job outstanding, let its result arrive before
    // reusing the one-entry queue for the stop sentinel.
    if s.outstanding {
        let abandoned = qget<Done>();
        st_close_fd(abandoned.dma.fd);
        const if developer_build { let pixels, got_pixels = qpoll<Pixels>(); }
    }
    qpoll<Job>();
    assert(qput(Job { slot: -1, .. }));
    assert(thread_wait(worker));
    qpoll<Job>();
    if s.render_config_busy {
        qpoll<PrepareFont>();
        qpoll<PreparedFont>();
    }
    let unused, pending = qpoll<Done>();
    if pending { st_close_fd(unused.dma.fd); }
    qpoll<RenderReady>();
    st_close_fd(wake);
}

fn release(s: Session&, slot: i32) {
    assert(slot >= 0 && slot < slots && s.busy[slot]);
    s.busy[slot] = false;
}

fn starts(s: const Session&, row: i64, text: const u8[:]) -> bool {
    if row >= s.grid.rows || text.len > s.grid.cols { return false; }
    for i in text.len { if s.cells[row*s.grid.cols+i].glyph != text[i] { return false; } }
    return true;
}

fn await_row(s: Session&, term: u64, row: i64, text: const u8[:]) {
    let limit = clock_ns()+1_000_000_000;
    while !starts(s, row, text) {
        let now = clock_ns();
        require(now < limit && pump(s, term, now) >= 0 && !s.eof, str("scroll fixture did not respond: ", text));
        if !starts(s, row, text) { assert(st_wait(0, st_pty_fd(term), st_pty_pending(term), -1, -1, 10) == 1); }
    }
}

fn shell_utf8_test() {
    // Exercise the canonical tty path too: erase a wide character as a unit,
    // then have an isolated POSIX shell read and print the surviving line.
    let grid = grid_for(initial_size);
    let argv = "/bin/sh\0-c\0stty echo erase '^?' || exit 1; printf 'READY>'; IFS= read -r echo || exit 1; stty -echo || exit 1; printf 'SECRET>'; IFS= read -r line || exit 1; printf 'OUT:%s.\\n' \"$line\"; read -r end\0";
    let term = st_pty_open(argv[0], argv.len as i32, grid, 1);
    assert(term != 0);
    var s = Session { grid: grid, .. };
    refresh(s, term, 1, true);
    typing_wait(s, term, '>', 5, 6);
    type_key(s, term, Key { ch: 'X', .. });
    typing_wait(s, term, 'X', 6, 7);
    assert(s.last[6].at != 0);
    type_key(s, term, Key { sym: 0xff0d, .. });
    typing_wait(s, term, '>', columns+6, columns+7);
    let keys = [Key { ch: 0xe9, .. }, Key { ch: 0x4e2d, .. }, Key { sym: 0xff08, .. },
                Key { ch: 'X', .. }, Key { sym: 0xff0d, .. }];
    for key in keys { type_key(s, term, key); assert(s.echo.keys.len == 0); }
    let limit = clock_ns()+1_000_000_000;
    while s.cells[columns+13].glyph != '.' {
        require(clock_ns() < limit && pump(s, term, clock_ns()) >= 0 && !s.eof, "shell did not round-trip UTF-8");
        assert(st_wait(0, st_pty_fd(term), st_pty_pending(term), -1, -1, 10) == 1);
    }
    assert(starts(s, 1, "SECRET>OUT:") && s.cells[columns+11].glyph == 0xe9 && s.cells[columns+12].glyph == 'X' &&
           s.last[columns+11].at == 0 && s.last[columns+12].at == 0);
    st_pty_close(term);
    print("Shell UTF-8: canonical echo bounced, no-echo did not, and erase removed one wide scalar");
}

// Echo length-prefixed chunks from a raw child. The parent drains each chunk
// before sending the next, so split controls/UTF-8 really cross PTY reads.
fn cursor_fixture() {
    assert(st_fixture_raw() == 1);
    emit("\x00");
    loop {
        let len = st_fixture_byte();
        if len <= 0 { return; }
        var bytes: u8[256] = [0; 256];
        for i in len { bytes[i] = st_fixture_byte() as u8; }
        assert(st_fixture_write(bytes[0], len) == 1);
    }
}

fn cursor_read(term: u64, len: i64) {
    let deadline = clock_ns()+1_000_000_000;
    var seen = 0;
    while seen < len {
        require(clock_ns() < deadline, "cursor fixture timed out");
        assert(st_wait(0, st_pty_fd(term), 0, -1, -1, 10) == 1);
        var released = 0 as i32;
        let n = st_pty_read(term, released);
        assert(n >= 0);
        seen += n;
    }
    assert(seen == len);
}

fn cursor_chunk(term: u64, bytes: const u8[:]) {
    assert(bytes.len > 0 && bytes.len < 256);
    assert(st_pty_byte(term, bytes.len as i32) == 1);
    for i in bytes.len { assert(st_pty_byte(term, bytes[i]) == 1); }
    assert(st_pty_flush(term) >= 0 && st_pty_pending(term) == 0);
    cursor_read(term, bytes.len);
}

// Headless driver for the isolated D-Bus test. Acknowledge each exact chunk
// only after a real PTY round trip through the regular control-lane pump.
fn exercise_notices(enabled: bool) {
    let grid = grid_for(initial_size);
    let argv = "/proc/self/exe\0--cursor-fixture\0";
    let term = st_pty_open(argv[0], argv.len as i32, grid, 0);
    assert(term != 0);
    var s = Session { grid: grid, .. };
    if enabled { enable_notices(s.notices, term); }
    cursor_read(term, 1);
    refresh(s, term, clock_ns(), true);
    emit("\x06");
    loop {
        let len = st_fixture_byte();
        if len <= 0 { break; }
        assert(st_pty_byte(term, len) == 1);
        for i in len {
            let byte = st_fixture_byte();
            assert(byte >= 0 && st_pty_byte(term, byte) == 1);
        }
        let deadline = clock_ns()+1_000_000_000;
        var count = 0;
        while count < len {
            require(clock_ns() < deadline, "notification fixture PTY timed out");
            let got = pump(s, term, clock_ns());
            assert(got >= 0 && !s.eof);
            count += got;
            if count < len { assert(st_wait(0, st_pty_fd(term), st_pty_pending(term), -1, -1, 10) == 1); }
        }
        assert(count == len);
        emit("\x06");
    }
    st_pty_close(term);
    stop_notices(s.notices);
}

fn cursor_test() {
    let grid = grid_for(Size { width: 1416, height: 816 }); // btop's 140x40 grid
    let argv = "/proc/self/exe\0--cursor-fixture\0";
    let term = st_pty_open(argv[0], argv.len as i32, grid, 0);
    assert(term != 0);
    cursor_read(term, 1);
    var cells: Cell[5600] = [Cell { .. }; 5600];
    // Cursor/labels from the btop pattern. Split the save and restore sequences.
    let anchor = 17*140+45;
    cursor_chunk(term, "\x1b[17;46f\x1b[1B\x1b");
    assert(st_pty_cells(term, 0, cells[0]) == anchor);
    cursor_chunk(term, "[");
    cursor_chunk(term, "s\x1b[12CYes");
    assert(st_pty_cells(term, 0, cells[0]) == anchor+15 && cells[anchor+12].glyph == 'Y');
    cursor_chunk(term, "\x1b[");
    cursor_chunk(term, "u");
    assert(st_pty_cells(term, 0, cells[0]) == anchor);
    cursor_chunk(term, "\x1b[3CNo");
    assert(st_pty_cells(term, 0, cells[0]) == anchor+5 && cells[anchor+3].glyph == 'N');

    // The ANSI slot and live pen/visibility are independent of DEC save/restore.
    cursor_chunk(term, "\x1b[2;3H\x1b[48;2;1;2;3m\x1b7\x1b[5;6H\x1b[\x00s\x1b[H\x1b[48;2;4;5;6m\x1b[?25l\x1b[uA");
    assert(st_pty_cells(term, 0, cells[0]) == -1 && cells[4*140+5].glyph == 'A' && cells[4*140+5].bg == 0x040506);
    cursor_chunk(term, "\x1b8D");
    assert(st_pty_cells(term, 0, cells[0]) == 140+3 && cells[140+2].glyph == 'D' && cells[140+2].bg == 0x010203);

    // Mode lists and resets; don't reinterpret margins or parameterized/private u.
    cursor_chunk(term, "\x1b[?25;69");
    cursor_chunk(term, "h\x1b[3;10s\x1b[?6h\x1b[3;3H");
    assert(st_pty_cells(term, 0, cells[0]) == 2*140+4);
    cursor_chunk(term, "\x1b[s");
    assert(st_pty_cells(term, 0, cells[0]) == 0);
    cursor_chunk(term, "\x1b[3;3H\x1b[0u\x1b[>u\x1b[ u");
    assert(st_pty_cells(term, 0, cells[0]) == 2*140+2);
    cursor_chunk(term, "\x1b[u"); // DECLRMM still on: s was margins, not a new save.
    assert(st_pty_cells(term, 0, cells[0]) == 4*140+5);
    cursor_chunk(term, "\x1b[?6;69l\x1b[3;7H\x1b[s\x1b[H\x1b[u");
    assert(st_pty_cells(term, 0, cells[0]) == 2*140+6);
    cursor_chunk(term, "\x1b[?69h\x1b[!p\x1b[2;2H\x1b[u");
    assert(st_pty_cells(term, 0, cells[0]) == 141);
    cursor_chunk(term, "\x1b[s\x1b[H\x1b[u");
    assert(st_pty_cells(term, 0, cells[0]) == 141);
    cursor_chunk(term, "\x1b[?69h\x1bc\x1b[3;4H\x1b[u");
    assert(st_pty_cells(term, 0, cells[0]) == 2*140+3);
    cursor_chunk(term, "\x1b[s\x1b[H\x1b[u");
    assert(st_pty_cells(term, 0, cells[0]) == 2*140+3);

    // OSC/DCS payload (including lookalikes and split ST) must not save/restore.
    // Also leave libvterm's handling of strings interrupted by ESC [ unchanged.
    cursor_chunk(term, "\x1b]2;title [s [u \xc3");
    cursor_chunk(term, "\x9b\x1b");
    cursor_chunk(term, "\\\x1bPqdata [s [u\x1b\\");
    assert(st_pty_cells(term, 0, cells[0]) == 2*140+3);
    cursor_chunk(term, "\x1b]2;abort\x1b[");
    cursor_chunk(term, "s\x1bPqabort\x1b[u");
    cursor_chunk(term, "\xc3");
    cursor_chunk(term, "\x9b\x1b[\x18u");
    assert(st_pty_cells(term, 0, cells[0]) == 2*140+7 && cells[2*140+3].glyph == 's' &&
           cells[2*140+4].glyph == 'u' && cells[2*140+5].glyph == 0xdb && cells[2*140+6].glyph == 'u');
    cursor_chunk(term, "\x1b[u");
    assert(st_pty_cells(term, 0, cells[0]) == 2*140+3);
    cursor_chunk(term, "\x1b[?1049h\x1b[4;5H\x1b[s\x1b[H\x1b[u");
    assert(st_pty_cells(term, 0, cells[0]) == 3*140+4);
    cursor_chunk(term, "\x1b[?1049l\x1b[H\x1b[u");
    assert(st_pty_cells(term, 0, cells[0]) == 2*140+3);
    assert(st_pty_byte(term, 0) == 1 && st_pty_flush(term) >= 0);
    st_pty_close(term);
    print("PTY cursor: btop labels, split CSI and UTF-8, DEC state, margins, control strings and alternate screen");
}

fn cursor_motion_test(strength: i32) {
    let grid = grid_for(initial_size);
    let argv = "/proc/self/exe\0--cursor-fixture\0";
    let theme = Theme { .. };
    let term = st_pty_open_history(argv[0], argv.len as i32, grid, 0, 0, theme, cursor_beam);
    assert(term != 0);
    cursor_read(term, 1);
    var s = Session { grid: grid, cursor_animation: cursor_neovide, cursor_animation_strength: strength,
                      typing_animation: typing_off, .. };
    refresh(s, term, 1, true);
    assert(s.terminal.cursor_shape == cursor_beam && s.cursor_motion.target.w == 2);
    cursor_chunk(term, "\x1b[1 q\x1b7\x1b[3 q");
    refresh(s, term, 2, false);
    assert(s.terminal.cursor_shape == cursor_underline && s.cursor_motion.target.h == 2);
    cursor_chunk(term, "\x1b8\x1b[?1049h\x1b[5 q\x1b[?1049l");
    refresh(s, term, 3, false);
    assert(s.terminal.cursor_shape == cursor_block && s.cursor_motion.target.filled == 1);
    cursor_chunk(term, "\x1b[0 ");
    refresh(s, term, 4, false);
    assert(s.terminal.cursor_shape == cursor_block);
    cursor_chunk(term, "q\x1b[C");
    refresh(s, term, 5, false);
    assert(s.terminal.cursor_shape == cursor_beam && s.cursor_motion.at == 0 && s.cursor == 1);
    for command in ["\x1b[2 q\x1b[ q", "\x1b[4 q\x1b[!p", "\x1b[2 q\x1bc"] {
        cursor_chunk(term, command);
        refresh(s, term, 6, false);
        assert(s.terminal.cursor_shape == cursor_beam);
    }
    cursor_chunk(term, "\x1b[2 q\x1b[2;2H");
    refresh(s, term, 7, false);
    cursor_chunk(term, "\x1b[C");
    refresh(s, term, 8, false);
    let first = cursor_frame(s.cursor_motion, strength, 8);
    let middle_at = 8+40_000_000;
    let middle = cursor_frame(s.cursor_motion, strength, middle_at);
    assert(first.filled == 1 && first.x == padding+2*cell_w && first.trail_alpha == 112+32*strength);
    assert(first.corners[0] == padding+cell_w && first.corners[4] == first.x+first.w);
    assert(middle.corners[0] > first.corners[0] && middle.corners[0] < first.x && middle.corners[4] == first.corners[4]);
    if strength == cursor_weak { assert(middle.corners[2] == middle.corners[0]); }
    else { assert(middle.corners[2] < middle.corners[0]); }
    let jump_cols = [2, 5, 10];
    let jump_rows = [1, 3, 4];
    let jump_at = (1+jump_rows[strength])*grid.cols+2+jump_cols[strength];
    let word = cursor_rect(grid, jump_at as i32, 1, cursor_block);
    var jump = CursorMotion { target: s.cursor_motion.target, .. };
    retarget_cursor(jump, word, grid.cell, strength, middle_at, false);
    assert(jump.at == middle_at && jump.from[0] == word.x-(2+2*strength)*cell_w);
    assert(jump.from[1] == word.y-(1+strength)*cell_h);
    cursor_chunk(term, "\x1b[C");
    refresh(s, term, middle_at, false);
    assert(s.cursor_motion.from[0] == middle.corners[0] && s.cursor_motion.target.x == first.x+cell_w);
    let durations = [90_000_000, 120_000_000, 160_000_000];
    let end_at = middle_at+durations[strength];
    assert(cursor_frame(s.cursor_motion, strength, end_at-1).trail_alpha == first.trail_alpha);
    let end = cursor_frame(s.cursor_motion, strength, end_at);
    assert(end.trail_alpha == 0 && end.corners[0] == end.x);
    cursor_chunk(term, "\x1b[2;35H");
    refresh(s, term, middle_at+1, false);
    assert(s.cursor_motion.at == 0 && s.cursor_motion.target.x == padding+34*cell_w);
    cursor_chunk(term, "\x1b[1D\x1b[A");
    refresh(s, term, middle_at+2, false);
    let diagonal = cursor_frame(s.cursor_motion, strength, middle_at+2);
    assert(diagonal.trail_alpha != 0 && diagonal.corners[0] == diagonal.x && diagonal.corners[1] == diagonal.y);
    assert(diagonal.corners[6] == diagonal.x+2*cell_w && diagonal.corners[7] == diagonal.y+2*cell_h);
    assert(diagonal.corners[4] < diagonal.corners[6] && diagonal.corners[3] < diagonal.corners[7]);
    cursor_chunk(term, "\x1b[?2026h\x1b[D\x1b[6 q");
    refresh(s, term, middle_at+3, false);
    assert(s.sync_due != 0 && s.cursor_motion.at == 0 && s.cursor_motion.target.x == diagonal.x && s.cursor_motion.target.filled == 1);
    cursor_chunk(term, "\x1b[?2026l");
    refresh(s, term, middle_at+4, false);
    assert(s.sync_due == 0 && s.cursor_motion.at == 0 && s.cursor_motion.target.w == 2 && s.cursor_motion.target.x == diagonal.x-cell_w);
    cursor_chunk(term, "\x1b[C\x1b[?25l\x1b[?25h");
    refresh(s, term, middle_at+5, false);
    assert(s.cursor_motion.at == middle_at+5 && s.cursor_motion.target.w == 2);
    cursor_chunk(term, "\x1b[?2026h\x1b[?25l\x1b[2C\x1b[?25h\x1b[?2026l");
    refresh(s, term, middle_at+6, false);
    assert(s.cursor_motion.at == middle_at+6 && s.cursor_motion.target.w == 2);
    cursor_chunk(term, "\x1b[?25l");
    refresh(s, term, middle_at+6, false);
    assert(s.cursor_motion.target.w == 0);
    cursor_chunk(term, "\x1b[?25h\x1b[18;2H\n");
    refresh(s, term, middle_at+7, false);
    cursor_chunk(term, "\x1b[C");
    refresh(s, term, middle_at+8, false);
    assert(s.cursor_motion.at != 0 && s.terminal.history > 0);
    shift_view(s, term, middle_at+9, 1);
    assert(s.cursor_motion.at == 0 && s.cursor_motion.target.w == 0);
    shift_view(s, term, middle_at+10, -1);
    assert(s.cursor_motion.at == 0 && s.cursor_motion.target.w == 2);
    cursor_chunk(term, "\x1b[C");
    refresh(s, term, middle_at+11, false);
    assert(s.cursor_motion.at != 0);
    assert(resize_grid(s, term, initial_size, 11, middle_at+12));
    assert(s.cursor_motion.at == 0 && s.cursor_motion.target.h == 22);
    s.cursor_animation = 0;
    cursor_chunk(term, "\x1b[C");
    refresh(s, term, middle_at+13, false);
    assert(s.cursor_motion.at == 0);
    st_pty_close(term);
}

struct WheelCase { delta: i64, steps: i32, rest: i64 }

const wheel_turns = [
    WheelCase { delta: -120, steps: -1, rest: 0 },
    WheelCase { delta: 120, steps: 1, rest: 0 },
    WheelCase { delta: -120, steps: -1, rest: 0 },
    WheelCase { delta: -30, steps: 0, rest: -30 },
    WheelCase { delta: 120, steps: 1, rest: 0 },
    WheelCase { delta: -120, steps: -1, rest: 0 },
    WheelCase { delta: 120, steps: 1, rest: 0 },
    WheelCase { delta: 30, steps: 0, rest: 30 },
    WheelCase { delta: -120, steps: -1, rest: 0 },
    WheelCase { delta: 120, steps: 1, rest: 0 },
    WheelCase { delta: 30, steps: 0, rest: 30 },
    WheelCase { delta: -30, steps: 0, rest: -30 },
    WheelCase { delta: -30, steps: 0, rest: -60 },
    WheelCase { delta: -30, steps: 0, rest: -90 },
    WheelCase { delta: -30, steps: -1, rest: 0 },
    WheelCase { delta: 120, steps: 1, rest: 0 },
    WheelCase { delta: -240, steps: -2, rest: 0 },
    WheelCase { delta: 240, steps: 2, rest: 0 },
];

fn scroll_test(s: Session&) {
    let grid = grid_for(Size { width: 136, height: 96 }); // 12 x 4 cells
    let argv = "/proc/self/exe\0--scroll-fixture\0";
    let term = st_pty_open(argv[0], argv.len as i32, grid, 0);
    assert(term != 0);
    s.grid = grid;
    refresh(s, term, 1, true);
    await_row(s, term, 3, "H");
    assert(s.terminal.history == 4 && starts(s, 0, "E") && s.cursor >= 0);
    let pgup = Input { key: Key { sym: 0xff55, mods: shift, .. }, .. };
    let pgdn = Input { key: Key { sym: 0xff56, mods: shift, .. }, .. };
    let stop = Input { kind: input_axis_stop, .. };
    let reset = Input { kind: input_pointer_reset, .. };
    let wheel_up = Input { kind: input_wheel, delta: -30, .. };
    let half_wheel_down = Input { kind: input_wheel, delta: 60, .. };
    for i in 3 { assert(handle_input(s, term, 1, wheel_up) && s.scroll == 0); }
    assert(handle_input(s, term, 1, stop));
    assert(handle_input(s, term, 1, half_wheel_down) && s.scroll == 0 && s.wheel_rest == 0); // pinned at live
    for i in 3 { assert(handle_input(s, term, 1, wheel_up) && s.scroll == 0); }
    let from_live = min(s.lines_per_tick, 4);
    let top_rows = "EDCBA";
    assert(handle_input(s, term, 1, wheel_up) && s.scroll == from_live && s.cells[0].glyph == top_rows[from_live] && s.cursor < 0);
    assert(st_pty_pending(term) == 0);
    assert(handle_input(s, term, 1, pgup) && starts(s, 0, "A long line"));
    assert(paint_cell(s.cells[0]).paper == 0x80e00000 && s.last[0].at == 0);
    assert(handle_input(s, term, 1, pgdn) && s.scroll == 0 && starts(s, 0, "E") && s.cursor >= 0);
    assert(handle_input(s, term, 1, pgup) && s.scroll == 4);
    let wheel_down = Input { kind: input_wheel, delta: 120, .. };
    let from_oldest = max(4-s.lines_per_tick, 0);
    assert(handle_input(s, term, 1, wheel_down) && s.scroll == from_oldest && s.cells[0].glyph == top_rows[from_oldest]);
    // Overshoot live with a partial detent left: clamp and discard the rest.
    shift_view(s, term, 1, 1-s.scroll);
    assert(handle_input(s, term, 1, Input { kind: input_wheel, delta: 270, .. }) && s.scroll == 0 && s.wheel_rest == 0);

    let finger_up = Input { kind: input_axis, delta: -cell_h*fixed/2, .. };
    let finger_down = Input { kind: input_axis, delta: cell_h*fixed/2, .. };
    assert(handle_input(s, term, 1, finger_down) && s.axis_rest == 0); // pinned at live
    assert(handle_input(s, term, 1, finger_up) && s.scroll == 0);
    assert(handle_input(s, term, 1, stop));
    assert(handle_input(s, term, 1, reset)); // leaving the surface drops the half-row
    assert(handle_input(s, term, 1, finger_up) && s.scroll == 0);
    assert(handle_input(s, term, 1, stop));
    assert(handle_input(s, term, 1, finger_up) && s.scroll == 1 && starts(s, 0, "D") && starts(s, 3, "G"));
    assert(handle_input(s, term, 1, stop));
    assert(handle_input(s, term, 1, finger_up) && s.scroll == 1);
    assert(handle_input(s, term, 1, stop));
    assert(handle_input(s, term, 1, finger_down) && s.scroll == 1);
    assert(handle_input(s, term, 1, stop));
    assert(handle_input(s, term, 1, finger_down) && s.scroll == 0); // reversal starts fresh
    assert(handle_input(s, term, 1, stop));

    assert(handle_input(s, term, 1, pgup) && s.scroll == 4);
    assert(handle_input(s, term, 1, finger_up) && s.axis_rest == 0); // pinned at oldest
    assert(handle_input(s, term, 1, finger_down) && s.scroll == 4 && s.axis_rest != 0);
    assert(handle_input(s, term, 1, pgdn) && s.scroll == 0 && s.axis_rest == 0);
    let long_up = Input { kind: input_axis, delta: -3*cell_h*fixed/2, .. };
    let long_down = Input { kind: input_axis, delta: 3*cell_h*fixed/2, .. };
    assert(handle_input(s, term, 1, long_up) && s.scroll == 1 && s.axis_rest != 0);
    assert(handle_input(s, term, 1, long_down) && s.scroll == 0 && s.axis_rest == 0); // hit live with a half-row left
    assert(handle_input(s, term, 1, long_up) && s.scroll == 1 && s.axis_rest != 0);
    assert(handle_input(s, term, 1, wheel_up) && s.scroll == 1 && s.axis_rest == 0 && s.wheel_rest == -30);
    assert(handle_input(s, term, 1, reset) && s.wheel_rest == 0);
    dispatch(term, 1);
    let deadline = clock_ns()+1_000_000_000;
    while s.terminal.history < 6 { assert(clock_ns() < deadline && pump(s, term, clock_ns()) >= 0); }
    assert(s.scroll == 3 && starts(s, 0, "D") && starts(s, 3, "G"));
    assert(handle_input(s, term, 1, Input { key: Key { sym: 0xffe1, .. }, .. }) && s.scroll == 3);
    assert(handle_input(s, term, 1, Input { key: Key { sym: 'x', ch: 'x', .. }, .. }) && s.scroll == 0);
    await_row(s, term, 3, "TYPED");

    assert(handle_input(s, term, 1, pgup) && s.scroll == grid.rows && starts(s, 0, "C"));
    assert(s.cells[1].glyph == 'e' && s.cells[1].marks[0] == 0x301);
    assert(s.cells[10].glyph == 0x4e2d && s.cells[10].width == 2 && s.cells[11].width == 0);
    assert(paint_cell(s.cells[10]).paper == 0x8000e000 && paint_cell(s.cells[11]).paper == 0x8000e000);
    test_pointer(s, term, input_button_down, 2, 0, 1, 1);
    test_pointer(s, term, input_motion, 0, 11, 0, 1);
    assert(s.selection.active && s.selection.dragging);
    test_pointer(s, term, input_button_up, 0, 11, 1, 0);
    assert_selection(s, term, "中\nD\nE");
    shift_view(s, term, 1, 1);
    assert_selection(s, term, "中\nD\nE"); // persists when an endpoint is offscreen
    shift_view(s, term, 1, -3);
    assert(starts(s, 2, "G"));
    test_pointer(s, term, input_button_down, 2, 0, 1, 1);
    shift_view(s, term, 1, 2);
    test_pointer(s, term, input_button_up, 0, 11, 1, 0);
    assert_selection(s, term, "中\nD\nE\nF\nG"); // crosses the live/history boundary
    var same = pointer_event(input_button_down, 0, 10, 1, 1, 0);
    assert(handle_input(s, term, 1, same));
    same.kind = input_button_up;
    same.buttons = 0;
    same.x += 4*fixed;
    assert(handle_input(s, term, 1, same));
    assert_selection(s, term, "中"); // drag within the lead still selects the whole glyph
    for i in 3 {
        test_pointer(s, term, input_button_down, 0, 1, 1, 1, 0, (1+i*120) as u32);
        test_pointer(s, term, input_button_up, 0, 1, 1, 0);
        assert_selection(s, term, if i == 0 { "" } else if i == 1 { "Cé" } else { "Cé        中" });
    }
    assert(resize_grid(s, term, Size { width: 126, height: 96 }, cell_w, 1));
    assert(starts(s, 0, "C") && s.cells[1].marks[0] == 0x301 && s.cells[11].glyph == 0x4e2d && s.cells[12].width == 0);
    assert(paint_cell(s.cells[11]).paper == 0x8000e000);
    assert_selection(s, term, "Cé        中");
    assert(resize_grid(s, term, Size { width: 156, height: 116 }, cell_w, 1));
    assert(s.scroll == 3 && s.terminal.history == 5 && starts(s, 0, "C") && starts(s, 4, "G"));
    assert(s.cells[1].marks[0] == 0x301 && s.cells[10].width == 2 && s.cells[11].width == 0);
    assert(s.cells[13].glyph == 0 && paint_cell(s.cells[13]).paper == 0);
    assert(reflow_grid(s, term, grid, 1));
    assert(s.scroll == 4 && starts(s, 0, "C") && starts(s, 3, "F"));

    assert(handle_input(s, term, 1, finger_up) && s.scroll == 4 && s.axis_rest != 0);
    dispatch(term, 2);
    await_row(s, term, 3, "ALT");
    assert(s.terminal.alternate != 0 && s.terminal.history == 6 && s.scroll == 0 && s.terminal.mouse == 0);
    assert(s.axis_rest == 0);
    assert(handle_input(s, term, 1, finger_up) && st_pty_pending(term) == 0 && s.axis_rest == 0);
    let event = Input { key: Key { mods: 4, .. }, kind: input_wheel,
                        x: (padding+2*cell_w+1)*fixed, y: (padding+cell_h+2)*fixed, delta: 120 };
    assert(handle_input(s, term, 1, event) && st_pty_pending(term) == 0 && s.scroll == 0);
    dispatch(term, 3);
    await_row(s, term, 3, "TRACK");
    dispatch(term, 4);
    assert(handle_input(s, term, 1, event) && s.scroll == 0);
    await_row(s, term, 3, "SGR");
    for cycle in 2 {
        for i in wheel_turns.len {
            let test = wheel_turns[i];
            let n = cycle*wheel_turns.len+i;
            dispatch(term, 10);
            dispatch(term, 128+test.steps);
            assert(st_pty_flush(term) >= 0 && st_pty_pending(term) == 0);
            assert(handle_input(s, term, 1, Input { kind: input_wheel, delta: test.delta, .. }));
            assert(st_pty_pending(term) == flag(test.steps != 0));
            assert(s.scroll == 0 && s.wheel_rest == test.rest);
            dispatch(term, 0);
            dispatch(term, n as i32);
            await_row(s, term, 3, str("WHEEL ", n, " "));
        }
    }
    dispatch(term, 5);
    await_row(s, term, 3, "LEGACY");
    let tui_axis = Input { kind: input_axis, y: (padding+cell_h)*fixed, delta: -cell_h*fixed/2, .. };
    assert(handle_input(s, term, 1, tui_axis) && st_pty_pending(term) == 0);
    assert(handle_input(s, term, 1, stop));
    assert(handle_input(s, term, 1, tui_axis));
    await_row(s, term, 3, "X10");
    assert(handle_input(s, term, 1, tui_axis) && st_pty_pending(term) == 0 && s.axis_rest != 0);
    dispatch(term, 6);
    await_row(s, term, 3, "NO MOUSE");
    assert(s.axis_rest == 0);
    assert(handle_input(s, term, 1, pgup) && s.scroll == 0);
    await_row(s, term, 3, "PAGE");
    assert(resize_grid(s, term, Size { width: grid.size.width, height: 76 }, cell_w, 1));
    assert(s.terminal.history == 7 && starts(s, 2, "PAGE"));
    assert(reflow_grid(s, term, grid, 1));
    dispatch(term, 7);
    await_row(s, term, 3, "TYPED");
    assert(s.terminal.alternate == 0 && s.terminal.history == 6 && s.scroll == 0);
    assert(handle_input(s, term, 1, pgup) && starts(s, 0, "C"));

    dispatch(term, 8);
    // Rejoin live to observe completion, then clamp to the oldest retained row.
    assert(handle_input(s, term, 1, pgdn));
    await_row(s, term, 3, "FULL");
    assert(s.terminal.history == 2000);
    shift_view(s, term, 1, 1000);
    assert(handle_input(s, term, 1, wheel_down) && s.scroll == 1000-s.lines_per_tick);
    let effective_lines = 1000-s.scroll;
    for cycle in 2 {
        for test in wheel_turns {
            let expected = s.scroll-s.lines_per_tick*test.steps;
            assert(handle_input(s, term, 1, Input { kind: input_wheel, delta: test.delta, .. }));
            assert(s.scroll == expected && s.wheel_rest == test.rest && st_pty_pending(term) == 0);
        }
    }
    let fast_wheel = Input { kind: input_wheel, delta: -120*2000, .. };
    assert(handle_input(s, term, 1, fast_wheel) && s.scroll == 2000 && starts(s, 0, "#"));
    assert(handle_input(s, term, 1, wheel_up) && s.scroll == 2000 && s.wheel_rest == 0); // pinned at oldest
    shift_view(s, term, 1, -1);
    assert(handle_input(s, term, 1, Input { kind: input_wheel, delta: -270, .. }) && s.scroll == 2000 && s.wheel_rest == 0);
    // At capacity the count does not change; the end sequence still advances.
    test_pointer(s, term, input_button_down, 0, 0, 1, 1);
    test_pointer(s, term, input_button_up, 1, 0, 1, 0);
    assert_selection(s, term, "#\n#");
    assert(handle_input(s, term, 1, pgdn) && s.scroll == 1996);
    let end = s.terminal.end;
    dispatch(term, 1);
    let cap_deadline = clock_ns()+1_000_000_000;
    while s.terminal.end < end+2 { assert(clock_ns() < cap_deadline && pump(s, term, clock_ns()) >= 0); }
    assert(s.scroll == 1998 && starts(s, 0, "#"));
    assert_selection(s, term, ""); // oldest selected rows evicted
    dispatch(term, 9);
    await_row(s, term, 3, "CLEAR");
    assert(s.scroll == 0 && s.terminal.history == 0);
    st_pty_close(term);
    print("Scrollback: wheel reversals in history and PTY mouse reports, stopped gestures, resets and anchoring verified");
    print("Scrollback wheel: ", effective_lines, " lines per tick");
}

fn zoom_test() {
    let margins = Padding { x: 6, y: 6 };
    let grid = grid_for(Size { width: 132, height: 97 }, cell_w, margins);
    assert(grid.cols == 12 && grid.rows == 4 && grid.inset.x == 6 && grid.inset.y == 8);
    let zero = grid_for(Size { width: 129, height: 99 }, cell_w, Padding { x: 0, y: 0 });
    assert(zero.cols == 12 && zero.rows == 4 && zero.inset.x == 4 && zero.inset.y == 9);
    let tiny = grid_for(Size { width: 25, height: 29 }, cell_w, margins);
    assert(tiny.cols == 2 && tiny.rows == 1 && tiny.inset.x == 2 && tiny.inset.y == 4);
    let clipped = grid_for(Size { width: 1, height: 1 }, cell_w, margins);
    assert(clipped.cols == 2 && clipped.rows == 1 && clipped.inset.x == 0 && clipped.inset.y == 0);
    let argv = "/proc/self/exe\0--cursor-fixture\0";
    let term = st_pty_open(argv[0], argv.len as i32, grid, 0);
    assert(term != 0);
    cursor_read(term, 1);
    cursor_chunk(term, "A\r\nB\r\nC\r\nD");
    var s = Session { grid: grid, padding: margins, .. };
    refresh(s, term, 1, true);
    s.selection.active = true;
    s.selection.dragging = true;
    s.axis_rest = 10;
    s.last[0].at = 1;
    let change = Input { key: Key { ch: '=', mods: ctrl, .. }, physical: 1, .. };
    let reset = Input { key: Key { ch: '0', mods: ctrl, .. }, physical: 1, .. };
    let down = Input { key: Key { ch: '-', mods: ctrl, .. }, physical: 1, .. };
    assert(zoom_input(s, term, 0, 2, change) == 1);
    assert(s.grid.cell.width == 11 && s.grid.cols == 10 && s.grid.rows == 3 && s.cursor == 21);
    assert(s.selection.active && s.selection.dragging && s.axis_rest == 0 && s.last[0].at == 0);
    assert_selection(s, term, "A");
    assert(s.grid.inset.x == 11 && s.grid.inset.y == 15);
    assert(s.cursor_motion.target.x == 22 && s.cursor_motion.target.y == 78);
    let at = Input { x: 22*fixed, y: 37*fixed, .. };
    assert(pointer_col(s, at) == 1 && pointer_row(s, at) == 1);
    let previous = Input { x: at.x-1, y: at.y-1, .. };
    assert(pointer_col(s, previous) == 0 && pointer_row(s, previous) == 0);
    shift_view(s, term, 2, 1);
    var sent = 0;
    assert(apply_scroll(s, term, 2, Input { kind: input_axis, delta: 21*fixed, .. }, false, true, sent));
    assert(s.scroll == 1 && s.axis_rest == 21*fixed);
    assert(apply_scroll(s, term, 2, Input { kind: input_axis, delta: fixed, .. }, false, true, sent));
    assert(s.scroll == 0 && s.axis_rest == 0);
    let find = Input { key: Key { ch: 'B', mods: ctrl | shift, .. }, physical: 1, .. };
    assert(handle_input(s, term, 2, find));
    type_key(s, term, Key { ch: 'D', .. });
    assert(s.search.hit.lo == 0);
    var overlay: Overlay[>..] = [];
    search_overlay(s, overlay);
    assert(overlay[0].y == 0);
    assert(zoom_input(s, term, 0, 3, change) == 1 && s.search.hit.lo == 0);
    overlay.clear();
    search_overlay(s, overlay);
    assert(overlay[0].y == 0);
    assert(zoom_input(s, term, 0, 3, reset) == 1 && s.search.hit.lo == 0);
    overlay.clear();
    search_overlay(s, overlay);
    assert(overlay[0].y == 0 && s.search.query == "D");
    type_key(s, term, Key { sym: 0xff08, .. });
    type_key(s, term, Key { ch: 'B', .. });
    assert(s.search.hit.lo == 0);
    overlay.clear();
    search_overlay(s, overlay);
    assert(overlay[0].y == 73);
    for i in 20 { assert(zoom_input(s, term, 0, 4, change) == 1); }
    assert(s.grid.cell.width == max_cell_w && s.grid.cell.height == 40);
    for i in 20 { assert(zoom_input(s, term, 0, 5, down) == 1); }
    assert(s.grid.cell.width == min_cell_w && s.grid.cell.height == 12);
    assert(zoom_input(s, term, 0, 6, Input { key: change.key, .. }) == 1 && s.grid.cell.width == min_cell_w);
    assert(zoom_input(s, term, 0, 6, Input { key: Key { ch: '=', mods: alt_or_ctrl, .. }, physical: 1, .. }) == 0);
    assert(s.grid.size.width == grid.size.width && s.grid.size.height == grid.size.height && st_pty_pending(term) == 0);
    assert(resize_grid(s, term, tiny.size, cell_w, 7));
    assert(s.grid.cols == 2 && s.grid.rows == 1 && s.grid.inset.x == 2 && s.grid.inset.y == 4);
    assert(resize_grid(s, term, Size { width: 137, height: 95 }, cell_w, 8));
    assert(s.grid.cols == 12 && s.grid.rows == 4 && s.grid.inset.x == 8 && s.grid.inset.y == 7);
    st_pty_close(term);
    s.eof = true;
    let cursor = s.cursor_motion.target;
    assert(resize_grid(s, 0, Size { width: 159, height: 103 }, cell_w, 9));
    assert(s.grid.cols == 12 && s.grid.rows == 4 && s.grid.inset.x == 19 && s.grid.inset.y == 11);
    assert(s.cursor_motion.target.x == cursor.x+11 && s.cursor_motion.target.y == cursor.y+4);
    print("Zoom: bounds, pointer and axis geometry, cursor, selection, animation reset and search bar verified");
}

fn search_test() {
    let grid = grid_for(Size { width: 336, height: 96 });
    let argv = "/proc/self/exe\0--cursor-fixture\0";
    let term = st_pty_open(argv[0], argv.len as i32, grid, 0);
    assert(term != 0);
    cursor_read(term, 1);
    cursor_chunk(term, "old .~~\r\n中́\r\nstart .x. KÉ ké\r\nspare\r\nlast .\r\nend");
    var s = Session { grid: grid, .. };
    refresh(s, term, 1, true);
    assert(s.terminal.end == 2 && s.terminal.history == 2);
    let fwd = Input { key: Key { ch: 'F', mods: ctrl | shift, .. }, physical: 1, .. };
    let back = Input { key: Key { ch: 'B', mods: ctrl | shift, .. }, physical: 1, .. };
    let enter = Input { key: Key { sym: 0xff0d, .. }, .. };
    let opposite = Input { key: Key { sym: 0xff8d, mods: shift, .. }, .. };
    let esc = Input { key: Key { sym: escape, .. }, .. };
    let erase = Key { sym: 0xff08, .. };
    assert(handle_input(s, term, 1, fwd));
    type_key(s, term, Key { ch: 'K', .. });
    type_key(s, term, Key { ch: 0xe9, .. });
    assert(s.search.query == "Ké" && s.search.hit.row == 2 && s.search.hit.lo == 10 && s.search.hit.hi == 12);
    refresh(s, term, 1, false);
    assert(s.search.hit.lo == 10 && handle_input(s, term, 1, enter) && s.search.hit.lo == 13);
    assert(handle_input(s, term, 1, opposite) && s.search.hit.lo == 10);
    test_pointer(s, term, input_button_down, 0, 10, 1, 1);
    test_pointer(s, term, input_button_up, 0, 11, 1, 0);
    assert_selection(s, term, "KÉ");
    type_key(s, term, erase);
    type_key(s, term, erase);
    type_key(s, term, Key { ch: 0x212a, .. });
    assert(handle_input(s, term, 1, enter) && s.search.hit.lo == 13 && s.search.hit.hi == 14);
    type_key(s, term, erase);
    type_key(s, term, Key { ch: '.', .. });
    assert(s.search.hit.row == 2 && s.search.hit.lo == 6);
    assert(handle_input(s, term, 1, enter) && s.search.hit.lo == 8);
    assert(handle_input(s, term, 1, opposite) && s.search.hit.lo == 6 && !s.search.backward);
    assert(handle_input(s, term, 1, enter) && s.search.hit.lo == 8);
    assert(handle_input(s, term, 1, enter) && s.search.hit.row == 4);
    assert(handle_input(s, term, 1, enter) && s.search.hit.row == 0 && s.scroll == 2);
    assert(handle_input(s, term, 1, back) && s.search.backward && s.search.hit.row == 4);
    assert(handle_input(s, term, 1, enter) && s.search.hit.row == 2 && s.search.hit.lo == 8);
    assert(handle_input(s, term, 1, esc) && !s.search.active && s.scroll == 0);

    shift_view(s, term, 1, 1);
    assert(handle_input(s, term, 1, fwd));
    type_key(s, term, Key { ch: '~', .. });
    assert(s.search.hit.row == 0 && s.search.hit.lo == 5 && s.scroll == 2);
    assert(handle_input(s, term, 1, enter) && s.search.hit.lo == 6);
    assert(handle_input(s, term, 1, enter) && s.search.hit.lo == 5);
    assert(handle_input(s, term, 1, opposite) && s.search.hit.lo == 6);
    assert(handle_input(s, term, 1, esc) && s.scroll == 1);
    assert(handle_input(s, term, 1, back));
    type_key(s, term, Key { ch: '.', .. });
    assert(s.search.hit.row == 4);
    var overlay: Overlay[>..] = [];
    search_overlay(s, overlay);
    assert(overlay[0].y == 0);
    type_key(s, term, erase);
    type_key(s, term, Key { ch: 0x301, .. });
    assert(s.search.hit.row == 1 && s.search.hit.lo == 0 && s.search.hit.hi == 2);
    assert(handle_input(s, term, 1, enter) && s.search.hit.row == 1 && s.search.hit.at == 3);
    let span = search_span(s);
    assert(span.lo == s.grid.cols && span.hi == span.lo+1);
    overlay.clear();
    search_overlay(s, overlay);
    assert(overlay[0].y > padding+cell_h);
    type_key(s, term, erase);
    assert(s.search.query.len == 0 && s.search.hit.lo < 0);
    type_key(s, term, Key { ch: 0x4e2d, .. });
    type_key(s, term, Key { ch: 0x301, .. });
    assert(s.search.query == "中́" && s.search.hit.hi == 2);
    type_key(s, term, erase);
    assert(s.search.query == "中" && s.search.hit.hi == 2);
    type_key(s, term, Key { ch: 'x', .. });
    assert(s.search.hit.lo < 0);
    overlay.clear();
    search_overlay(s, overlay);
    var status: u8[>..] = [];
    for item in overlay { if item.color == 0xffffd398 { status.push(item.glyph as u8); } }
    assert(status == "Nomatch");
    type_key(s, term, Key { ch: 'H', mods: ctrl | shift, .. });
    type_key(s, term, Key { ch: 'V', mods: ctrl | shift, .. });
    type_key(s, term, Key { sym: 0xff52, .. });
    assert(s.search.query == "中x" && st_pty_pending(term) == 0);

    type_key(s, term, erase);
    cursor_chunk(term, "\r\nnew");
    refresh(s, term, 2, false);
    assert(s.search.hit.row == 1 && s.scroll == 2);
    assert(handle_input(s, term, 2, esc) && s.scroll == 2 && s.cells[0].glyph == 0x4e2d);
    assert(handle_input(s, term, 2, fwd));
    cursor_chunk(term, "\x1b[?2026h\rtest");
    refresh(s, term, 3, false);
    type_key(s, term, Key { ch: 't', .. });
    assert(s.sync_due != 0 && s.search.pending && s.search.hit.lo < 0);
    cursor_chunk(term, "\x1b[?2026l");
    refresh(s, term, 4, false);
    assert(!s.search.pending && s.search.hit.row == 2);
    assert(resize_grid(s, term, Size { width: 346, height: 116 }, cell_w, 5));
    assert(s.search.active && s.search.hit.row == 2);
    cursor_chunk(term, "\x1b[?1049h\x1b[Halt");
    refresh(s, term, 6, false);
    assert(s.search.active && s.search.hit.lo < 0 && s.scroll == 0);
    assert(handle_input(s, term, 6, enter) && s.search.hit.lo == 2 && s.search.hit.row == s.terminal.end);
    cursor_chunk(term, "\r\x1b[2Kgone");
    refresh(s, term, 7, false);
    assert(s.search.active && s.search.hit.lo < 0);
    assert(handle_input(s, term, 7, esc) && !s.search.active && s.scroll == 0 && st_pty_pending(term) == 0);
    st_pty_close(term);
    print("Scrollback search: direction, wrap, UTF-8 cells, bar, PTY isolation, output and resize verified");
}

fn pointer_event(kind: i32, row: i32, col: i32, button: i32, buttons: u32, mods: u32, ms: u32 = 1,
                 margins: Padding = default_padding) -> Input {
    return Input { key: Key { mods: mods, .. }, kind: kind, x: (margins.x+cell_w*col+1)*fixed,
                   y: (margins.y+cell_h*row+1)*fixed, time: ms, button: button, buttons: buttons, .. };
}

fn test_pointer(s: Session&, term: u64, kind: i32, row: i32, col: i32, button: i32, buttons: u32, mods: u32 = 0, ms: u32 = 1) {
    assert(handle_input(s, term, 1, pointer_event(kind, row, col, button, buttons, mods, ms, s.grid.inset)));
}

fn assert_selection(s: const Session&, term: u64, expected: const u8[:]) {
    var bytes: u8[>..] = [];
    selection_text(s, term, bytes);
    require(bytes == expected, str("selection bytes: got [", bytes, "] expected [", expected, "]"));
}

fn search_browse_test() {
    let grid = grid_for(Size { width: 336, height: 96 });
    let argv = "/proc/self/exe\0--cursor-fixture\0";
    let term = st_pty_open(argv[0], argv.len as i32, grid, 0);
    assert(term != 0);
    cursor_read(term, 1);
    cursor_chunk(term, "\x1b[?1003h\x1b[?1006hold hit\r\nalpha beta\r\nrow02\r\nrow03\r\nrow04\r\nrow05\r\nrow06\r\nrow07\r\nrow08\r\nrow09\r\nrow10\r\nrow11");
    var s = Session { grid: grid, .. };
    refresh(s, term, 1, true);
    assert(s.terminal.mouse == mouse_move && s.terminal.history == 8);
    let pgup = Input { key: Key { sym: 0xff55, mods: shift, .. }, .. };
    let pgdn = Input { key: Key { sym: 0xff9b, mods: shift, .. }, .. };
    let fwd = Input { key: Key { ch: 'F', mods: ctrl | shift, .. }, physical: 1, .. };
    let back = Input { key: Key { ch: 'B', mods: ctrl | shift, .. }, physical: 1, .. };
    let enter = Input { key: Key { sym: 0xff0d, .. }, .. };
    let opposite = Input { key: Key { sym: 0xff8d, mods: shift, .. }, .. };
    let esc = Input { key: Key { sym: escape, .. }, .. };
    let wheel_up = Input { kind: input_wheel, delta: -120, .. };
    let wheel_down = Input { kind: input_wheel, delta: 120, .. };
    let half_down = Input { kind: input_axis, delta: cell_h*fixed/2, .. };
    assert(handle_input(s, term, 2, pgup) && starts(s, 0, "row04"));
    assert(handle_input(s, term, 2, fwd));
    for ch in "hit" { type_key(s, term, Key { ch: ch, .. }); }
    assert(starts(s, 0, "old hit") && s.search.hit.row == 0);
    assert(handle_input(s, term, 2, wheel_down) && starts(s, 0, "row03"));
    assert(handle_input(s, term, 2, half_down) && starts(s, 0, "row03"));
    assert(handle_input(s, term, 2, Input { kind: input_axis_stop, .. }));
    assert(handle_input(s, term, 2, half_down) && starts(s, 0, "row04"));
    assert(handle_input(s, term, 2, pgdn) && starts(s, 0, "row08"));
    cursor_chunk(term, "\r\nrow12");
    refresh(s, term, 3, false);
    assert(s.scroll == 0 && starts(s, 0, "row09") && s.search.query == "hit" && s.search.hit.row == 0);
    assert(handle_input(s, term, 3, pgup) && starts(s, 0, "row05"));
    assert(handle_input(s, term, 3, pgdn) && starts(s, 0, "row09"));
    assert(handle_input(s, term, 3, wheel_up) && starts(s, 0, "row06") && st_pty_pending(term) == 0);
    cursor_chunk(term, "\r\nrow13");
    refresh(s, term, 4, false);
    assert(starts(s, 0, "row06") && s.search.hit.row == 0);
    assert(resize_grid(s, term, Size { width: 346, height: 96 }, cell_w, 5) && starts(s, 0, "row06"));
    assert(handle_input(s, term, 5, enter) && starts(s, 0, "old hit"));
    assert(handle_input(s, term, 5, pgdn) && starts(s, 0, "row04"));
    assert(handle_input(s, term, 5, back) && starts(s, 0, "old hit") && s.search.backward);
    assert(handle_input(s, term, 5, pgdn) && starts(s, 0, "row04"));
    assert(handle_input(s, term, 5, opposite) && starts(s, 0, "old hit"));

    cursor_chunk(term, "\x1b[?2026h\r\nrow14");
    refresh(s, term, 6, false);
    assert(s.sync_due != 0);
    assert(handle_input(s, term, 6, pgdn) && wanted_scroll(s) == 6 && starts(s, 0, "old hit"));
    test_pointer(s, term, input_button_down, 1, 0, 1, 1);
    test_pointer(s, term, input_motion, 1, 4, 0, 1);
    test_pointer(s, term, input_button_up, 1, 4, 1, 0);
    assert_selection(s, term, "alpha");
    cursor_chunk(term, "\x1b[?2026l");
    refresh(s, term, 7, false);
    assert(s.sync_due == 0 && starts(s, 0, "row04") && s.search.hit.row == 0 && !s.selection.active);
    type_key(s, term, Key { sym: 0xff08, .. });
    assert(s.search.query == "hi" && starts(s, 0, "old hit"));
    assert(handle_input(s, term, 7, esc) && starts(s, 0, "row04"));
    for i in 2 { assert(handle_input(s, term, 7, pgdn)); }
    assert(s.scroll == 0 && starts(s, 0, "row11") && handle_input(s, term, 7, fwd));
    for ch in "RoW11" { type_key(s, term, Key { ch: ch, .. }); }
    assert(s.search.hit.row == 11 && s.scroll == 0);
    cursor_chunk(term, "\r\nrow15");
    refresh(s, term, 8, false);
    assert(s.scroll == 1 && starts(s, 0, "row11") && handle_input(s, term, 8, esc) && s.scroll == 0);

    cursor_chunk(term, "\x1b[?1049h\x1b[Halt word");
    refresh(s, term, 8, false);
    assert(s.terminal.alternate != 0 && s.terminal.mouse == mouse_move);
    assert(handle_input(s, term, 8, back));
    type_key(s, term, Key { ch: 'w', .. });
    test_pointer(s, term, input_motion, 1, 1, 0, 0);
    test_pointer(s, term, input_button_down, 1, 1, 3, 4);
    test_pointer(s, term, input_button_up, 1, 1, 3, 0);
    for ms in 2 {
        test_pointer(s, term, input_button_down, 0, 5, 1, 1, 0, ms as u32);
        test_pointer(s, term, input_button_up, 0, 5, 1, 0, 0, ms as u32);
    }
    assert_selection(s, term, "word");
    test_pointer(s, term, input_button_down, 0, 5, 1, 1, 0, 3);
    test_pointer(s, term, input_button_up, 0, 5, 1, 0, 0, 3);
    assert_selection(s, term, "alt word");
    assert(handle_input(s, term, 8, wheel_up) && handle_input(s, term, 8, half_down));
    assert(handle_input(s, term, 8, pgup) && handle_input(s, term, 8, pgdn));
    type_key(s, term, Key { ch: 'c', mods: ctrl, .. });
    type_key(s, term, Key { ch: 'V', mods: ctrl | shift, .. });
    assert(s.scroll == 0 && s.search.query == "w" && st_pty_pending(term) == 0);
    test_pointer(s, term, input_button_down, 0, 0, 1, 1);
    assert(s.selection.dragging);
    assert(handle_input(s, term, 8, esc) && !s.selection.dragging);
    test_pointer(s, term, input_button_up, 0, 0, 1, 0);
    assert(st_pty_pending(term) == 0);
    test_pointer(s, term, input_button_down, 0, 0, 1, 1);
    assert(st_pty_pending(term) > 0 && s.mouse_route == route_app);
    st_pty_close(term);
    print("Search browsing: local scroll and selection, refresh and resize, synchronized output and TUI isolation verified");
}

fn select_rows(s: Session&, first: i32, last: i32) {
    let cols = s.grid.cols;
    s.selection = Selection { active: true, range: Span { lo: (s.terminal.end+first)*cols,
                                                           hi: (s.terminal.end+last+1)*cols-1 }, .. };
}

fn flow_overflow_test() {
    let grid = grid_for(Size { width: 76, height: 76 });
    let short = grid_for(Size { width: 76, height: 56 });
    let narrow = grid_for(Size { width: 56, height: 76 });
    let argv = "/proc/self/exe\0--cursor-fixture\0";
    let term = st_pty_open(argv[0], argv.len as i32, grid, 0);
    assert(term != 0);
    cursor_read(term, 1);
    assert(st_pty_set_history_limit(term, 2) == 1);
    cursor_chunk(term, "H\r\nI\r\nA\r\nB\r\nC\x1b[H");
    var s = Session { grid: grid, .. };
    refresh(s, term, 1, true);
    assert(s.terminal.history == 2);
    assert(reflow_grid(s, term, short, 2));
    assert(s.terminal.history == 1 && starts(s, 0, "A") && starts(s, 1, "B") && s.cursor == 0);
    cursor_chunk(term, "X");
    assert(reflow_grid(s, term, grid, 3));
    assert(starts(s, 0, "X") && starts(s, 1, "B") && starts(s, 2, "C") && s.cursor == 1);
    assert(s.terminal.history == 1);
    shift_view(s, term, 4, 1);
    assert(starts(s, 0, "I"));
    shift_view(s, term, 5, -1);

    assert(reflow_grid(s, term, short, 6));
    assert(st_pty_set_history_limit(term, 0) == 1);
    assert(st_pty_set_history_limit(term, 2) == 1);
    assert(reflow_grid(s, term, grid, 7));
    assert(s.terminal.history == 0 && s.cells[2*grid.cols].glyph == 0);
    assert(st_pty_set_history_limit(term, 0) == 1);
    cursor_chunk(term, "\x1b[3;1HC\x1b[H");
    assert(reflow_grid(s, term, short, 8));
    assert(st_pty_set_history_limit(term, 2) == 1);
    assert(reflow_grid(s, term, grid, 9));
    assert(s.terminal.history == 0 && s.cells[2*grid.cols].glyph == 0);

    for clear in ["\x1b[2J", "\x1b[J", "\x1b[3J", "\x1b[2;1H\x1b[M", "\x1bc"] {
        cursor_chunk(term, "\x1b[H\x1b[2JA\r\nB\r\nC\x1b[H");
        assert(reflow_grid(s, term, short, 10));
        cursor_chunk(term, clear);
        assert(reflow_grid(s, term, grid, 11));
        assert(s.cells[2*grid.cols].glyph == 0);
    }

    cursor_chunk(term, "\x1b[H\x1b[2Jabcdef\r\nGHIJKL\r\nMNOP\x1b[1;5H");
    assert(st_pty_set_history_limit(term, 3) == 1);
    assert(reflow_grid(s, term, narrow, 12));
    assert(starts(s, 0, "ef") && starts(s, 1, "GHIJ") && starts(s, 2, "KL") && s.cursor == 0);
    assert(reflow_grid(s, term, grid_for(Size { width: 56, height: 56 }), 13));
    cursor_chunk(term, "X");
    assert(reflow_grid(s, term, grid, 14));
    assert(starts(s, 0, "abcdXf") && starts(s, 1, "GHIJKL") && starts(s, 2, "MNOP") && s.cursor == 5);

    cursor_chunk(term, "\x1b[H\x1b[2JA\r\nB\r\nC\x1b[H");
    assert(reflow_grid(s, term, grid_for(Size { width: 76, height: 36 }), 15));
    assert(st_pty_set_history_limit(term, 1) == 1);
    assert(reflow_grid(s, term, short, 16));
    assert(starts(s, 0, "A") && starts(s, 1, "B") && s.terminal.history == 0);
    assert(reflow_grid(s, term, grid, 17));
    assert(s.cells[2*grid.cols].glyph == 0);
    st_pty_close(term);
}

fn flow_test() {
    flow_overflow_test();
    let size = Size { width: 76, height: 96 };
    let grid = grid_for(size);
    let argv = "/proc/self/exe\0--cursor-fixture\0";
    let term = st_pty_open(argv[0], argv.len as i32, grid, 0);
    assert(term != 0);
    cursor_read(term, 1);
    cursor_chunk(term, "abcde");
    cursor_chunk(term, "\xe4");
    cursor_chunk(term, "\xb8\xad");
    cursor_chunk(term, "éFGHIJK");
    var s = Session { grid: grid, .. };
    refresh(s, term, 1, true);
    select_rows(s, 0, 2);
    assert_selection(s, term, "abcde中éFGHIJK");
    cursor_chunk(term, "lmnoPQrstu");
    refresh(s, term, 2, false);
    require(s.terminal.history == 1, str("flow initial history: ", s.terminal.history, ", cursor ", s.cursor));
    select_rows(s, -1, 3);
    assert_selection(s, term, "abcde中éFGHIJKlmnoPQrstu");
    shift_view(s, term, 2, 1);
    select_rows(s, -1, 2);
    cursor_chunk(term, "\x1b[?2026h\x1b[H\x1b[2K");
    refresh(s, term, 3, false);
    assert(s.sync_due != 0);
    assert_selection(s, term, "abcde中éFGHIJKlmnoPQrst");
    cursor_chunk(term, "\x1b[?2026l\x1b[H中éFGH\x1b[4;3H\r\n\r\nEND");
    refresh(s, term, 4, false);
    select_rows(s, -3, 3);
    let copied = "abcde\n中éFGHIJKlmnoPQrstu\n\nEND";
    assert_selection(s, term, copied);
    assert(resize_grid(s, term, Size { width: 56, height: 96 }, cell_w, 5));
    assert_selection(s, term, copied);
    assert(resize_grid(s, term, Size { width: 116, height: 116 }, cell_w, 6));
    assert_selection(s, term, copied);
    st_pty_close(term);

    let short_grid = grid_for(Size { width: 76, height: 76 });
    let term2 = st_pty_open(argv[0], argv.len as i32, short_grid, 0);
    assert(term2 != 0);
    cursor_read(term2, 1);
    cursor_chunk(term2, "ABCDEF\r\nabcdefGHIJKLMNopqrST\r\n\r\nEND");
    var p = Session { grid: short_grid, .. };
    refresh(p, term2, 1, true);
    select_rows(p, -4, 2);
    let passage = "ABCDEF\nabcdefGHIJKLMNopqrST\n\nEND";
    assert_selection(p, term2, passage);
    shift_view(p, term2, 1, 2);
    assert(starts(p, 0, "GHIJKL"));
    assert(resize_grid(p, term2, Size { width: 106, height: 76 }, cell_w, 2));
    assert(starts(p, 0, "abcdefGHI") && p.scroll_col == 6);
    assert_selection(p, term2, passage);
    assert(reflow_grid(p, term2, short_grid, 3));
    assert(starts(p, 0, "GHIJKL"));
    assert_selection(p, term2, passage);
    let find = Input { key: Key { ch: 'F', mods: ctrl | shift, .. }, physical: 1, .. };
    let enter = Input { key: Key { sym: 0xff0d, .. }, .. };
    let esc = Input { key: Key { sym: escape, .. }, .. };
    assert(handle_input(p, term2, 4, find));
    for c in "MNopqrST" { type_key(p, term2, Key { ch: c, .. }); }
    assert(p.search.hit.lo == 0 && p.search.hit.last == p.search.hit.row+1);
    assert(resize_grid(p, term2, Size { width: 126, height: 76 }, cell_w, 5));
    assert(p.search.hit.lo == 1 && p.search.hit.last == p.search.hit.row && p.search.hit.hi == 9);
    assert(handle_input(p, term2, 5, enter) && p.search.hit.lo == 1);
    assert(reflow_grid(p, term2, short_grid, 6));
    assert(p.search.hit.lo == 0 && p.search.hit.last == p.search.hit.row+1);
    assert(handle_input(p, term2, 6, esc) && starts(p, 0, "GHIJKL"));
    cursor_chunk(term2, "\x1b[?1049h\x1b[H123456Z\x1b[3;1HX");
    refresh(p, term2, 7, false);
    assert(p.terminal.alternate != 0 && starts(p, 0, "123456") && starts(p, 1, "Z") && starts(p, 2, "X"));
    assert(resize_grid(p, term2, Size { width: 56, height: 96 }, cell_w, 8));
    assert(starts(p, 0, "1234") && starts(p, 1, "Z") && starts(p, 2, "X"));
    cursor_chunk(term2, "\x1b[?1049l!");
    refresh(p, term2, 9, false);
    select_rows(p, -p.terminal.history, 3);
    assert_selection(p, term2, "ABCDEF\nabcdefGHIJKLMNopqrST\n\nEND!");
    st_pty_close(term2);
    print("Logical rows: live/history and synchronized copy, hard blanks, split wide UTF-8, combining, both reflow directions, viewport/search/selection and un-reflowed alternate verified");
}

fn history_limit_test(limit: i32) {
    let grid = grid_for(Size { width: 96, height: 56 });
    let argv = "/proc/self/exe\0--cursor-fixture\0";
    let term = st_pty_open(argv[0], argv.len as i32, grid, 0);
    assert(term != 0);
    assert(st_pty_set_history_limit(term, limit) == 1);
    assert(st_pty_set_history_limit(term, -1) == 0 && st_pty_set_history_limit(term, 10001) == 0);
    cursor_read(term, 1);
    cursor_chunk(term, "A\r\nB\r\nC\r\nD\r\nE");
    var s = Session { grid: grid, .. };
    refresh(s, term, 1, true);
    assert(s.terminal.history == min(limit, 3) && starts(s, 0, "D"));
    shift_view(s, term, 1, 999);
    assert(s.scroll == min(limit, 3));
    assert(st_pty_set_history_limit(term, 1) == 1);
    refresh(s, term, 2, false);
    assert(s.terminal.history == min(limit, 1));
    if limit > 0 { assert(s.scroll == 1 && starts(s, 0, "C")); }
    assert(st_pty_set_history_limit(term, 0) == 1);
    refresh(s, term, 3, false);
    assert(s.terminal.history == 0 && s.scroll == 0 && starts(s, 0, "D"));
    cursor_chunk(term, "\r\nF\r\nG");
    refresh(s, term, 4, false);
    assert(s.terminal.history == 0 && s.terminal.end == 5);
    assert(resize_grid(s, term, Size { width: 56, height: 36 }, cell_w, 5));
    assert(s.terminal.history == 0 && starts(s, 0, "G"));
    assert(st_pty_set_history_limit(term, 2) == 1);
    cursor_chunk(term, "\r\nH\r\nI\r\nJ");
    refresh(s, term, 6, false);
    assert(s.terminal.history == 2);
    shift_view(s, term, 6, 99);
    assert(starts(s, 0, "H"));
    st_pty_close(term);
    print("Scrollback limit: ", limit, " configured; trim, disable, resize and re-enable verified");
}

fn ctrl_c(s: Session&, term: u64) {
    assert(handle_input(s, term, 1, Input { key: Key { sym: 'c', ch: 'c', mods: ctrl }, .. }));
}

fn test_mouse(size: Size, margins: Padding, x: i32, y: i32) {
    let grid = grid_for(size, cell_w, margins);
    assert(grid.cols == 12 && grid.rows == 4 && grid.inset.x == x && grid.inset.y == y);
    var s = Session { grid: grid, padding: margins, .. };
    let argv = "/proc/self/exe\0--mouse-fixture\0";
    let term = st_pty_open(argv[0], argv.len as i32, grid, 0);
    assert(term != 0);
    refresh(s, term, 1, true);
    await_row(s, term, 0, "CHECK MOUSE");
    test_pointer(s, term, input_motion, 1, 1, 0, 0);
    test_pointer(s, term, input_button_down, 1, 2, 1, 1, ctrl);
    test_pointer(s, term, input_motion, 2, 3, 0, 1, shift);
    test_pointer(s, term, input_button_up, 2, 4, 1, 0, shift);
    test_pointer(s, term, input_button_down, 0, 1, 2, 2);
    test_pointer(s, term, input_button_up, 0, 1, 2, 0);
    test_pointer(s, term, input_button_down, 0, 3, 3, 4, 2);
    test_pointer(s, term, input_button_up, 0, 3, 3, 0);
    ctrl_c(s, term);
    await_row(s, term, 0, "DRAG");
    test_pointer(s, term, input_motion, 2, 4, 0, 0);
    test_pointer(s, term, input_button_down, 0, 0, 1, 1);
    test_pointer(s, term, input_motion, 1, 4, 0, 1, shift);
    test_pointer(s, term, input_button_up, 1, 4, 1, 0);
    ctrl_c(s, term);
    await_row(s, term, 0, "MOVE");
    test_pointer(s, term, input_motion, 2, 5, 0, 0, 2);
    test_pointer(s, term, input_motion, 2, 4, 0, 0, shift);
    test_pointer(s, term, input_button_down, 0, 0, 1, 1, shift);
    test_pointer(s, term, input_motion, 0, 3, 0, 1);
    assert(s.selection.active && s.selection.dragging);
    test_pointer(s, term, input_button_up, 0, 3, 1, 0);
    assert_selection(s, term, "MOVE");
    test_pointer(s, term, input_button_down, 0, 0, 1, 1);
    assert(handle_input(s, term, 1, Input { kind: input_pointer_reset, .. }));
    test_pointer(s, term, input_button_up, 0, 0, 1, 0);
    test_pointer(s, term, input_button_down, 1, 0, 3, 4);
    await_row(s, term, 0, "MODE");
    test_pointer(s, term, input_motion, 1, 1, 0, 4);
    test_pointer(s, term, input_button_up, 1, 1, 3, 0);
    test_pointer(s, term, input_motion, 1, 1, 0, 0);
    test_pointer(s, term, input_button_down, 1, 1, 3, 4);
    test_pointer(s, term, input_button_up, 1, 1, 3, 0);
    ctrl_c(s, term);
    await_row(s, term, 0, "DONE");
    st_pty_close(term);
    print("Mouse: real PTY SGR reports and local selection verified with padding ", margins.x, "x", margins.y);
}

fn fourcc(format: u32) -> u8[4] {
    return [(format & 255) as u8, ((format >> 8) & 255) as u8,
            ((format >> 16) & 255) as u8, ((format >> 24) & 255) as u8];
}

fn check_fixture_typing(s: Session&, term: u64, wake: i32, first_slot: i32) {
    dispatch(term, 'X');
    let fd = st_pty_fd(term);
    let deadline = clock_ns()+1_000_000_000;
    while !starts(s, 8, "X") {
        let now = clock_ns();
        require(now < deadline && pump(s, term, now) >= 0, "fixture did not echo X");
        if !starts(s, 8, "X") { assert(st_wait(0, fd, st_pty_pending(term), -1, wake, 10) == 1); }
    }
    check_typing_pixels(s, s.last[8*columns].at, "echoed X");
    release(s, first_slot);
}

// Distilled from an isolated Maki 0.7.4 capture: raw alternate screen,
// synchronized diffs mixed with decorative output, hide/CUP/show at rest.
// The hidden form explicitly places an app-painted caret, without DEC show.
fn typing_fixture() {
    assert(st_fixture_raw() == 1);
    emit("\x1b[?1049h\x1b[?2026h\x1b[?25l\x1b[9;1H\x1b[38;5;241mplaceholder\x1b[0m\x1b[9;1H\x1b[?25h\x1b[?2026l");
    expect_input("X");
    emit("\x1b[?2026h\x1b[?25l\x1b[1;1HX\x1b[9;1HX\x1b[K");
    expect_input("!"); // Force a PTY read within a repaint.
    emit("\x1b[9;2H\x1b[?25h\x1b[?2026l\x1b[?2026h\x1b[?25l\x1b[1;2H.\x1b[9;2H\x1b[?25h\x1b[?2026l");
    expect_input("é中");
    emit("\x1b[?2026h\x1b[?25l\x1b[9;2Hé中\x1b[9;5H\x1b[?25h\x1b[?2026l");
    expect_input("\x1b[D");
    emit("\x1b[?2026h\x1b[?25l\x1b[9;3H\x1b[?25h\x1b[?2026l");
    expect_input("z");
    emit("\x1b[?2026h\x1b[?25l\x1b[9;3Hz\x1b[7m中\x1b[0m\x1b[9;4H\x1b[?2026l");
    expect_input("q");
    emit("\x1b[?2026h\x1b[?25l\x1b[9;4H\x1b[8mq\x1b[0m?\x1b[9;5H\x1b[?2026l");
    expect_input("w");
    emit("\x1b[?2026h\x1b[?25l\x1b[9;5Hw\x1b[9;6H\x1b[?2026l");
    expect_input("n");
    emit("\x1b[?2026h\x1b[?25l\x1b[2;1Hn\x1b[9;6H\x1b[?2026l");
    expect_input("s");
    emit("\x1b[?2026h\x1b[?25l\x1b[1S\x1b[9;6Hs\x1b[9;7H\x1b[?2026l");
    expect_input("\x03");
    emit("\x1b[?2026h\x1b[?25l\x1b[9;7Hc\x1b[9;8H\x1b[?2026l");
    expect_input("!");
    emit("\x1b[9;8Hu\x1b[9;9H"); // Hidden, unsignaled program output.
    expect_input("u");
    emit("\x1b[9;9Hu\x1b[9;10H");
    expect_input("!");
    emit("\x1b[?1049l\x1b[9;12H\x1b[90mst\x1b[38;5;241mr\x1b[90miker\x1b[39m\r\x1b[11C");
    expect_input("s");
    emit("s\x1b[D\x1b[36ms\x1b[90mtriker\x1b[39m\r\x1b[12C");
    expect_input("tr!");
    emit("\x1b[36mt\x1b[90mriker\x1b[39m\r\x1b[13C");
    expect_input("!");
    emit("\x1b[C");
    expect_input("!");
}

fn typing_wait(s: Session&, term: u64, glyph: u32, at_cell: i64, edit_cursor: i64, held: bool = false) {
    let deadline = clock_ns()+1_000_000_000;
    loop {
        let now = clock_ns();
        require(now < deadline && pump(s, term, now) >= 0 && !s.eof, "raw typing fixture timed out");
        if s.cells[at_cell].glyph == glyph && s.edit_cursor == edit_cursor && (s.sync_due != 0) == held { return; }
        assert(st_wait(0, st_pty_fd(term), st_pty_pending(term), -1, -1, 10) == 1);
    }
}

fn type_key(s: Session&, term: u64, key: Key) {
    assert(handle_input(s, term, clock_ns(), Input { key, .. }));
}

fn check_typing(mode: i32, gpu: bool) {
    let animate = mode != typing_off;
    let grid = grid_for(initial_size);
    let argv = "/proc/self/exe\0--typing-fixture\0";
    let term = st_pty_open(argv[0], argv.len as i32, grid, 1);
    assert(term != 0);
    var s = Session { grid: grid, typing_animation: mode, .. };
    let at = 8*columns;
    refresh(s, term, clock_ns(), true);
    typing_wait(s, term, 'p', at, at);
    assert(s.cursor == at && s.terminal.alternate != 0);
    type_key(s, term, Key { ch: 'X', .. });
    typing_wait(s, term, 'p', at, at, true);
    assert(s.cursor == at && s.last[at].at == 0 && s.last[0].at == 0);
    dispatch(term, '!');
    typing_wait(s, term, '.', 1, at+1);
    let stamp = s.last[at].at;
    assert(s.cursor == at+1 && (stamp != 0) == animate && s.last[0].at == 0);
    if gpu { check_typing_pixels(s, stamp, "raw alternate-screen X"); }
    type_key(s, term, Key { ch: 'e', .. });
    type_key(s, term, Key { ch: 0x301, .. });
    type_key(s, term, Key { ch: 0x4e2d, .. });
    typing_wait(s, term, 0x4e2d, at+2, at+4);
    assert(s.cells[at+1].marks[0] == 0x301 && (s.last[at+1].at != 0) == animate &&
           (s.last[at+2].at != 0) == animate && s.last[at+3].at == 0);
    let wide = s.last[at+2].at;
    type_key(s, term, Key { sym: 0xff51, .. });
    typing_wait(s, term, 0x4e2d, at+2, at+2);
    assert(s.last[at+2].at == wide);
    type_key(s, term, Key { ch: 'z', .. });
    typing_wait(s, term, 'z', at+2, at+3);
    assert(s.cursor < 0 && (s.last[at+2].at != 0) == animate && s.last[at+3].at == 0);
    type_key(s, term, Key { ch: 'q', .. });
    typing_wait(s, term, '?', at+4, at+4);
    assert(s.cells[at+3].glyph == 0 && s.last[at+3].at == 0 && s.last[at+4].at == 0);
    type_key(s, term, Key { ch: 'w', .. });
    typing_wait(s, term, 'w', at+4, at+5);
    assert(s.cursor < 0 && (s.last[at+4].at != 0) == animate);
    type_key(s, term, Key { ch: 'n', .. });
    typing_wait(s, term, 'n', columns, at+5);
    assert(s.last[columns].at == 0);
    type_key(s, term, Key { ch: 's', .. });
    typing_wait(s, term, 's', at+5, at+6);
    assert(s.last[at+5].at == 0 && s.last[at+4-columns].at == 0);
    type_key(s, term, Key { ch: 'c', mods: ctrl, .. });
    typing_wait(s, term, 'c', at+6, at+7);
    assert(s.last[at+6].at == 0);
    dispatch(term, '!');
    typing_wait(s, term, 'u', at+7, -1);
    type_key(s, term, Key { ch: 'u', .. });
    typing_wait(s, term, 'u', at+8, -1);
    assert(s.last[at+7].at == 0 && s.last[at+8].at == 0);
    dispatch(term, '!');
    let suggestion = at+11;
    typing_wait(s, term, 's', suggestion, suggestion);
    assert(s.terminal.alternate == 0);
    for ch in "str" { type_key(s, term, Key { ch: ch, .. }); }
    typing_wait(s, term, 's', suggestion, suggestion+1);
    require((s.last[suggestion].at != 0) == animate, "typed s over autosuggestion did not match echo mode");
    for i in 6 { assert(s.last[suggestion+1+i].at == 0); }
    dispatch(term, '!');
    typing_wait(s, term, 't', suggestion+1, suggestion+2);
    require((s.last[suggestion+1].at != 0) == animate, "queued t over autosuggestion did not match echo mode");
    dispatch(term, '!');
    typing_wait(s, term, 'r', suggestion+2, suggestion+3);
    require(s.last[suggestion+2].at == 0, "cursor motion over unchanged autosuggestion matched echo");
    for i in 4 { assert(s.last[suggestion+3+i].at == 0); }
    st_pty_close(term);
    print("PTY typing: raw alternate-screen edit matching, repaint, Unicode, navigation, conceal, scroll and autosuggestions verified");
}

fn check_typing_pixels(s: Session&, stamp: i64, label: const u8[:]) {
    let mode = s.typing_animation;
    let off = mode == typing_off;
    require((stamp == 0) == off, "unexpected typing timestamp");
    let typed = if off { clock_ns() } else { stamp };
    let new_curve = mode == typing_pop || mode == typing_fade;
    let duration = if new_curve { pop_fade_ns } else { bounce_ns };
    let active = check_echo_frame(s, typed+(if new_curve { 0 } else { 77_000_000 }), true);
    if off { assert(!schedule(s, typed+90_000_000, false)); }
    let resting = check_echo_frame(s, typed+duration, off);
    assert(!schedule(s, typed+duration, false));
    require(active.clear == resting.clear && resting.echo_y > 0, "typing did not settle to normal ink and paper");
    if mode == typing_pop {
        require(active.echo_pixels > 0 && active.echo_pixels < resting.echo_pixels, "pop did not shrink the echoed ink");
        print("GLES readback: ", label, " popped and settled");
    } else if mode == typing_fade {
        let alpha = active.echo_alpha;
        let paper_alpha = active.clear >> 24;
        let expected = paper_alpha+(82*(255-paper_alpha)+127)/255;
        require(active.echo_pixels > 0 && alpha+1 >= expected && alpha <= expected+1 && alpha < 255,
                "fade did not blend translucent ink over the paper");
        print("GLES readback: ", label, " faded and settled");
    } else {
        let rise = (resting.echo_y as i64)-active.echo_y;
        require(active.echo_y > 0 && rise == (if off { 0 } else { 3 }), "echoed glyph rose by the wrong amount");
        print("GLES readback: ", label, " rose ", rise, " px at bounce peak");
    }
}

fn check_echo_frame(s: Session&, at: i64, force: bool) -> Probe {
    assert(schedule(s, at, force));
    let done, ok = qget<Done>(500);
    require(ok && done.slot >= 0, "no GPU frame for typing");
    st_close_fd(done.dma.fd);
    let pixels, had_pixels = qpoll<Pixels>();
    assert(had_pixels);
    s.outstanding = false;
    release(s, done.slot);
    return pixels.probe;
}

fn check_style(s: const Session&) {
    require(paint_cell(s.cells[3*columns+1]).paper == 0 && default_paper == 0x80182838,
            "wrong default paper style");
    require(paint_cell(s.cells[3*columns]).paper == 0x80e00000, "wrong ANSI paper style");
    let truecolor = paint_cell(s.cells[2*columns+1]);
    require(truecolor.paper == 0x801c528c && truecolor.glyph == 'H' && truecolor.ink == 0xffe0c060,
            "wrong truecolor style");
    let reverse = paint_cell(s.cells[3*columns+3]);
    require(reverse.paper == 0x80d0b090 && reverse.glyph == 'H' && reverse.ink == 0xff2060a0,
            "wrong reverse-video style");
    let concealed = paint_cell(s.cells[3*columns+4]);
    require(concealed.glyph == 0 && concealed.paper == reverse.paper, "wrong concealed style");
    let reverse_default = paint_cell(Cell { fg: 0xd0b090, bg: 0, flags: 3, .. });
    require(reverse_default.paper == 0x80d0b090 && reverse_default.ink == 0xff000000,
            "wrong reverse-video style with default background");
}

fn check_paint_pixels(p: const Probe&) {
    require(p.clear == 0x800c141c && p.default_bg == p.clear, "wrong premultiplied default paper pixel");
    require(p.ansi_bg == 0x80700000, "wrong premultiplied ANSI paper pixel");
    require(p.truecolor_bg == 0x800e2946, "wrong premultiplied truecolor paper pixel");
    require(p.reverse_bg == 0x80685848, "wrong premultiplied reverse-video paper pixel");
    require(p.truecolor_ink == 0xffe0c060 && p.reverse_ink == 0xff2060a0, "wrong opaque glyph ink on tinted paper");
    require(p.concealed_diff == 0, "concealed glyph changed paper pixels");
    require(p.ink > 0 && p.edges > 0, "no opaque glyph coverage or AA edges");
}

fn check_unicode_cells(s: const Session&) {
    let off = sample_y*columns+sample_x;
    assert(s.cells[off].glyph == 0xe9 && s.cells[off].width == 1);
    assert(s.cells[off+1].glyph == 'e' && s.cells[off+1].marks[0] == 0x301 && s.cells[off+1].width == 1);
    assert(s.cells[off+2].glyph == 'e' && s.cells[off+2].marks[0] == 0);
    assert(s.cells[off+3].glyph == 0x4e2d && s.cells[off+3].width == 2);
    assert(s.cells[off+4].glyph == 0 && s.cells[off+4].width == 0 && s.cells[off+5].glyph == 'X');
    assert(s.cells[off+8].glyph == 0x10fffd && s.cells[off+8].width == 1);
    assert(s.cells[off+10].glyph == 0x2fff0 && s.cells[off+10].width == 2 && s.cells[off+11].width == 0);
    assert(s.cells[off+12].glyph == '!' && s.cursor == off+4);
    assert(s.cells[off+14].glyph == 0x4e2d && s.cells[off+14].width == 2 && s.cells[off+15].width == 0);
}

fn sample(p: const Pixels&, x: i64, y: i64) -> u32 { p.values[y*sample_w+x] }

fn differs(p: const Pixels&, a: i64, b: i64, span: i64) -> bool {
    for y in cell_h { for x in span*cell_w {
        if sample(p, a*cell_w+x, y) != sample(p, b*cell_w+x, y) { return true; }
    } }
    return false;
}

fn check_unicode_pixels(p: const Pixels&, colors: const Probe&, wide_cursor: bool, fontless: bool) {
    let clear = colors.clear;
    let cursor_ink = 0xffd0d0d0 as u32;
    let fg = sample(p, 12, cell_h+cell_h/2);
    assert((fg >> 24) == 255);
    // Compare the actual raster to deterministic missing-glyph cells, not
    // merely to the background (a '?' or tofu would also have ink).
    assert(differs(p, 0, 8, 1) != fontless);
    assert(differs(p, 1, 2, 1) != fontless);
    assert(differs(p, 14, 10, 2) != fontless);
    var added = 0;
    var right_ink = 0;
    for y in cell_h {
        if y < 17 {
            for x in cell_w {
                if (sample(p, cell_w+x, y)>>24) > (sample(p, 2*cell_w+x, y)>>24) { added += 1; }
                if (sample(p, 4*cell_w+x, y)>>24) > 128 { right_ink += 1; }
            }
        }
        for x in cell_w { assert(sample(p, 6*cell_w+x, y) == clear && sample(p, 7*cell_w+x, y) == clear); }
    }
    assert((added > 0) != fontless && right_ink > 0);
    // Right edge of the one- and two-column fallback; never bleed into a neighbor.
    for x in 2..8 { assert(sample(p, 8*cell_w+x, 4) == fg); }
    for x in 2..18 { assert(sample(p, 10*cell_w+x, 4) == fg); }
    assert(sample(p, 9*cell_w, 4) == clear && sample(p, 12*cell_w-1, 4) == clear);
    assert(sample(p, 3*cell_w, 0) == colors.ansi_bg && sample(p, 4*cell_w, 0) == colors.ansi_bg);
    assert(sample(p, 3*cell_w, 17) == (if wide_cursor { cursor_ink } else { colors.ansi_bg }));
    assert(sample(p, 4*cell_w, 17) == cursor_ink && sample(p, 5*cell_w-1, 18) == cursor_ink);
    assert(sample(p, 5*cell_w, 18) == clear);
    // Single, heavy and double lines each cross cell edges on exact pixels.
    for x in 5..55 { assert(sample(p, x, 30) == fg); }
    for y in 30..71 { assert(sample(p, 5, y) == fg && sample(p, 35, y) == fg); }
    for y in 33..71 { assert(sample(p, 55, y) == fg); }
    for x in 75..106 { for y in 29..32 { assert(sample(p, x, y) == fg); } }
    for y in 30..71 { for x in 74..77 { assert(sample(p, x, y) == fg); } }
    for x in 127..154 { assert(sample(p, x, 28) == fg && sample(p, x, 32) == fg && sample(p, x, 30) == clear); }
    for y in 33..68 { assert(sample(p, 123, y) == fg && sample(p, 127, y) == fg && sample(p, 125, y) == clear); }
    // Blocks cover exact edges; braille has two columns of four 2x2 dots.
    for x in 20 { assert(sample(p, x, 80) == fg && sample(p, x, 89) == fg); }
    assert(sample(p, 19, 90) == clear && sample(p, 20, 89) == clear && sample(p, 20, 90) == fg);
    var dots = 0;
    for y in 80..100 { for x in 30..40 { if sample(p, x, y) == fg { dots += 1; } } }
    assert(dots == 32 && sample(p, 41, 81) == fg && sample(p, 56, 96) == fg);
    // Six cells collide in the atlas's four-way set (including first == last).
    // A draw submitted after its tile was reused would show the wrong shape.
    for y in 80..100 { for x in cell_w { assert(sample(p, 70+x, y) == sample(p, 120+x, y)); } }
    assert(sample(p, 79, 90) == fg && sample(p, 75, 99) == fg && sample(p, 70, 90) == clear);
}

fn check_theme(s: const Session&, term: u64, p: const Probe&, pixels: const Pixels&) {
    var history: Cell[columns] = [Cell { .. }; columns];
    assert(s.terminal.history == 1);
    st_pty_row(term, -1, history[0]);
    assert(history[0].glyph == 0x2588 && history[2].glyph == 0x2588 && history[4].glyph == 0x2588);
    let at = 14*columns+34;
    for i in 8 {
        let live = paint_cell(s.cells[at+i], s.paper);
        let saved = paint_cell(history[i], s.paper);
        assert(live.ink == saved.ink && live.paper == saved.paper && live.glyph == saved.glyph);
    }
    print("Theme GLES ARGB: ", p.clear, " ", sample(pixels, 16*cell_w+5, 90), " ", sample(pixels, 17*cell_w+5, 90),
          " ", sample(pixels, 18*cell_w+5, 90), " ", sample(pixels, 19*cell_w+5, 90),
          " ", sample(pixels, 20*cell_w+5, 90), " ", sample(pixels, 21*cell_w+5, 90),
          " ", sample(pixels, 22*cell_w+5, 90), " ", sample(pixels, 23*cell_w+5, 90));
}

fn font_signature(pixels: const Pixels&, grid: const Grid&, row: i32, col: i32, span: i32, paper: u32) -> u64 {
    let cw = grid.cell.width;
    let ch = grid.cell.height;
    var hash = 2166136261 as u32;
    var ink = false;
    for y in ch { for x in span*cw {
        let color = sample(pixels, grid.inset.x+col*cw+x, grid.inset.y+row*ch+y);
        ink = ink || color != paper;
        hash = (hash ^ color)*16777619;
    } }
    assert(ink);
    return hash;
}

fn font_frame(s: Session&, at: i64, injected: bool = false) -> Pixels {
    assert(schedule(s, at, true));
    let done, ok = qget<Done>(2000);
    require(ok && done.slot >= 0, "no GPU frame for fonts");
    st_close_fd(done.dma.fd);
    s.outstanding = false;
    release(s, done.slot);
    let pixels, got = qpoll<Pixels>();
    assert(got);
    if injected {
        let stall, stalled = qpoll<Stalling>();
        assert(stalled);
    }
    return pixels;
}

fn check_font_frame(p: const Pixels&, grid: const Grid&) -> u64[4] {
    var signatures: u64[4] = [0; 4];
    let row = grid.rows-1;
    for i in 4 { signatures[i] = font_signature(p, grid, row, i as i32, 1, 0xff000000); }
    assert(signatures[0] == font_signature(p, grid, row, 4, 1, 0xff000000));
    assert(font_signature(p, grid, row, 5, 2, 0xff000000) != font_signature(p, grid, row, 7, 2, 0xff000000));
    if grid.cell.width >= 10 {
        assert(font_signature(p, grid, row, 9, 1, 0xff000000) != signatures[1]);
    }
    font_signature(p, grid, row, 10, 1, 0xffd0d0d0);
    assert(sample(p, grid.inset.x+10*grid.cell.width, grid.inset.y+row*grid.cell.height) == 0xffd0d0d0);
    return signatures;
}

fn exercise_fonts(config: const Config&, font: const RenderFont&, prepared_fonts: u64) {
    let grid = grid_for(Size { width: sample_w, height: sample_h }, font.base_width, config.padding);
    let argv = "/proc/self/exe\0--cursor-fixture\0";
    let term = st_pty_open_history(argv[0], argv.len as i32, grid, 1, 0, config.theme, cursor_block);
    assert(term != 0);
    defer st_pty_close(term);
    cursor_read(term, 1);
    let styles = "M\x1b[1mM\x1b[22;3mM\x1b[1mM\x1b[23;22mM\x1b[1;3m中\xf0\xaf\xbf\xb0\x1b[23mḾ\x1b[0;1;7mM\x1b[0m";
    cursor_chunk(term, styles);
    for i in grid.rows { cursor_chunk(term, "\r\n"); }
    var saved: Cell[64] = [Cell { .. }; 64];
    st_pty_row(term, -1, saved[0]);
    for i in font_styles {
        assert(saved[i].glyph == 'M' && paint_cell(saved[i]).style == i);
    }
    assert(saved[5].width == 2 && saved[6].width == 0 && paint_cell(saved[5]).style == 3);
    assert(saved[9].marks[0] == 0x301 && paint_cell(saved[9]).style == 1);
    cursor_chunk(term, str("\x1b[", grid.rows, ";1H"));
    cursor_chunk(term, styles);
    let caret = str("\x1b[", grid.rows, ";11H");
    cursor_chunk(term, caret);
    var s = Session { grid: grid, padding: config.padding, base_cell_width: font.base_width, paper: 0xff000000, .. };
    refresh(s, term, 1, true);
    let at = (grid.rows-1)*grid.cols;
    for i in font_styles { assert(s.cells[at+i].glyph == 'M' && paint_cell(s.cells[at+i]).style == i); }
    assert(s.cells[at+9].marks[0] == 0x301 && s.cursor == at+10 && paint_cell(s.cells[s.cursor]).style == 1);
    let wake = st_signal_open();
    assert(wake >= 0);
    qlimit<Job>(1);
    qlimit<Done>(1);
    qlimit<Pixels>(1);
    qlimit<Stalling>(1);
    let worker = thread_spawn(render, 2 as i32, wake, copy(font), prepared_fonts);
    defer stop_renderer(s, worker, wake);
    let original = font_frame(s, 1, true);
    let base = check_font_frame(original, s.grid);
    let step = if font.base_width == max_cell_w { -1 } else { 1 };
    let change = Input { key: Key { ch: if step > 0 { '=' } else { '-' }, mods: ctrl, .. }, physical: 1, .. };
    let reset = Input { key: Key { ch: '0', mods: ctrl, .. }, physical: 1, .. };
    assert(zoom_input(s, term, 0, 2, change) == 1 && s.grid.cell.width == font.base_width+step);
    let pointer = Input { x: s.cursor_motion.target.x*fixed, y: s.cursor_motion.target.y*fixed, .. };
    assert(s.cursor == (s.grid.rows-1)*s.grid.cols+10 && pointer_col(s, pointer) == 10 && pointer_row(s, pointer) == s.grid.rows-1);
    let enlarged = font_frame(s, 2);
    let zoomed = check_font_frame(enlarged, s.grid);
    assert(zoomed[0] != base[0]);
    assert(zoom_input(s, term, 0, 3, reset) == 1 && s.grid.cell.width == font.base_width && s.zoom_serial == 2);
    let restored = font_frame(s, 3);
    assert(check_font_frame(restored, s.grid) == base);
    print("Font GLES signatures:", " ", base[0], " ", base[1], " ", base[2], " ", base[3]);
    print("Font GLES: styled cells, combining ink, wide fallback, block cursor and Ctrl+0 at ", font.base_width, "x", 2*font.base_width);
}

fn zoom_pixels(width: i32, rise: f32) -> Pixels {
    let grid = grid_for(Size { width: sample_w, height: sample_h }, width);
    var cells: Paint[>..] = [];
    cells.resize(grid.cols*grid.rows, Paint { .. });
    cells[0] = Paint { glyph: '8', ink: 0xffffffff, width: 1, rise: rise, .. };
    cells[1] = Paint { glyph: 0x2550, ink: 0xffffffff, width: 1, .. };
    cells[2] = cells[1];
    cells[3] = Paint { glyph: 0x2588, ink: 0xffffffff, width: 1, .. };
    cells[4] = Paint { glyph: 0x4e2d, ink: 0xffffffff, width: 2, .. };
    cells[4].marks[0] = 0x301;
    cells[grid.cols-1] = cells[4];
    cells[grid.cols] = Paint { glyph: 0x259f, ink: 0xffffffff, width: 1, .. };
    var overlay: Overlay[>..] = [];
    overlay_rect(overlay, Rect { x: 70, y: 80, w: 170, h: 20 }, 0xff000000);
    history_text(overlay, GuardLayout { x: 0, y: 0, scale: 256 }, Rect { x: 70, y: 80, w: 170, h: 20 }, "8 / 10 Esc Close", 0xffffffff);
    assert(qput(Job { slot: 0, grid: grid, cursor: cursor_rect(grid, 4, 2, cursor_underline), paper: 0xff000000, cells: copy(cells), overlay: copy(overlay), .. }));
    let done, ok = qget<Done>(500);
    require(ok && done.slot == 0, "no GPU frame for zoom");
    st_close_fd(done.dma.fd);
    let pixels, had_pixels = qpoll<Pixels>();
    assert(had_pixels);
    return pixels;
}

fn check_zoom_pixels(fontless: bool) {
    let base = zoom_pixels(cell_w, 0);
    let black = 0xff000000 as u32;
    let white = 0xffffffff as u32;
    var overlay_ink = 0;
    for y in 80..100 { for x in 70..80 { if sample(base, x, y) != black { overlay_ink += 1; } } }
    assert(overlay_ink > 0);
    let widths = [max_cell_w, min_cell_w, 11, cell_w];
    let insets = [Padding { x: 10, y: 10 }, Padding { x: 9, y: 8 }, Padding { x: 10, y: 17 }, Padding { x: 10, y: 10 }];
    for i in widths.len {
        let width = widths[i];
        let p = zoom_pixels(width as i32, 0);
        let height = 2*width;
        let px = insets[i].x;
        let py = insets[i].y;
        for y in 80..100 { for x in 70..sample_w { assert(sample(p, x, y) == sample(base, x, y)); } }
        for x in width..3*width {
            assert(sample(p, px+x, py+width-2) == white);
            assert(sample(p, px+x, py+width+2) == white);
            assert(sample(p, px+x, py+width) == black);
        }
        for y in height { for x in 3*width..4*width { assert(sample(p, px+x, py+y) == white); } }
        for x in 4*width..6*width { assert(sample(p, px+x, py+height-3) == 0xffd0d0d0); }
        assert(sample(p, px+6*width, py+height-3) == black);
        for x in width { assert(sample(p, px+x, py+2*height-1) == white); }
        var different = 0;
        for y in height { for x in width {
            if sample(p, px+x, py+y) != sample(base, 10+x*cell_w/width, 10+y*cell_h/height) { different += 1; }
        } }
        if width == cell_w { assert(different == 0); }
        if width == max_cell_w && !fontless { assert(different > 20); }
    }
    let rest = zoom_pixels(max_cell_w, 0);
    let moving = zoom_pixels(max_cell_w, bounce(77_000_000));
    for y in 34 { for x in max_cell_w {
        assert(sample(moving, 10+x, 10+y) == sample(rest, 10+x, 16+y));
    } }
    print("Zoom GLES: native overlay, ", if fontless { "fallback ink" } else { "rerasterized ink" },
          ", animation, wide cursor and box edges verified");
}

fn cursor_pixels(s: Session&, now: i64) -> Pixels {
    assert(schedule(s, now, false));
    let done, ok = qget<Done>(500);
    require(ok && done.slot == 0, "no GPU frame for cursor");
    st_close_fd(done.dma.fd);
    s.outstanding = false;
    release(s, done.slot);
    let pixels, had_pixels = qpoll<Pixels>();
    assert(had_pixels);
    return pixels;
}

fn check_padding_pixels(grid: Grid, x: i64, y: i64, right: i64, bottom: i64) {
    let black = 0xff000000 as u32;
    let paper = 0xff3377aa as u32;
    let ink = 0xffffffff as u32;
    var s = Session { grid: grid, paper: black, .. };
    s.cells.resize(grid.cols*grid.rows, Cell { bg: 0x3377aa, width: 1, .. });
    s.last.resize(s.cells.len, Stamp { .. });
    let at = grid.cols+1;
    s.cells[at] = Cell { glyph: 0x2588, fg: 0xffffff, width: 1, .. };
    s.cells[at+1] = s.cells[at];
    s.cursor_motion.target = cursor_rect(grid, at, 1, cursor_block);
    s.dirty = true;
    let p = cursor_pixels(s, 1);
    assert(sample(p, x, y) == paper && sample(p, right-1, bottom-1) == paper);
    if x > 0 { assert(sample(p, x-1, y) == black && sample(p, right, y) == black); }
    if y > 0 { assert(sample(p, x, y-1) == black && sample(p, x, bottom) == black); }
    assert(sample(p, x+cell_w, y+cell_h) == 0xff203044 && sample(p, x+2*cell_w, y+cell_h) == ink);
}

fn check_cursor_pixels() {
    let grid = grid_for(initial_size);
    var s = Session { grid: grid, paper: 0xff000000, typing_animation: typing_off, .. };
    s.cells.resize(grid.cols*grid.rows, Cell { .. });
    let at = (sample_y*columns+sample_x) as i32;
    s.cells[at] = Cell { glyph: 0x258c, fg: 0xffffff, width: 1, .. };
    s.cells[at+1] = Cell { glyph: 0x2fff0, fg: 0xffffff, width: 2, .. };
    s.last.resize(s.cells.len, Stamp { .. });
    let lead = cursor_rect(grid, at+1, 2, cursor_block);
    let paper = 0xffd0d0d0 as u32;
    let ink = 0xff203044 as u32;
    let black = 0xff000000 as u32;
    let settled_at = 1+160_000_000;
    let tail_levels = [91, 117, 144];
    let mid_samples = [9, 8, 5];
    for strength in [cursor_weak, cursor_medium, cursor_strong] {
        s.cursor_animation_strength = strength;
        s.cursor_motion.target = cursor_rect(grid, at, 1, cursor_block);
        retarget_cursor(s.cursor_motion, lead, grid.cell, strength, 1, false);
        let moving = cursor_pixels(s, 1);
        let mid = cursor_pixels(s, 1+50_000_000);
        let settled = cursor_pixels(s, settled_at);
        assert(!schedule(s, settled_at, false));
        let level = tail_levels[strength];
        assert(sample(moving, 2, 9) == 0xffffffff && abs((sample(moving, 8, 9) & 255) as i32-level) <= 1);
        assert(abs((sample(mid, mid_samples[strength], 9) & 255) as i32-level) <= 1);
        if strength == cursor_weak { assert(sample(mid, 8, 9) == black); }
        if strength == cursor_medium { assert(sample(mid, 5, 9) == black); }
        assert(sample(mid, 10, 0) == paper);
        assert(sample(settled, 8, 9) == black && sample(moving, 30, 9) == black);
        assert(sample(moving, 10, 0) == paper && sample(moving, 29, 0) == paper);
        var dark = 0;
        for y in cell_h { for x in 10..30 {
            let pixel = sample(moving, x, y);
            assert(pixel == sample(settled, x, y));
            if pixel == ink { dark += 1; }
        } }
        assert(dark > 0);
    }
    s.cursor_motion.target = cursor_rect(grid, at+2, 0, cursor_block);
    s.dirty = true;
    let continuation = cursor_pixels(s, settled_at);
    assert(sample(continuation, 10, 0) == black && sample(continuation, 20, 0) == paper);
    var trail_ink = 0;
    for y in cell_h { for x in 20..30 { if sample(continuation, x, y) == ink { trail_ink += 1; } } }
    assert(trail_ink > 0);
    s.cursor_motion.target = cursor_rect(grid, at+1, 2, cursor_beam);
    s.dirty = true;
    let beam = cursor_pixels(s, settled_at);
    assert(sample(beam, 10, 0) == paper && sample(beam, 11, 19) == paper && sample(beam, 12, 0) == black);
    print("Cursor GLES: preset tails, instant leading edge, unobscured trailing ink, legible wide block and beam verified");
}

fn check_typing_curves() {
    assert(bounce(0) == 0 && bounce(bounce_ns) == 0 && bounce(77_000_000) > 3);
    var c = Cell { glyph: 0x4e2d, fg: 0xe0c060, bg: 0x1c528c, width: 2, .. };
    c.marks[0] = 0x301;
    let base = paint_cell(c);
    var p = base;
    apply_typing(p, typing_pop, 0);
    assert(p.scale > 0.54 && p.scale < 0.56 && p.rise == 0 && p.ink == base.ink);
    apply_typing(p, typing_pop, 70_000_000);
    assert(p.scale > 1.04 && p.scale < 1.06);
    apply_typing(p, typing_pop, pop_fade_ns);
    assert(p.scale == 1.0);
    apply_typing(p, typing_fade, 0);
    assert(p.ink == 0x52e0c060 && p.rise == 0 && p.scale == 1.0);
    apply_typing(p, typing_fade, 70_000_000);
    assert(p.ink == 0xd4e0c060 && p.paper == base.paper && p.glyph == base.glyph && p.width == 2 && p.marks == base.marks);
    apply_typing(p, typing_fade, pop_fade_ns);
    assert(p.ink == base.ink);
}

fn exercise(s: Session&, term: u64, wake: i32, gpu: bool, config_gpu: bool) {
    let fd = st_pty_fd(term);
    check_typing_curves();
    if config_gpu {
        print("Config padding: x=", s.grid.inset.x, ", y=", s.grid.inset.y,
              ", surface=", s.grid.size.width, "x", s.grid.size.height);
        print("Config cursor: shape=", s.terminal.cursor_shape, ", animation=", s.cursor_animation, ", strength=", s.cursor_animation_strength);
    }
    let limit = clock_ns()+4_000_000_000;
    var stall_at = 0;
    var send_at = 0;
    var ack_at = 0;
    var drain_at = 0;
    var drained = 0;
    var first_done = 0;
    var first_slot = -1 as i32;
    var verified = !gpu;
    var config: u8[>..] = [];
    let fontless = env("STRIKER_TEST_FONTLESS", config) && config.len > 0;
    loop {
        let now = clock_ns();
        require(now < limit, "PTY / render test deadline");
        let stall, began = qpoll<Stalling>();
        if began {
            assert(stall_at == 0 && s.outstanding);
            stall_at = stall.at;
            send_at = clock_ns();
            dispatch(term, 1);
        }
        let n = pump(s, term, now);
        require(n >= 0 && !s.eof, "fixture PTY closed unexpectedly");
        if send_at != 0 && drain_at == 0 {
            drained += n;
            let seen = clock_ns();
            if ack_at == 0 && (starts(s, 4, "ACK-A") || starts(s, 4, "ACK-Z/DRAINED")) { ack_at = seen; }
            if starts(s, 4, "ACK-Z/DRAINED") {
                require(s.outstanding && first_done == 0, "render completed before PTY drain");
                drain_at = seen;
            }
        }
        let done, has = qpoll<Done>();
        if has {
            require(done.slot >= 0, "render worker failed");
            s.outstanding = false;
            release(s, done.slot);
            let pixels, have_pixels = qpoll<Pixels>();
            assert(have_pixels);
            if gpu {
                require(done.dma.fd >= 0 && done.dma.stride >= (s.grid.size.width*4) as u32, "no usable dma-buf export");
                st_close_fd(done.dma.fd);
                if config_gpu {
                    let p = pixels.probe;
                    let alpha = p.clear >> 24;
                    assert(alpha == s.paper >> 24 && p.default_bg == p.clear);
                    assert(p.ansi_bg >> 24 == alpha && p.truecolor_bg >> 24 == alpha && p.reverse_bg >> 24 == alpha);
                    if first_done != 0 {
                        print("Config GLES readback: paper alpha=", alpha, ", accent distinct from missing glyph=", flag(differs(pixels, 0, 8, 1)));
                        check_theme(s, term, p, pixels);
                    }
                } else {
                    if !fontless { check_paint_pixels(pixels.probe); }
                    check_unicode_pixels(pixels, pixels.probe, first_done != 0, fontless);
                }
            }
            if first_done == 0 {
                first_done = pixels.at;
                require(ack_at != 0 && drain_at != 0 && drain_at < first_done && drained >= burst_bytes,
                        "PTY acknowledgement and drain must precede render completion");
                require(send_at-stall_at < 250_000_000, "test dispatched too late into stall");
                require(ack_at-send_at < 250_000_000 && drain_at-send_at < 250_000_000,
                       "PTY acknowledgement or drain took >=250 ms");
                require(first_done-stall_at >= 950_000_000, "render did not stall for ~1 s");
                print("PTY ACK ", (ack_at-send_at)/1000, " us; full drain ", (drain_at-send_at)/1000,
                      " us (", drained, " bytes); render completion ", (first_done-stall_at)/1000, " us from stall start");
                dispatch(term, 2);
                assert(handle_input(s, term, now, Input { key: Key { sym: 0xe9, ch: 0xe9, .. }, .. }));
                assert(handle_input(s, term, now, Input { key: Key { sym: 0x01004e2d, ch: 0x4e2d, .. }, .. }));
                assert(handle_input(s, term, now, Input { key: Key { sym: 0xe9, ch: 0xe9, mods: 2 }, .. }));
                while !starts(s, 5, "UTF8-IN") || s.cursor != sample_y*columns+sample_x+3 {
                    require(clock_ns() < limit && pump(s, term, clock_ns()) >= 0 && !s.eof, "UTF-8 input not acknowledged");
                    assert(st_wait(0, fd, st_pty_pending(term), -1, wake, 10) == 1);
                }
                print("Unicode PTY: scalar input and Alt prefix, combining cells, wide columns and cursor verified");
                if gpu {
                    require(pixels.probe.ack_ink == 0, "stalled frame snapshot unexpectedly changed");
                    // Hold slot 0 aside so the second frame tests a distinct export.
                    s.busy[done.slot] = true;
                    first_slot = done.slot;
                    assert(schedule(s, now, true));
                }
            } else {
                require(gpu && pixels.probe.ack_ink > 0, "PTY acknowledgement was not drawn by GLES");
                if !fontless && !config_gpu {
                    print("GLES readback: default/ANSI/truecolor/reverse paper alpha=128, opaque tinted-paper glyphs, glyph ink=", pixels.probe.ink,
                          ", AA edge pixels=", pixels.probe.edges, ", ACK ink=", pixels.probe.ack_ink,
                          "; dma-buf fourcc=", fourcc(done.dma.format), ", stride=", done.dma.stride);
                }
                verified = true;
            }
        }
        if first_done != 0 && verified { break; }
        if stall_at == 0 && starts(s, rows-1, "READY") && s.cursor == sample_y*columns+sample_x+4 && !s.outstanding {
            if !config_gpu { check_style(s); }
            check_unicode_cells(s);
            assert(schedule(s, now, true));
            continue;
        }
        assert(st_wait(0, fd, st_pty_pending(term), -1, wake, 100) == 1);
    }
    if gpu {
        if !config_gpu {
            print("GLES readback: ", if fontless { "fontless fallback" } else { "Unicode ink, combining overlay and wide fallback" },
                  ", cursor spans, continuous boxes, block/braille and atlas eviction verified");
        }
        check_fixture_typing(s, term, wake, first_slot);
        if !config_gpu {
            check_zoom_pixels(fontless);
            check_cursor_pixels();
            check_padding_pixels(grid_for(Size { width: 245, height: 105 }, cell_w, Padding { x: 6, y: 6 }), 7, 12, 237, 92);
            check_padding_pixels(grid_for(Size { width: sample_w, height: sample_h }, cell_w, Padding { x: 12, y: 6 }), 15, 10, 225, 90);
            check_padding_pixels(grid_for(Size { width: 247, height: 107 }), 8, 13, 238, 93);
            check_padding_pixels(grid_for(Size { width: sample_w, height: sample_h }, cell_w, Padding { x: 0, y: 0 }), 0, 0, 240, 100);
            print("Padding GLES: centered grid edges, paper, ink and block cursor verified");
        }
    }
    check_typing(s.typing_animation, gpu);
}

fn job_label_args(live: const Terminal&) -> bool {
    return live.alternate == 0 && live.mouse == 0;
}

fn sample_jobs(s: Session&, term: u64, now: i64) {
    if !s.jobs.available { return; }
    let j: Jobs& = s.jobs;
    let live = input_terminal(s, term);
    let primary = !s.eof && job_label_args(live);
    if primary == j.primary && now < j.next_sample && (!j.hint || now < j.hint_end) { return; }
    if now >= j.next_sample || primary != j.primary {
        j.next_sample = now+job_sample_ns;
        let foreground = if s.eof { fg_exited } else { st_pty_job_group(term, flag(s.shell)) };
        let group = max(0, foreground);
        let idle = foreground == 0;
        if s.prompt == prompt_jobs && j.phase == JobPhase.Attached &&
           (group != j.group || primary != j.primary || idle != j.shell_idle) {
            current_job(j, group > 0);
            s.dirty = true;
        }
        j.primary = primary;
        j.shell_idle = idle;
        if job_hint(j, group, primary && group != 0, now) { s.dirty = true; }
    } else if job_hint(j, j.group, j.hint_eligible, now) { s.dirty = true; }
}

fn paste_pending(s: const Session&, term: u64) -> bool {
    return s.paste.term != 0 || st_pty_paste_pending(term) != 0;
}

fn start_parking(s: Session&, term: u64, now: i64) {
    let j: Jobs& = s.jobs;
    if !can_park(s) || st_pty_status(term) >= 0 { j.feedback = JobFeedback.Failed; }
    else if paste_pending(s, term) { j.feedback = JobFeedback.Paste; }
    else {
        // The foreground group supplies a best-effort label, never session identity.
        let foreground = st_pty_job_group(term, flag(s.shell));
        var live = Terminal { .. };
        st_pty_state(term, live);
        j.park_group = foreground;
        j.park_with_args = job_label_args(live);
        j.park_done = foreground <= 0;
        copy_label(j.parked_label, if foreground == 0 { shell_job } else { unknown_job });
        current_job(j, foreground > 0);
        j.park_ticket = if j.park_done { 0 } else { j.current_serial };
        j.park_label_due = if j.park_done { now } else { now+park_label_wait };
        j.deadline = now+wait_ns;
        j.phase = JobPhase.Replacement;
        j.feedback = JobFeedback.None;
    }
    s.dirty = true;
}

fn abandon_replacement(j: Jobs&) {
    st_close_fd(j.channel);
    st_jobs_unpublish(j.lease);
    j.channel = -1;
    j.lease = 0;
    j.phase = JobPhase.Attached;
    j.park_ticket = 0;
    j.parked_label.clear();
    current_job(j, false);
}

fn close_request(s: Session&) {
    st_close_fd(s.jobs.channel);
    s.jobs.channel = -1;
}

fn ask_to_resume(s: Session&, now: i64) {
    let id = s.jobs.entries[s.jobs.position.picked].id;
    s.jobs.channel = st_jobs_request(id);
    s.jobs.deadline = now+1_750_000_000;
    if s.jobs.channel < 0 {
        list_jobs(s.jobs);
        s.jobs.feedback = JobFeedback.Failed;
    } else { s.jobs.feedback = JobFeedback.Waiting; }
    s.dirty = true;
}

fn apply_job_lookups(s: Session&, term: u64, view: u64) {
    let j: Jobs& = s.jobs;
    if !j.busy { return; }
    let done, idle = qpoll<JobLookupDone>();
    if idle { j.busy = false; }
    let response, got_label = qpoll<JobLabel>();
    if got_label {
        if response.title {
            if response.serial == j.title_serial && j.phase == JobPhase.Attached {
                if st_pty_job_group(term, 0) != j.title_group { sync_title(s, term, view, true); }
                else {
                    var name: u8[..job_label_bytes+1] = [];
                    name.append(response.label[..]);
                    name.push(0);
                    st_view_title(view, name[0]);
                }
            }
        } else if j.phase == JobPhase.Replacement && response.serial == j.park_ticket {
            if response.label.len > 0 { copy_label(j.parked_label, response.label[..]); }
            j.park_done = true;
        } else if s.prompt == prompt_jobs && response.serial == j.current_serial {
            copy_label(j.current, response.label[..]);
            j.current_loading = false;
            s.dirty = true;
        }
    }
    let list, got_list = qpoll<JobRows>();
    if got_list && s.prompt == prompt_jobs && list.serial == j.list_serial {
        if !list.available && j.feedback == JobFeedback.None { j.feedback = JobFeedback.Unavailable; }
        let selected = if j.count > 0 { j.entries[j.position.picked].id } else { 0 as u64 };
        for i in j.count { j.entries[i].label.clear(); }
        j.count = list.entries.len as i32;
        for i in j.count {
            let row = &list.entries[i];
            j.entries[i].id = row.id;
            copy_label(j.entries[i].label, row.label[..]);
            if row.id == selected { j.position.picked = i; }
        }
        j.listing = false;
        picker_reveal(j.position, j.count, picker_layout(s.grid.size, true).rows);
        jobs_rows_changed(s);
    }
}

fn replacement_tick(s: Session&, term: u64, view: u64, now: i64, config: const u8[:]) -> bool {
    let j: Jobs& = s.jobs;
    if j.phase != JobPhase.Replacement { return false; }
    if now < j.deadline && j.channel < 0 {
        if !j.park_done && now < j.park_label_due { return false; }
        j.current_wanted = false;
        j.park_ticket = 0;
        if can_park(s) && st_pty_status(term) < 0 && !paste_pending(s, term) {
            j.lease = st_jobs_publish();
            if j.lease != 0 {
                let shell_group = if s.shell { j.park_group } else { 0 };
                j.channel = st_jobs_spawn(config[0], term, shell_group);
            }
            if j.channel >= 0 { return false; }
        }
    } else if now < j.deadline {
        let response = st_jobs_response(j.channel);
        if response == 0 { return false; }
        // The same owned PTY can outlive a foreground command or mode change.
        if response == 1 && can_park(s) && st_pty_status(term) < 0 && !paste_pending(s, term) &&
           st_jobs_signal(j.channel) == 1 {
            st_close_fd(j.channel);
            j.channel = -1;
            j.phase = JobPhase.Parked;
            j.park_ticket = 0;
            j.hint_end = 0;
            j.hint = false;
            cancel_jobs_panel(j);
            st_view_hide(view);
            return true;
        }
    }
    abandon_replacement(j);
    if s.prompt == prompt_jobs { current_job(j, !s.eof && j.group > 0); }
    j.feedback = JobFeedback.Failed;
    s.dirty = true;
    return false;
}

fn parked_request(j: Jobs&, now: i64) -> i32 {
    for i in 4 {
        if j.peer < 0 {
            j.peer = st_jobs_accept(j.lease);
            if j.peer < 0 { break; }
            j.peer_due = now+peer_lifetime;
        }
        let request = st_jobs_read_request(j.peer);
        if request == 0 && now < j.peer_due { break; }
        let peer = j.peer;
        j.peer = -1;
        if request == 'J' { return peer; }
        if request == 'L' {
            let empty = 0 as u8;
            let bytes: const u8& = if j.parked_label.len == 0 { empty } else { j.parked_label[0] };
            st_jobs_send_label(peer, bytes, j.parked_label.len as i32);
        }
        st_close_fd(peer);
    }
    return -1;
}

fn sync_title(s: Session&, term: u64, view: u64, force: bool = false) {
    var title: u8[257] = [0; 257];
    if st_pty_take_title(term, title[0], flag(force)) == 0 { return; }
    let j: Jobs& = s.jobs;
    j.title_serial += 1;
    j.title_wanted = false;
    j.title_group = 0;
    if title[0] == 0 && !s.eof && j.phase == JobPhase.Attached {
        let live = input_terminal(s, term);
        if live.alternate != 0 || live.mouse != 0 {
            j.title_group = max(0, st_pty_job_group(term, 0));
            j.title_wanted = j.title_group > 0;
            if j.title_wanted { return; }
        }
    }
    st_view_title(view, title[0]);
}

// On successful reattachment the same PTY is resized by display_loop, never
// replaced. This lane does no snapshots, frame requests or GPU work.
fn parked_loop(s: Session&, term: u64, view: u64&, wake: i32, reload: Reload&, config_path: const u8[:]) -> i32 {
    loop {
        let status = st_pty_status(term);
        if status >= 0 { return status; }
        let now = clock_ns();
        if pump(s, term, now, false) < 0 { return -1; }
        let done, got = qpoll<Done>();
        if got {
            s.outstanding = false;
            st_close_fd(done.dma.fd);
            if done.slot < 0 { return -1; }
            release(s, done.slot);
        }
        config_tick(reload, s, term, now, config_path);
        if view != 0 { sync_title(s, term, view); }
        if s.jobs.phase == JobPhase.Parked {
            let fd = parked_request(s.jobs, now);
            if fd >= 0 {
                if view == 0 {
                    let size = start_size(s.padding, s.grid.cell.width);
                    view = st_view_reopen(size, guard_w+2*guard_margin, guard_h+2*guard_margin, flag(s.scroll_trace));
                    if view != 0 { sync_title(s, term, view, true); }
                }
                if view != 0 {
                    s.jobs.phase = JobPhase.Reattaching;
                    s.jobs.mapping = false;
                    s.jobs.channel = fd;
                    s.jobs.deadline = now+1_500_000_000;
                } else { st_close_fd(fd); }
            }
        }
        if s.jobs.phase == JobPhase.Reattaching {
            let peer = st_jobs_response(s.jobs.channel);
            if peer == 0 && !s.jobs.mapping {
                let show = st_view_show(view);
                s.jobs.mapping = show == 1;
            }
            let state = if s.jobs.mapping { st_view_reveal(view) } else { -1 as i32 };
            if peer == 0 && state == 1 && st_jobs_signal(s.jobs.channel) == 1 {
                // The request already explicitly selected this job. Only this
                // one request can claim it; all queued clients are disconnected.
                st_close_fd(s.jobs.channel);
                st_jobs_unpublish(s.jobs.lease);
                s.jobs.channel = -1;
                s.jobs.lease = 0;
                s.jobs.phase = JobPhase.Attached;
                s.jobs.parked_label.clear();
                s.jobs.since = now;
                s.jobs.next_sample = 0;
                st_view_activate(view);
                set_guard(s, view, 0);
                refresh(s, term, now, true);
                sync_title(s, term, view, true);
                return loop_reattached;
            }
            if peer != 0 || state >= 0 || now >= s.jobs.deadline {
                st_view_hide(view);
                st_close_fd(s.jobs.channel);
                s.jobs.channel = -1;
                s.jobs.phase = JobPhase.Parked;
            }
        }
        let attaching = s.jobs.phase == JobPhase.Reattaching;
        let fd = if s.eof { -1 as i32 } else { st_pty_fd(term) };
        let endpoint = if attaching { s.jobs.channel } else if s.jobs.peer >= 0 { s.jobs.peer } else { st_jobs_fd(s.jobs.lease) };
        let due = config_due(reload, s, if attaching { s.jobs.deadline } else if s.jobs.peer >= 0 { s.jobs.peer_due } else { 0 });
        let ms = sync_wait(term, clock_ns(), due);
        if st_wait_job(view, fd, st_pty_pending(term), st_pty_child_fd(term), wake, ms, endpoint) != 1 {
            if view == 0 { return -1; }
            // A new request can negotiate a fresh display connection. Never
            // hang up the live PTY just because its compositor vanished.
            st_view_close(view);
            view = 0;
            st_close_fd(s.jobs.channel);
            s.jobs.channel = -1;
            s.jobs.phase = JobPhase.Parked;
        }
    }
}

const loop_parked = -10;
const loop_reattached = -11;

fn display_loop(s: Session&, term: u64, view: u64, wake: i32, smoke: bool, replacement: i32&,
                park_config: const u8[:], reload: Reload&, config_path: const u8[:]) -> i32 {
    let fd = st_pty_fd(term);
    let child = st_pty_child_fd(term);
    var sent = false;
    var reused = false;
    var fixture_ready = !developer_build || !s.fixture;
    var ready_sent = replacement < 0;
    var ready_committed = replacement < 0;
    let ready_deadline = clock_ns()+wait_ns;
    loop {
        if s.render_starting {
            let ready, got = qpoll<RenderReady>();
            s.render_starting = !got;
        }
        let state = st_view_ready(view);
        if state < 0 { return -1; }
        let frames = st_view_frames(view);
        let released = st_view_release(view);
        let discarded = st_view_discarded(view);
        for i in slots {
            if (discarded & (1 << i)) != 0 { s.slot_revision[i] = 0; }
            if ((released | discarded) & (1 << i)) != 0 { release(s, i as i32); }
        }
        let now = clock_ns();
        var size = Size { .. };
        let revision = st_view_size(view, size);
        let status = st_pty_status(term);
        if status >= 0 {
            // A short-lived command can exit before its last OSC is read.
            if s.notices.enabled && pump(s, term, now) < 0 { return -1; }
            return if developer_build && smoke { -1 } else { status };
        }
        if revision != s.revision {
            s.revision = revision;
            if !resize_grid(s, term, size, s.grid.cell.width, now) { return -1; }
            if s.prompt == prompt_history { history_reveal(s.history, picker_layout(size, true).rows); }
            if s.prompt == prompt_jobs { picker_reveal(s.jobs.position, s.jobs.count, picker_layout(size, true).rows); }
            if s.prompt != 0 { set_guard(s, view, s.prompt, s.paste.term != 0); }
        }
        if pump(s, term, now) < 0 { return -1; }
        let previous_group = s.jobs.group;
        sample_jobs(s, term, now);
        sync_title(s, term, view, s.jobs.title_group > 0 && previous_group != s.jobs.group);
        if developer_build && !fixture_ready && starts(s, rows-1, "READY") { fixture_ready = true; }
        if s.prompt == prompt_history {
            if s.eof || st_view_focused(view) == 0 || (s.history.phase == HistoryPhase.Ready &&
                (now >= s.history.deadline || st_pty_history_context(term) != 1)) ||
                (s.history.phase == HistoryPhase.Loading && st_pty_history_context(term) != 1) {
                close_history(s, term, view, now, false);
            } else if s.history.phase == HistoryPhase.Loading && history_load(s.history, term, now) {
                set_guard(s, view, prompt_history);
            }
        }
        if !ready_committed {
            if !ready_sent && frames > 0 {
                if st_jobs_signal(replacement) != 1 { return 0; }
                ready_sent = true;
            }
            let response = st_jobs_response(replacement);
            if response < 0 || now >= ready_deadline { return 0; }
            if response == 1 {
                st_close_fd(replacement);
                replacement = -1;
                ready_committed = true;
            }
        }
        apply_job_lookups(s, term, view);
        if replacement_tick(s, term, view, now, park_config) { return loop_parked; }
        if s.jobs.phase == JobPhase.Attached && s.jobs.channel >= 0 {
            let reply = st_jobs_response(s.jobs.channel);
            if reply != 0 || now >= s.jobs.deadline {
                close_request(s);
                list_jobs(s.jobs);
                s.jobs.feedback = if reply == 1 { JobFeedback.Resumed } else { JobFeedback.Failed };
                s.dirty = true;
            }
        }
        var input = Input { .. };
        var kept = false;
        while st_view_input(view, input) == 1 {
            // Consume the rest of the already dispatched batch after Keep;
            // repeats and close requests queued for that prompt are not PTY input.
            if kept { continue; }
            if !ready_committed { if input.kind == input_close { return 0; } continue; }
            if s.jobs.phase == JobPhase.Replacement {
                if input.kind == input_key && input.key.mods == 0 && input.key.sym == escape {
                    abandon_replacement(s.jobs);
                    set_guard(s, view, 0);
                    kept = true;
                }
                continue;
            }
            let zoom = zoom_input(s, term, view, now, input);
            if zoom < 0 { return -1; }
            if zoom != 0 { continue; }
            if s.prompt == prompt_history {
                kept = history_input(s, term, view, now, input);
                continue;
            }
            if input.kind == input_close {
                if s.prompt == prompt_jobs { close_request(s); set_guard(s, view, 0); kept = true; continue; }
                if s.prompt != 0 { continue; }
                if developer_build && s.fixture { return if smoke { -1 } else { 0 }; }
                let fg = st_pty_foreground(term);
                if fg == fg_exited { return st_pty_status(term); }
                if s.shell && fg == fg_shell { return 0; }
                if s.search.active { close_search(s, term, now); }
                // Balance any app press before the overlay takes routing.
                if st_pty_mouse_reset(term) != 1 { return -1; }
                set_guard(s, view, if !s.shell { guard_program } else if fg == fg_job { guard_job } else { guard_unknown },
                          can_park(s) && s.paste.term != 0);
                continue;
            }
            if s.prompt != 0 {
                let choice = guard_input(s, input, s.guard_frame != 0 && input.delta >= s.guard_frame);
                if choice == 2 {
                    let exited = st_pty_status(term);
                    return if exited >= 0 { exited } else { 0 };
                }
                if choice == 1 { close_request(s); set_guard(s, view, 0, s.paste.term != 0); kept = true; }
                if choice == 3 && s.jobs.channel < 0 { start_parking(s, term, now); kept = true; }
                if choice == 4 && s.jobs.channel < 0 { ask_to_resume(s, now); kept = true; }
                continue;
            }
            if !s.search.active && (!developer_build || !s.fixture) && input.kind == input_key && input.key.mods == (ctrl | shift) &&
               (input.key.ch == 'h' || input.key.ch == 'H') {
                if input.physical == 0 || s.paste.term != 0 || st_pty_paste_pending(term) != 0 { continue; }
                st_view_stop_repeat(view, input.serial);
                if st_pty_mouse_reset(term) != 1 { return -1; }
                let requested = !s.eof && st_pty_history_begin(term) == 1;
                s.history = History { phase: if requested { HistoryPhase.Loading } else { HistoryPhase.Unavailable },
                                      deadline: now+history_wait, .. };
                set_guard(s, view, prompt_history);
                kept = true;
                continue;
            }
            if !s.search.active && (!developer_build || !s.fixture) && input.kind == input_key && input.key.mods == (ctrl | shift) &&
               (input.key.ch == 'j' || input.key.ch == 'J') {
                if input.physical == 0 { continue; }
                st_view_stop_repeat(view, input.serial);
                if paste_pending(s, term) {
                    // Do not open a modal that would cancel or redirect this paste.
                    write_stderr("Striker: finish the pending paste before opening Jobs\n");
                    continue;
                }
                if st_pty_mouse_reset(term) != 1 { return -1; }
                set_guard(s, view, prompt_jobs);
                if s.jobs.available {
                    s.jobs.next_sample = 0;
                    sample_jobs(s, term, now);
                    current_job(s.jobs, !s.eof && s.jobs.group > 0);
                    list_jobs(s.jobs);
                } else { s.jobs.feedback = JobFeedback.Unavailable; }
                kept = true;
                continue;
            }
            if developer_build && !s.search.active && s.fixture && input.kind == input_key && input.key.sym == escape { return if smoke { -1 } else { 0 }; }
            if (!s.eof || s.search.active) && !handle_input(s, term, now, input, view) { return -1; }
        }
        queue_jobs(s.jobs, term, wake);
        finish_paste(s, term, view, now);
        config_tick(reload, s, term, now, config_path);
        if developer_build && smoke && !sent && frames > 0 {
            dispatch(term, 'X');
            sent = true;
        }
        if developer_build && s.eof && smoke { return -1; }
        if developer_build && smoke && frames >= 4 && starts(s, 8, "X") && !s.outstanding {
            require(reused, "no released Wayland buffer was reused");
            print("Wayland: ", frames, " compositor frame callbacks; PTY echo and released dma-buf reuse verified");
            return 0;
        }
        let done, has = qpoll<Done>();
        if has {
            s.outstanding = false;
            if done.slot < 0 { return -1; }
            var ok = 1 as i32;
            let current_target = !s.reset_targets && done.revision == revision;
            if current_target && done.zoom_serial == s.zoom_serial {
                if developer_build && smoke && done.dma.fd < 0 { reused = true; }
                ok = st_view_submit(view, done.slot, s.grid.size, s.revision, done.dma);
                s.slot_revision[done.slot] = s.revision;
                if s.prompt != 0 && done.prompt_serial == s.guard_serial && s.guard_frame == 0 { s.guard_frame = frames+1; }
            } else {
                release(s, done.slot);
                s.slot_revision[done.slot] = 0;
            }
            st_close_fd(done.dma.fd);
            if ok != 1 { return -1; }
            config_tick(reload, s, term, now, config_path);
        }
        // A discarded result can leave the view ready without another event.
        if !s.render_starting && (!s.eof || s.prompt != 0 || s.dirty) && st_view_ready(view) == 1 && fixture_ready {
            schedule(s, now, developer_build && smoke && sent && frames < 4);
        }
        let waiting = if s.jobs.channel >= 0 { s.jobs.channel }
                      else if !ready_committed { replacement }
                      else if s.history.phase == HistoryPhase.Loading { st_pty_history_fd(term) } else { -1 as i32 };
        var due = if s.jobs.channel >= 0 { s.jobs.deadline }
                  else if s.jobs.phase == JobPhase.Replacement { s.jobs.park_label_due }
                  else if !ready_committed { ready_deadline } else { 0 };
        if s.jobs.available && !s.eof {
            let sample = if s.jobs.hint { min(s.jobs.next_sample, s.jobs.hint_end) } else { s.jobs.next_sample };
            due = if due == 0 { sample } else { min(sample, due) };
        }
        let history_due = if s.history.phase == HistoryPhase.Loading || s.history.phase == HistoryPhase.Ready { s.history.deadline } else { 0 };
        let next = if due == 0 { history_due } else if history_due == 0 { due } else { min(due, history_due) };
        let ms = sync_wait(term, clock_ns(), config_due(reload, s, next));
        if st_wait_job(view, if s.eof { -1 } else { fd }, st_pty_pending(term), child, wake, ms, waiting) != 1 { return -1; }
    }
}

fn default_config_path(path: u8[>..]&) {
    if !env("XDG_CONFIG_HOME", path) || path.len == 0 || path[0] != '/' {
        path.clear();
        if !env("HOME", path) || path.len == 0 { path.clear(); return; }
        path.append("/.config");
    }
    path.append("/striker/striker.toml");
}

fn default_config() -> Config {
    return Config { opacity: default_opacity, typing_animation: typing_bounce, notifications: 1,
                    lines_per_tick: default_lines_per_tick, cursor_shape: cursor_beam,
                    cursor_animation: cursor_neovide, cursor_animation_strength: cursor_strong,
                    padding: default_padding, history: default_history, .. };
}

fn config_paper(config: const Config&) -> u32 {
    let background = if config.theme.bg == 0 { paper_rgb } else { config.theme.bg & 0xffffff };
    return (config.opacity << 24) | background;
}

thread_fn watch_config(path: u8[], required: i32, wake: i32) {
    let watch = st_config_watch_open();
    defer st_config_watch_close(watch);
    var initial = true;
    loop {
        let check = qget<ConfigCheck>();
        if check.stop { break; }
        if check.accept { st_config_watch_accept(watch); }
        if check.validate {
            assert(qput(ConfigVerdict { status: st_config_watch_validate(watch) }));
            assert(st_signal(wake) == 1);
            continue;
        }
        var candidate = ConfigLoaded { config: default_config(), .. };
        candidate.changed = initial || (watch != 0 && st_config_watch_changed(watch) == 1);
        if candidate.changed {
            candidate.ok = watch != 0 && st_config_load(path[0], required, candidate.config, watch, candidate.report) == 1;
            if watch == 0 {
                config_report_path(candidate.report, path);
                config_message(candidate.report, "could not allocate configuration watcher");
            }
        }
        initial = false;
        assert(qput(candidate));
        assert(st_signal(wake) == 1);
    }
}

fn config_report_path(report: ConfigReport&, path: const u8[:]) {
    let text = config_cstr(path);
    let start = if text.len >= report.path.len { text.len-report.path.len+4 } else { 0 };
    let prefix = if start > 0 { 3 } else { 0 };
    for i in prefix { report.path[i] = '.'; }
    for i in start..text.len { report.path[i-start+prefix] = text[i]; }
    report.path[text.len-start+prefix] = 0;
}

fn config_message(report: ConfigReport&, message: const u8[:]) {
    let len = min(message.len, report.message.len-1);
    for i in len { report.message[i] = message[i]; }
    report.message[len] = 0;
}

fn config_feedback(s: Session&, now: i64, report: const ConfigReport&) {
    if s.config_report != report {
        let where = if report.line > 0 { str(config_cstr(report.path), ":", report.line) } else { str(config_cstr(report.path)) };
        write_stderr(str("Striker: ", where, ": ", config_cstr(report.message), "\n"));
    }
    s.config_report = report;
    s.config_error_until = now+config_error_ns;
    s.config_error = true;
    s.zoom_serial += 1;
    s.dirty = true;
}

fn clear_config_feedback(s: Session&) {
    if s.config_error {
        s.config_error = false;
        s.config_error_until = 0;
        s.zoom_serial += 1;
        s.dirty = true;
    }
}

fn start_config_reload(r: Reload&, path: const u8[:], required: i32, wake: i32, initial: const Config&) {
    if path.len == 0 { return; }
    qlimit<ConfigCheck>(1);
    qlimit<ConfigLoaded>(1);
    qlimit<ConfigVerdict>(1);
    qlimit<PrepareFont>(1);
    qlimit<PreparedFont>(1);
    r.active = initial;
    var owned: u8[>..] = [];
    owned.append(path);
    r.worker = thread_spawn(watch_config, copy(owned), required, wake);
}

fn stop_config_reload(r: const Reload&) {
    if r.worker < 0 { return; }
    if r.phase == ReloadPhase.Reading { qget<ConfigLoaded>(); }
    if r.phase == ReloadPhase.Validating { qget<ConfigVerdict>(); }
    assert(qput(ConfigCheck { stop: true, .. }));
    assert(thread_wait(r.worker));
}

fn apply_config(s: Session&, term: u64, now: i64, current: const Config&, next: const Config&) -> bool {
    let size_changed = current.font.size != next.font.size;
    let base_width = font_cell_width(next.font.size);
    let width = if size_changed { base_width } else { s.grid.cell.width };
    let geometry = next.padding != current.padding || width != s.grid.cell.width;
    if geometry {
        let grid = grid_for(s.grid.size, width, next.padding);
        if !reflow_grid(s, term, grid, now, false, next.history) { return false; }
    } else if current.history != next.history {
        assert(st_pty_set_history_limit(term, next.history) == 1);
    }
    if !geometry {
        var actual = Terminal { .. };
        st_pty_state(term, actual);
        if s.scroll > actual.history { s.scroll = actual.history; s.scroll_col = 0; }
        if s.selection.active && (s.selection.range.lo/s.grid.cols < actual.end-actual.history) { clear_selection(s); }
    }
    if current.theme != next.theme { st_pty_set_theme(term, next.theme); }
    if current.cursor_shape != next.cursor_shape { st_pty_set_cursor_default(term, next.cursor_shape); }
    if current.notifications != next.notifications {
        s.notices.enabled = next.notifications != 0;
        st_pty_set_notifications(term, next.notifications);
    }
    if current.lines_per_tick != next.lines_per_tick { reset_scroll_input(s); }
    if current.typing_animation != next.typing_animation {
        for i in s.last.len { s.last[i].at = 0; }
        s.echo.keys.clear();
    }
    s.padding = next.padding;
    s.base_cell_width = base_width;
    s.lines_per_tick = next.lines_per_tick;
    s.copy_on_select = next.copy_on_select != 0;
    s.paper = config_paper(next);
    s.typing_animation = next.typing_animation;
    s.cursor_animation = next.cursor_animation;
    s.cursor_animation_strength = next.cursor_animation_strength;
    refresh(s, term, now, geometry, true);
    s.zoom_serial += 1;
    s.dirty = true;
    return true;
}

fn config_tick(r: Reload&, s: Session&, term: u64, now: i64, path: const u8[:]) {
    if s.config_error && now >= s.config_error_until { clear_config_feedback(s); }
    if r.worker < 0 { return; }
    if r.phase == ReloadPhase.FinishFont {
        let done, got = qpoll<PreparedFont>();
        if !got { return; }
        assert(done.ok);
        r.phase = ReloadPhase.Idle;
        s.render_config_busy = false;
    }
    if r.phase == ReloadPhase.Idle && now >= r.next {
        assert(qput(ConfigCheck { accept: r.accepted, .. }));
        r.accepted = false;
        r.phase = ReloadPhase.Reading;
        r.next = now+config_poll_ms*1_000_000;
    }
    if r.phase == ReloadPhase.Reading {
        let candidate, got = qpoll<ConfigLoaded>();
        if !got { return; }
        r.phase = ReloadPhase.Idle;
        if !candidate.changed { return; }
        if !candidate.ok { config_feedback(s, now, candidate.report); return; }
        r.candidate = candidate;
        r.phase = if candidate.config.font != r.active.font || candidate.config.font_path != r.active.font_path {
            ReloadPhase.AwaitFont
        } else { ReloadPhase.Ready };
    }
    if r.phase == ReloadPhase.AwaitFont && !s.outstanding {
        assert(qput(PrepareFont { font: config_font(r.candidate.config, path) }));
        assert(qput(Job { slot: render_prepare_fonts, .. }));
        s.render_config_busy = true;
        r.phase = ReloadPhase.Font;
    }
    if r.phase == ReloadPhase.Font {
        let prepared, got = qpoll<PreparedFont>();
        if !got { return; }
        if !prepared.ok {
            var report = r.candidate.report;
            config_report_path(report, path);
            if prepared.error.slot >= 0 && prepared.error.slot <= font_styles { report.line = report.font_lines[prepared.error.slot]; }
            report.message = prepared.error.message;
            config_feedback(s, now, report);
            s.render_config_busy = false;
            r.phase = ReloadPhase.Idle;
            return;
        }
        r.phase = ReloadPhase.Ready;
    }
    if s.sync_due != 0 || st_pty_sync_deadline(term) != 0 { return; }
    if r.phase == ReloadPhase.Ready {
        assert(qput(ConfigCheck { validate: true, .. }));
        r.phase = ReloadPhase.Validating;
    }
    if r.phase != ReloadPhase.Validating { return; }
    let result, got = qpoll<ConfigVerdict>();
    if !got { return; }
    assert(result.status == config_ready || result.status == config_stale);
    let fresh = result.status == config_ready;
    let ok = fresh && (r.active == r.candidate.config || apply_config(s, term, now, r.active, r.candidate.config));
    if s.render_config_busy {
        assert(qput(Job { slot: if ok { render_commit_fonts } else { render_discard_fonts }, .. }));
        r.phase = ReloadPhase.FinishFont;
    } else { r.phase = ReloadPhase.Idle; }
    if ok {
        r.active = r.candidate.config;
        r.accepted = true;
        clear_config_feedback(s);
    } else if !fresh { r.next = now; }
    else {
        var report = ConfigReport { .. };
        config_report_path(report, path);
        config_message(report, "could not resize terminal for new configuration");
        config_feedback(s, now, report);
    }
}

fn config_due(r: const Reload&, s: const Session&, due: i64) -> i64 {
    var next = due;
    if s.config_error && (next == 0 || s.config_error_until < next) { next = s.config_error_until; }
    if r.worker >= 0 && r.phase == ReloadPhase.Idle && (next == 0 || r.next < next) { next = r.next; }
    return next;
}

fn font_cell_width(points: f32) -> i32 { (points*cell_w/default_font_size+0.5) as! i32 }

fn reload_until<condition: fn()>(r: Reload&, s: Session&, term: u64, wake: i32, path: const u8[:]) {
    let deadline = clock_ns()+2_500_000_000;
    loop {
        let now = clock_ns();
        assert(pump(s, term, now) >= 0);
        config_tick(r, s, term, now, path);
        if condition() { return; }
        require(now < deadline, "reload fixture timed out");
        assert(st_wait(0, st_pty_fd(term), st_pty_pending(term), -1, wake, 10) == 1);
    }
}

fn reload_fixture(path: const u8[:]) {
    require(path.len > 1 && path[path.len-1] == 0, "missing synthetic config path");
    let main = config_cstr(path);
    var slash = main.len;
    while slash > 0 && main[slash-1] != '/' { slash -= 1; }
    let theme = str(main[..slash], "theme.toml");
    let nested = str(main[..slash], "nested.toml");
    let child = "/proc/self/exe\0--cursor-fixture\0";
    let initial = default_config();
    let grid = grid_for(Size { width: sample_w, height: sample_h });
    let term = st_pty_open_history(child[0], child.len as i32, grid, 1, 0, initial.theme, initial.cursor_shape);
    assert(term != 0);
    defer st_pty_close(term);
    cursor_read(term, 1);
    let colored = "A\x1b[31mB\x1b[38;5;160mC\x1b[38;2;18;52;86mD\x1b[0m";
    for i in grid.rows+1 {
        if i > 0 { cursor_chunk(term, "\r\n"); }
        cursor_chunk(term, colored);
    }
    cursor_chunk(term, "\x1b[6 q");
    var s = Session { grid: grid, .. };
    refresh(s, term, clock_ns(), true);
    assert(s.terminal.history == 1 && s.terminal.cursor_shape == cursor_beam);
    var saved: Cell[64] = [Cell { .. }; 64];
    st_pty_row(term, -1, saved[0]);
    let baseline = saved;
    let wake = st_signal_open();
    assert(wake >= 0);
    qlimit<Job>(1);
    qlimit<Done>(1);
    qlimit<Pixels>(1);
    qlimit<Stalling>(1);
    let worker = thread_spawn(render, 2 as i32, wake, config_font(initial, path), 0 as u64);
    defer stop_renderer(s, worker, wake);
    var r = Reload { .. };
    start_config_reload(r, path, 0, wake, initial);
    defer stop_config_reload(r);
    reload_until(r, s, term, wake, path) { r.phase == ReloadPhase.Idle && r.next != 0 }
    assert(!s.config_error);
    let base = font_frame(s, clock_ns(), true);
    let zoom = Input { key: Key { ch: '=', mods: ctrl, .. }, physical: 1, .. };
    assert(zoom_input(s, term, 0, clock_ns(), zoom) == 1 && s.grid.cell.width == 11);
    let before_history = s.terminal.history;
    assert(before_history > 0);
    assert(write_file_atomic(main, "[window\n"));
    reload_until(r, s, term, wake, path) { s.config_error }
    assert(s.config_report.line == 1 && config_cstr(s.config_report.message)[..12] == "invalid TOML");
    assert(s.paper == default_paper && s.terminal.history == before_history && s.grid.cell.width == 11);
    let error_frame = font_frame(s, clock_ns());
    assert(sample(error_frame, 4, 52) == 0xff382326);
    config_tick(r, s, term, s.config_error_until, path);
    assert(!s.config_error);
    r.next = clock_ns();
    let settings = "general.import = ['theme.toml']\nwindow.opacity = 222\nwindow.cursor_shape = 'block'\nwindow.typing_animation = 'off'\nwindow.cursor_animation = 'neovide'\nwindow.cursor_animation_strength = 'strong'\nterminal.notifications = false\nscrolling.history = 30\nscrolling.lines_per_tick = 9\nselection.copy_on_select = true\n";
    assert(write_file_atomic(main, settings));
    reload_until(r, s, term, wake, path) { s.config_error && config_cstr(s.config_report.path) == theme }
    assert(s.paper == default_paper && s.terminal.history == before_history);
    assert(write_file_atomic(theme, "general.import = ['nested.toml']\n[colors.primary]\nforeground = true\n"));
    reload_until(r, s, term, wake, path) { config_cstr(s.config_report.path) == nested }
    assert(write_file_atomic(nested, "[colors.primary]\nbackground = '#010203'\n"));
    reload_until(r, s, term, wake, path) { config_cstr(s.config_report.path) == theme && s.config_report.line == 3 }
    assert(write_file_atomic(theme, "general.import = ['nested.toml']\n[colors.primary]\nforeground = '#a1b2c3'\n[colors.normal]\nred = '#b10b20'\n[[colors.indexed_colors]]\nindex = 160\ncolor = '#c01032'\n"));
    reload_until(r, s, term, wake, path) { s.paper == 0xde010203 }
    assert(!s.config_error && !s.notices.enabled && s.copy_on_select && s.grid.cell.width == 11 && s.lines_per_tick == 9);
    assert(s.terminal.cursor_shape == cursor_beam && s.typing_animation == typing_off && s.cursor_animation == cursor_neovide &&
           s.cursor_animation_strength == cursor_strong && s.terminal.history == before_history);
    st_pty_row(term, -1, saved[0]);
    assert(saved[0].fg == 0xa1b2c3 && saved[1].fg == 0xb10b20 && saved[2].fg == 0xc01032 && saved[3].fg == 0x123456);
    st_pty_row(term, s.grid.rows-1, saved[0]);
    assert(saved[0].fg == 0xa1b2c3 && saved[1].fg == 0xb10b20 && saved[2].fg == 0xc01032 && saved[3].fg == 0x123456);
    cursor_chunk(term, "\x1b[0 q\x1b7\x1b[6 q\x1b8");
    refresh(s, term, clock_ns(), false);
    assert(s.terminal.cursor_shape == cursor_block);
    cursor_chunk(term, "\x1b]9;disabled\x07");
    var notice = Notice { .. };
    assert(st_pty_take_notice(term, notice) == 0);
    let themed = font_frame(s, clock_ns());
    assert(sample(themed, 0, 0) == 0xde010203 && sample(themed, 0, 0) != sample(base, 0, 0));
    assert(write_file_atomic(nested, "[colors.primary]\nbackground = '#020407'\n"));
    reload_until(r, s, term, wake, path) { s.paper == 0xde020407 }
    assert(s.grid.cell.width == 11 && s.terminal.history == before_history);
    assert(write_file_atomic(main, "scrolling.history = 0\nwindow.opacity = 64\nfont.path = 'nonexistent.ttf'\n"));
    reload_until(r, s, term, wake, path) { s.config_error && s.config_report.line == 3 }
    assert(s.paper == 0xde020407 && s.terminal.history == before_history && r.active.font.size == 12.0);
    let larger = "font.size = 15.5\nfont.normal = { family = 'Liberation Mono', style = 'Regular' }\nwindow.padding = {x = 4, y = 2}\nwindow.cursor_shape = 'underline'\nscrolling.history = 30\n";
    let font_override = "font.size = 15.5\nfont.normal = { family = 'Liberation Mono', style = 'Bold' }\nwindow.padding = {x = 4, y = 2}\nwindow.cursor_shape = 'underline'\nscrolling.history = 30\n";
    cursor_chunk(term, "\x1b[?2026h\x1b[1;1H Z");
    assert(write_file_atomic(main, "general.import = ['theme.toml']\nwindow.opacity = 17\n"));
    r.next = clock_ns();
    reload_until(r, s, term, wake, path) { r.phase == ReloadPhase.Ready }
    assert(st_pty_sync_deadline(term) > clock_ns() && s.paper == 0xde020407);
    cursor_chunk(term, "\x1b[?2026l");
    reload_until(r, s, term, wake, path) { s.paper == 0x11020407 }
    assert(write_file_atomic(main, larger));
    reload_until(r, s, term, wake, path) { r.active.font.size == 15.5 && r.phase == ReloadPhase.Idle }
    assert(!s.config_error && s.grid.cell.width == 13 && s.base_cell_width == 13 && s.padding == Padding { x: 4, y: 2 });
    assert(s.paper == default_paper && s.notices.enabled && !s.copy_on_select && s.terminal.cursor_shape == cursor_underline);
    let restored = font_frame(s, clock_ns());
    assert(sample(restored, 0, 0) == sample(base, 0, 0));
    cursor_chunk(term, "\x1b]9;enabled\x07");
    assert(st_pty_take_notice(term, notice) == 1 && config_cstr(notice.body) == "enabled");
    st_pty_row(term, s.grid.rows-1, saved[0]);
    for i in 4 { assert(saved[i].fg == baseline[i].fg); }
    cursor_chunk(term, "\x1b[0m\x1b[1;1HRESET");
    refresh(s, term, clock_ns(), false);
    assert(s.cells[0].fg == baseline[0].fg);
    let at = (s.grid.rows-1)*s.grid.cols;
    assert(s.cells[at].glyph == 'A');
    let resized_ink = font_signature(restored, s.grid, s.grid.rows-1, 0, 1, sample(restored, 0, 0));
    assert(write_file_atomic(main, font_override));
    reload_until(r, s, term, wake, path) { config_cstr(r.active.font.faces[0].style) == "Bold" && r.phase == ReloadPhase.Idle }
    let bold = font_frame(s, clock_ns());
    assert(s.grid.cell.width == 13 && resized_ink != font_signature(bold, s.grid, s.grid.rows-1, 0, 1, sample(bold, 0, 0)));
    assert(zoom_input(s, term, 0, clock_ns(), zoom) == 1 && s.grid.cell.width == 14);
    let zero = Input { key: Key { ch: '0', mods: ctrl, .. }, physical: 1, .. };
    assert(zoom_input(s, term, 0, clock_ns(), zero) == 1 && s.grid.cell.width == 13);
    assert(write_file_atomic(nested, "[broken\n"));
    sleep_ms(2*config_poll_ms);
    config_tick(r, s, term, clock_ns(), path);
    reload_until(r, s, term, wake, path) { r.phase == ReloadPhase.Idle }
    assert(!s.config_error);
    assert(write_file_atomic(main, "scrolling.history = 0\n"));
    reload_until(r, s, term, wake, path) { r.active.history == 0 && r.phase == ReloadPhase.Idle }
    assert(s.terminal.history == 0 && s.base_cell_width == 10 && s.grid.cell.width == 10);
    print("Reload: atomic saves, import repair/replacement, font rejection/activation, colors, history, cursor, zoom and DEC 2026 verified");
}

fn config_font(config: const Config&, path: const u8[:]) -> RenderFont {
    var file: u8[>..] = [];
    let strict_path = config.font_path[0] != 0;
    if strict_path {
        if config.font_path[0] != '/' {
            var end = path.len;
            while end > 0 && path[end-1] != '/' { end -= 1; }
            file.append(path[..end]);
        }
        for i in config.font_path.len {
            let byte = config.font_path[i];
            if byte == 0 { break; }
            file.push(byte);
        }
    } else if config.font.faces[0].family[0] == 0 {
        env("STRIKER_FONT", file);
    }
    file.push(0);
    let width = font_cell_width(config.font.size);
    return RenderFont { settings: config.font, base_width: width, strict_path: flag(strict_path), path: copy(file) };
}

fn font_needs_check(font: const RenderFont&) -> bool {
    if font.strict_path != 0 { return true; }
    for i in font_styles { if font.settings.faces[i].family[0] != 0 { return true; } }
    return false;
}

// Recognize conventional shell entry points by argv, never by inspecting the
// running process. Unknown names/options and command/script forms are programs.
fn shell_name(path: const u8[:]) -> const u8[:] {
    var start = 0;
    for i in path.len { if path[i] == '/' { start = i+1; } }
    if start < path.len && path[start] == '-' { start += 1; }
    return path[start..];
}

fn known_shell(name: const u8[:]) -> bool {
    return name == "sh" || name == "bash" || name == "dash" || name == "ash" || name == "zsh" ||
           name == "fish" || name == "ksh" || name == "ksh93" || name == "mksh" ||
           name == "csh" || name == "tcsh" || name == "yash" || name == "nu";
}

fn shell_option(name: const u8[:], arg: const u8[:]) -> bool {
    return arg == "-i" || arg == "-l" || arg == "-il" || arg == "-li" || arg == "--interactive" ||
           arg == "--login" || arg == "--" ||
           (name == "fish" && (arg == "-N" || arg == "--no-config" || arg == "-P" || arg == "--private")) ||
           (name == "bash" && (arg == "--noprofile" || arg == "--norc")) ||
           ((name == "zsh" || name == "csh" || name == "tcsh") && arg == "-f");
}

fn usage() {
    const if developer_build {
        write_stderr("usage: striker [--version] [--config-file PATH] [--demo | -e PROGRAM [ARG ...]]\n");
    } else {
        write_stderr("usage: striker [--version] [--config-file PATH] [-e PROGRAM [ARG ...]]\n");
    }
    exit(2);
}

fn exit_before_render(fonts: u64, status: i32) {
    st_fonts_discard(fonts);
    exit(status);
}

fn run_striker() {
    let args = args();
    if args.len == 2 && args[1] == "--version" { print(striker_version); return; }
    const if developer_build {
        if args.len == 2 && args[1] == "--fixture" { fixture(false); return; }
        if args.len == 2 && args[1] == "--config-fixture" { fixture(true); return; }
        if args.len == 2 && args[1] == "--typing-fixture" { typing_fixture(); return; }
        if args.len == 2 && args[1] == "--scroll-fixture" { scroll_fixture(); return; }
        if args.len == 2 && args[1] == "--mouse-fixture" { mouse_fixture(); return; }
        if args.len == 2 && args[1] == "--test-mouse" {
            test_mouse(Size { width: 143, height: 107 }, default_padding, 11, 13);
            test_mouse(Size { width: 151, height: 103 }, Padding { x: 12, y: 6 }, 15, 11);
            test_mouse(Size { width: 127, height: 91 }, Padding { x: 0, y: 0 }, 3, 5);
            return;
        }
        if args.len == 2 && args[1] == "--cursor-fixture" { cursor_fixture(); return; }
        if args.len == 2 && args[1] == "--test-cursor" {
            cursor_test();
            for strength in [cursor_weak, cursor_medium, cursor_strong] { cursor_motion_test(strength); }
            print("Cursor motion: preset timing, instant target, eased retarget, jump, visibility, scroll, zoom and sync verified");
            return;
        }
        if args.len == 2 && args[1] == "--test-search" { search_test(); search_browse_test(); return; }
        if args.len == 2 && args[1] == "--test-zoom" { zoom_test(); return; }
        if args.len == 2 && args[1] == "--test-flow" { flow_test(); return; }
        if args.len == 2 && args[1] == "--test-scroll" {
            var session = Session { scroll_trace: scroll_trace_enabled(), .. };
            scroll_test(session);
            return;
        }
        if args.len == 2 && args[1] == "--test-shell-utf8" { shell_utf8_test(); return; }
        if args.len == 2 && args[1] == "--test-history-layout" { history_layout_test(); return; }
        if args.len == 2 && args[1] == "--test-jobs-layout" { jobs_layout_test(); return; }
    }
    var config_path: u8[>..] = [];
    var mode_arg: const u8[:] = "";
    var command_at = 0;
    let is_replacement = args.len > 1 && args[1] == "--park-replacement";
    var replacement = if is_replacement { st_jobs_spawn_channel() } else { -1 as i32 };
    if is_replacement && replacement < 0 { usage(); }
    var i = if is_replacement { 2 } else { 1 };
    while i < args.len {
        let arg = args[i];
        if arg == "--config-file" && config_path.len == 0 && i+1 < args.len && args[i+1].len > 0 {
            config_path.append(args[i+1]);
            i += 2;
        } else if mode_arg.len == 0 && arg == "-e" && i+1 < args.len && args[i+1].len > 0 {
            command_at = i+1;
            break; // Every subsequent arg belongs to the child verbatim.
        } else if developer_build && mode_arg.len == 0 && (arg == "--demo" || arg == "--test" || arg == "--test-gpu" ||
                    arg == "--test-wayland" || arg == "--test-config-gpu" || arg == "--test-config-scroll" ||
                    arg == "--test-config-history" || arg == "--test-config-fonts" || arg == "--test-config-reload" || arg == "--test-notifications") {
            mode_arg = arg;
            i += 1;
        } else { usage(); }
    }
    if is_replacement && (command_at != 0 || mode_arg.len != 0) { usage(); }
    let headless = developer_build && mode_arg == "--test";
    let config_gpu = developer_build && mode_arg == "--test-config-gpu";
    let offscreen = developer_build && (mode_arg == "--test-gpu" || config_gpu);
    let smoke = developer_build && mode_arg == "--test-wayland";
    let use_fixture = developer_build && (headless || offscreen || smoke || mode_arg == "--demo");
    var packed: u8[>..] = [];
    var interactive_shell = false;
    if developer_build && use_fixture { packed.append(if config_gpu { "/proc/self/exe\0--config-fixture\0" } else { "/proc/self/exe\0--fixture\0" }); }
    else if command_at != 0 {
        let name = shell_name(args[command_at]);
        interactive_shell = known_shell(name);
        for j in command_at..args.len {
            if j > command_at && (!shell_option(name, args[j]) || (args[j] == "--" && j+1 < args.len)) {
                interactive_shell = false;
            }
            packed.append(args[j]);
            packed.push(0);
        }
    } else {
        var shell: u8[>..] = [];
        if !env("SHELL", shell) || shell.len == 0 { shell = "/bin/sh"; }
        interactive_shell = known_shell(shell_name(shell));
        packed.append(shell);
        packed.push(0);
    }
    var config = default_config();
    if developer_build && offscreen && !config_gpu {
        config.cursor_shape = cursor_underline;
        config.cursor_animation = 0;
    }
    let explicit = config_path.len != 0;
    if config_gpu || (!headless && !offscreen && !smoke) {
        if !explicit { default_config_path(config_path); }
        if config_path.len > 0 {
            config_path.push(0);
            var report = ConfigReport { .. };
            if st_config_load(config_path[0], flag(explicit), config, 0, report) != 1 { exit(2); }
        }
    } else if explicit { usage(); } // Keep the original fixtures independent of user config.
    if developer_build && mode_arg == "--test-notifications" {
        if command_at != 0 { usage(); }
        exercise_notices(config.notifications != 0);
        return;
    }
    let scroll_trace = developer_build && scroll_trace_enabled();
    var session = Session { fixture: use_fixture, padding: config.padding, scroll_trace: scroll_trace, lines_per_tick: config.lines_per_tick,
                            paper: config_paper(config), typing_animation: config.typing_animation,
                             cursor_animation: config.cursor_animation, cursor_animation_strength: config.cursor_animation_strength,
                            shell: interactive_shell, copy_on_select: config.copy_on_select != 0, .. };
    if developer_build && mode_arg == "--test-config-scroll" { scroll_test(session); return; }
    if developer_build && mode_arg == "--test-config-history" { history_limit_test(config.history); return; }
    let font = config_font(config, config_path);
    let prepared_fonts = if font_needs_check(font) {
        let fonts = prepare_render_fonts(font);
        if fonts == 0 { exit(2); }
        fonts
    } else { 0 as u64 };
    if developer_build && mode_arg == "--test-config-fonts" { exercise_fonts(config, font, prepared_fonts); return; }
    if developer_build && mode_arg == "--test-config-reload" {
        st_fonts_discard(prepared_fonts);
        reload_fixture(config_path);
        return;
    }
    session.base_cell_width = font.base_width;
    var inherited: u8[>..] = [];
    // libwayland consumes/unsets WAYLAND_SOCKET on connect. Check first.
    session.jobs.available = !use_fixture && !env("WAYLAND_SOCKET", inherited) && st_jobs_available() == 1;
    var size = start_size(config.padding, session.base_cell_width);
    var view = if headless || offscreen { 0 as u64 } else {
        st_view_open(flag(use_fixture), size, guard_w+2*guard_margin, guard_h+2*guard_margin, flag(scroll_trace), config.decorations)
    };
    if !headless && !offscreen && view == 0 { exit_before_render(prepared_fonts, 1); }
    var revision = 0 as i32;
    if view != 0 {
        loop {
            revision = st_view_size(view, size);
            let state = st_view_ready(view);
            if state < 0 { st_view_close(view); exit_before_render(prepared_fonts, 1); }
            var input = Input { .. };
            while st_view_input(view, input) == 1 {
                if input.kind == input_close { st_view_close(view); exit_before_render(prepared_fonts, flag(smoke)); }
            }
            if revision != 0 { break; }
            if st_wait(view, -1, 0, -1, -1, -1) != 1 { st_view_close(view); exit_before_render(prepared_fonts, 1); }
        }
    }
    let grid = grid_for(size, session.base_cell_width, config.padding);
    // Default an unconfigured child to UTF-8; don't override a user's locale.
    var locale: u8[>..] = [];
    let utf8_default = !(env("LC_ALL", locale) && locale.len > 0) &&
                       !(env("LC_CTYPE", locale) && locale.len > 0) &&
                       !(env("LANG", locale) && locale.len > 0);
    // The basename comes from argv[0], not from the trailing packed arguments.
    var end = 0;
    while packed[end] != 0 { end += 1; }
    let entry = shell_name(packed[..end]);
    let adapter = if !interactive_shell { 0 } else if entry == "bash" { 1 } else if entry == "fish" { 2 } else { 0 };
    let term = st_pty_open_history(packed[0], packed.len as i32, grid, flag(utf8_default), adapter as i32, config.theme, config.cursor_shape);
    if term == 0 { if view != 0 { st_view_close(view); } exit_before_render(prepared_fonts, 1); }
    if st_pty_set_history_limit(term, config.history) != 1 { st_pty_close(term); if view != 0 { st_view_close(view); } exit_before_render(prepared_fonts, 1); }
    let wake = st_signal_open();
    if wake < 0 { st_pty_close(term); if view != 0 { st_view_close(view); } exit_before_render(prepared_fonts, 1); }
    qlimit<Job>(1);
    qlimit<Done>(1);
    const if developer_build {
        qlimit<Stalling>(1);
        if headless || offscreen { qlimit<Pixels>(1); }
    }
    let mode = if headless { 1 as i32 } else if offscreen { 2 as i32 } else { 0 as i32 };
    session.render_starting = mode == 0;
    if session.render_starting { qlimit<RenderReady>(1); }
    let worker = thread_spawn(render, mode, wake, copy(font), prepared_fonts);
    session.grid = grid;
    session.revision = revision;
    if !use_fixture && config.notifications != 0 { enable_notices(session.notices, term); }
    refresh(session, term, clock_ns(), true);
    var status = 0 as i32;
    var reload = Reload { .. };
    if developer_build && (headless || offscreen) { exercise(session, term, wake, offscreen, config_gpu); }
    else {
        let park_config: const u8[:] = if explicit { config_path } else { "\0" };
        start_config_reload(reload, config_path, flag(explicit), wake, config);
        status = display_loop(session, term, view, wake, smoke, replacement, park_config, reload, config_path);
        st_close_fd(replacement);
        replacement = -1;
        while status == loop_parked {
            // Invalidate all view slots. An in-flight old draw is discarded by
            // revision before another job can run on this serial render lane.
            for i in slots { session.slot_revision[i] = 0; }
            session.reset_targets = true;
            session.revision = 0;
            session.prompt = 0;
            for i in slots { if !session.outstanding || i != session.draw_slot { session.busy[i] = false; } }
            status = parked_loop(session, term, view, wake, reload, config_path);
            if status == loop_reattached {
                status = display_loop(session, term, view, wake, smoke, replacement, park_config, reload, config_path);
            }
        }
    }
    st_close_fd(session.jobs.channel);
    st_close_fd(session.jobs.peer);
    st_jobs_unpublish(session.jobs.lease);
    st_pty_close(term);
    stop_job_lookup(session.jobs);
    if view != 0 { st_view_close(view); }
    stop_config_reload(reload);
    stop_renderer(session, worker, wake);
    stop_notices(session.notices);
    if status < 0 { write_stderr("Striker: Wayland/PTY loop failed\n"); exit(1); }
    if status > 0 { exit(status); }
}
