// Only the modal owns command text. Nothing is collected outside a request.
const history_bytes = 64*1024;
const history_wait = 1_500_000_000;
const history_lifetime = 90_000_000_000;
enum HistoryPhase { Closed, Loading, Ready, Empty, Disabled, Unavailable }
struct HistoryRow { lo: i64, hi: i64 }
const history_items = 256;
const history_entry = 4096;
const history_query = 96;
struct PickerPosition { picked: i32, first: i32 }

fn picker_reveal(p: PickerPosition&, count: i32, rows: i32) {
    p.picked = clamp(p.picked, 0, max(0, count-1));
    p.first = clamp(p.first, max(0, p.picked-rows+1), min(p.picked, max(0, count-rows)));
}

fn picker_move(p: PickerPosition&, count: i32, rows: i32, delta: i32) {
    p.picked += delta;
    picker_reveal(p, count, rows);
}

fn picker_scroll(p: PickerPosition&, count: i32, rows: i32, delta: i32) {
    p.first = clamp(p.first+delta, 0, max(0, count-rows));
    p.picked = clamp(p.picked, p.first, max(p.first, min(p.first+rows, count)-1));
}

struct History {
    phase: HistoryPhase, deadline: i64, query: u8[..history_query],
    rows: HistoryRow[..history_items], matches: i32[..history_items], position: PickerPosition,
    data: u8[>..],
}

extern "./striker_native" {
    fn st_pty_history_begin(term: u64) -> i32;
    fn st_pty_history_fd(term: u64) -> i32;
    fn st_pty_history_read(term: u64, out: u8&) -> i32;
    fn st_pty_history_context(term: u64) -> i32;
    fn st_pty_history_finish(term: u64, data: const u8&, len: i32) -> i32;
    fn st_view_focused(view: u64) -> i32;
    fn st_history_width(cp: u32) -> i32;
}

fn history_contains(row: const u8[:], query: const u8[:]) -> bool {
    if query.len == 0 { return true; }
    for i in max(0, row.len-query.len+1) {
        var j = 0;
        while j < query.len {
            let a = row[i+j];
            let b = query[j];
            let x = if a >= 'A' && a <= 'Z' { a+32 } else { a };
            let y = if b >= 'A' && b <= 'Z' { b+32 } else { b };
            if x != y { break; }
            j += 1;
        }
        if j == query.len { return true; }
    }
    return false;
}

fn history_filter(h: History&) {
    h.matches.clear();
    for i in h.rows.len {
        let row = h.rows[i];
        if history_contains(h.data[row.lo..row.hi], h.query) { h.matches.push(i as i32); }
    }
    h.position = PickerPosition { .. };
}

fn history_reveal(h: History&, rows: i32) {
    picker_reveal(h.position, h.matches.len as i32, rows);
}

fn history_move(h: History&, delta: i32, rows: i32) {
    picker_move(h.position, h.matches.len as i32, rows, delta);
}

fn history_next(text: const u8[:], i: i64&) -> u32 {
    let b = text[i];
    let bytes = if b < 0x80 { 1 } else if b < 0xe0 { 2 } else if b < 0xf0 { 3 } else { 4 };
    var cp = if bytes == 1 { b as u32 } else { (b & (0x7f >> bytes)) as u32 };
    for j in 1..bytes { cp = (cp << 6) | (text[i+j] & 63); }
    i += bytes;
    return cp;
}

fn history_columns(text: const u8[:], limit: i32) -> i32 {
    var i = 0;
    var cols = 0 as i32;
    while i < text.len && cols <= limit { cols += st_history_width(history_next(text, i)); }
    return cols;
}
