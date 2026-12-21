import os;
import history;

const job_limit = 64;
const job_label_bytes = 192;
const job_exe_bytes = 256;
const job_arg_bytes = 4096;
const wait_ns = 5_000_000_000;
const hint_ns = 4_000_000_000;
const hint_lifetime = 10_000_000_000;
const hint_recent = 16;
const hint_away = 300_000_000_000;
const job_sample_ns = 500_000_000;
const park_label_wait = 300_000_000;
const peer_lifetime = 80_000_000;
const unknown_job = "Terminal session";
const shell_job = "Interactive shell";

enum JobPhase { Attached, Replacement, Parked, Reattaching }
enum JobFeedback { None, Paste, Failed, Unavailable, Resumed, Waiting }
struct JobWire { id: u64, len: i32, bytes: u8[job_label_bytes], reserved: i32 }
struct JobArgv { exe_len: i32, args_len: i32, exe: u8[job_exe_bytes], args: u8[job_arg_bytes] }
struct JobRow { id: u64, label: u8[..job_label_bytes] }
struct JobTarget { master: i32 = -1, session: i32, group: i32 }
struct JobLookup { list: i64, current: i64, target: JobTarget, title: bool, with_args: bool, stop: bool }
struct JobLabel { serial: i64, title: bool, label: u8[..job_label_bytes] }
struct JobRows { serial: i64, available: bool, entries: JobRow[..job_limit] }
struct JobLookupDone { }
struct HintedGroup { group: i32, left: i64 }
struct Jobs {
    phase: JobPhase, feedback: JobFeedback, available: bool,
    lease: u64, channel: i32 = -1, deadline: i64, next_sample: i64,
    position: PickerPosition, count: i32, entries: JobRow[job_limit],
    worker: i64 = -1, busy: bool, list_serial: i64, list_wanted: bool, listing: bool,
    current_serial: i64, current_wanted: bool, current_loading: bool, current: u8[..job_label_bytes],
    title_serial: i64, title_wanted: bool, title_group: i32,
    park_group: i32, park_with_args: bool, park_ticket: i64, park_done: bool, park_label_due: i64, parked_label: u8[..job_label_bytes],
    peer: i32 = -1, peer_due: i64,
    mapping: bool, primary: bool, shell_idle: bool, hint_eligible: bool, hint: bool, group: i32, since: i64, hint_end: i64,
    hinted: HintedGroup[hint_recent], next_hint: i32,
}

extern "./striker_native" {
    fn st_jobs_available() -> i32;
    fn st_jobs_list(list: JobWire&, cap: i32, timeout_ms: i32) -> i32;
    fn st_jobs_snapshot(master: i32, session: i32, group: i32, with_args: i32, out: JobArgv&);
    fn st_jobs_publish() -> u64;
    fn st_jobs_unpublish(lease: u64);
    fn st_jobs_fd(lease: u64) -> i32;
    fn st_jobs_signal(fd: i32) -> i32;
    fn st_jobs_response(fd: i32) -> i32;
    fn st_jobs_request(id: u64) -> i32;
    fn st_jobs_accept(lease: u64) -> i32;
    fn st_jobs_read_request(fd: i32) -> i32;
    fn st_jobs_send_label(fd: i32, label: const u8&, len: i32);
    fn st_jobs_spawn(config: const u8&, term: u64, shell_group: i32) -> i32;
    fn st_jobs_spawn_channel() -> i32;
    fn st_pty_job_target(term: u64, group: i32, session: i32&) -> i32;
}

fn job_timeout(now: i64, at: i64) -> i32 {
    clamp((at-now+999_999)/1_000_000, 0, 5000) as i32
}

fn job_hint(j: Jobs&, group: i32, eligible: bool, now: i64) -> bool {
    let old_hint = j.hint;
    let old_eligible = j.hint_eligible;
    if j.group != group {
        for &seen in j.hinted {
            if seen.group == j.group { seen.left = now; }
            if group != 0 && seen.group == group && now-seen.left >= hint_away { seen.group = 0; }
        }
        j.group = group;
        j.hint_end = 0;
        j.since = now;
    }
    if !eligible || !old_eligible { j.since = now; }
    if !eligible { j.hint_end = 0; }
    if eligible && j.hint_end == 0 && now-j.since >= hint_ns {
        let prior = find_index(j.hinted[..]) { seen => seen.group == group };
        if prior < 0 {
            j.hinted[j.next_hint] = HintedGroup { group: group, .. };
            j.next_hint = (j.next_hint+1)%hint_recent;
            j.hint_end = now+hint_lifetime;
        }
    }
    j.hint_eligible = eligible;
    j.hint = eligible && now < j.hint_end;
    return j.hint != old_hint || eligible != old_eligible;
}

fn label_piece(out: u8[>..]&, text: const u8[:], cap: i64 = job_label_bytes-3) -> bool {
    var clipped = false;
    each_utf8(text) { cp =>
        if !clipped {
            let unsafe = cp < 32 || (cp >= 0x7f && cp <= 0x9f) || cp == 0xad || cp == 0x61c ||
                         (cp >= 0x200b && cp <= 0x200f) || (cp >= 0x2028 && cp <= 0x202e) ||
                         (cp >= 0x2060 && cp <= 0x206f) || cp == 0xfeff || (cp >= 0xe0000 && cp <= 0xe007f);
            let shown = if unsafe { '?' as i64 } else { cp };
            let width = if shown < 0x80 { 1 } else if shown < 0x800 { 2 } else if shown < 0x10000 { 3 } else { 4 };
            if out.len+width <= cap { push_utf8(out, shown); }
            else { clipped = true; }
        }
    }
    return !clipped;
}

fn copy_label(out: u8[..job_label_bytes]&, text: const u8[:]) {
    out.resize(text.len, 0);
    for i in text.len { out[i] = text[i]; }
}

fn job_label(out: u8[..job_label_bytes]&, text: const u8[:]) {
    var clean: u8[>..] = [];
    if !label_piece(clean, text, job_label_bytes) {
        clean.clear();
        label_piece(clean, text);
        clean.append("…");
    }
    copy_label(out, clean);
}

fn sensitive_key(key: const u8[:]) -> bool {
    if key.len > 64 { return false; }
    var folded: u8[64] = [0; 64];
    for i in key.len {
        let c = key[i];
        folded[i] = if c >= 'A' && c <= 'Z' { c+32 } else if c == '_' { '-' } else { c };
    }
    for word in ["password", "passwd", "passphrase", "pass", "pwd", "token", "secret", "api-key", "apikey",
                 "access-key", "private-key", "authorization", "auth", "credential", "cookie", "bearer"] {
        if find(folded[..key.len], word) >= 0 { return true; }
    }
    return false;
}

fn job_arg(out: u8[>..]&, exe: const u8[:], arg: const u8[:], hide: bool&) -> bool {
    if !label_piece(out, " ") { return false; }
    if hide { hide = false; return label_piece(out, "***"); }
    if arg.len == 0 { return label_piece(out, "''"); }
    let eq = find_index(arg) { c => c == '=' };
    if exe == "curl" && (arg == "-u" || arg == "--user" || arg == "-H" || arg == "--header") {
        hide = true;
        return label_piece(out, arg);
    }
    if (exe == "curl" && (starts_with(arg, "-u") || starts_with(arg, "-H"))) ||
       ((exe == "mysql" || exe == "mariadb" || exe == "sshpass") && starts_with(arg, "-p")) {
        hide = arg.len == 2 && exe == "sshpass";
        return label_piece(out, arg[..2]) && label_piece(out, if arg.len == 2 { "" } else { "***" });
    }
    if exe == "curl" && (starts_with(arg, "--user=") || starts_with(arg, "--header=")) {
        return label_piece(out, arg[..eq+1]) && label_piece(out, "***");
    }
    let uri = find(arg, "://");
    let header = find_index(arg) { c => c == ':' };
    if header > 0 && (eq < 0 || header < eq) && sensitive_key(arg[..header]) {
        return label_piece(out, arg[..header]) && label_piece(out, ":***");
    }
    let key = if eq < 0 { arg } else { arg[..eq] };
    if (arg[0] == '-' || (eq >= 0 && uri < 0)) && sensitive_key(key) {
        hide = eq < 0;
        return label_piece(out, key) && label_piece(out, if hide { "" } else { "=***" });
    }
    if uri >= 0 {
        var field = -1;
        for i in uri+3..arg.len {
            if arg[i] == '?' || arg[i] == '#' || arg[i] == '&' { field = i+1; }
            else if field >= 0 && arg[i] == '=' {
                if sensitive_key(arg[field..i]) { return label_piece(out, "***"); }
                field = -1;
            }
        }
        for i in uri+3..arg.len {
            if arg[i] == '/' || arg[i] == '?' || arg[i] == '#' { break; }
            if arg[i] == '@' {
                return label_piece(out, arg[..uri+3]) && label_piece(out, "***") && label_piece(out, arg[i..]);
            }
        }
    }
    return label_piece(out, arg);
}

fn argv_label(out: u8[..job_label_bytes]&, exe: const u8[:], args: const u8[:]) {
    if exe.len == 0 { out.clear(); return; }
    var text: u8[>..] = [];
    var clipped = !label_piece(text, exe);
    var hide = false;
    var start = 0;
    var n = 0;
    let interpreter = exe == "bash" || exe == "sh" || exe == "dash" || exe == "zsh" || exe == "fish" ||
                      exe == "ksh" || exe == "node" || exe == "ruby" || exe == "perl" || starts_with(exe, "python");
    for i in args.len {
        if clipped { break; }
        if args[i] != 0 { continue; }
        if n >= 12 { clipped = true; break; }
        let arg = args[start..i];
        if n > 0 {
            if !job_arg(text, exe, arg, hide) { clipped = true; }
            else if interpreter && (arg == "--command" || arg == "--eval" || arg == "-e" || arg == "-c" ||
                                    arg == "-ic" || arg == "-lc" || arg == "-ilc") { hide = true; }
        }
        start = i+1;
        n += 1;
    }
    if clipped || start < args.len || args.len == job_arg_bytes { text.append("…"); }
    copy_label(out, text);
}

thread_fn lookup_jobs(wake: i32) {
    loop {
        let request = qget<JobLookup>();
        if request.stop { return; }
        if request.current != 0 {
            var raw: JobArgv = default<JobArgv>();
            if request.target.master >= 0 {
                st_jobs_snapshot(request.target.master, request.target.session, request.target.group, flag(request.with_args), raw);
            }
            var result = JobLabel { serial: request.current, title: request.title, .. };
            argv_label(result.label, raw.exe[..raw.exe_len], raw.args[..raw.args_len]);
            for i in raw.args_len { raw.args[i] = 0; }
            assert(qput(result));
            assert(st_signal(wake) == 1);
        }
        if request.list != 0 {
            var wire: JobWire[job_limit] = [default<JobWire>(); job_limit];
            let count = st_jobs_list(wire[0], job_limit, 180);
            var result = JobRows { serial: request.list, available: count >= 0, .. };
            var order: i32[..job_limit] = [];
            for i in max(0, count) { order.push(i); }
            sort(order[..]) { a, b => wire[a].id < wire[b].id }
            result.entries.resize(order.len, default<JobRow>());
            for i in order.len {
                let row = &wire[order[i]];
                result.entries[i].id = row.id;
                job_label(result.entries[i].label, row.bytes[..row.len]);
            }
            assert(qput(result));
            assert(st_signal(wake) == 1);
        }
        assert(qput(JobLookupDone { }));
        assert(st_signal(wake) == 1);
    }
}

fn list_jobs(j: Jobs&) {
    j.list_serial += 1;
    j.list_wanted = true;
    j.listing = true;
}

fn current_job(j: Jobs&, wanted: bool) {
    j.current_serial += 1;
    j.current.clear();
    j.current_wanted = wanted;
    j.current_loading = wanted;
}

fn cancel_jobs_panel(j: Jobs&) {
    j.list_serial += 1;
    j.list_wanted = false;
    j.listing = false;
    current_job(j, false);
    for i in j.count { j.entries[i].label.clear(); }
    j.count = 0;
    j.position = PickerPosition { .. };
}

fn job_target(term: u64, group: i32) -> JobTarget {
    var target = JobTarget { group: group, .. };
    target.master = st_pty_job_target(term, group, target.session);
    return target;
}

fn queue_jobs(j: Jobs&, term: u64, wake: i32) {
    let listing = j.list_wanted && j.phase == JobPhase.Attached;
    let title = j.title_wanted && !j.current_wanted && j.phase == JobPhase.Attached;
    if j.busy || (!listing && !j.current_wanted && !title) { return; }
    if j.worker < 0 {
        qlimit<JobLookup>(1);
        qlimit<JobLabel>(1);
        qlimit<JobRows>(1);
        qlimit<JobLookupDone>(1);
        j.worker = thread_spawn(lookup_jobs, wake);
    }
    let group = if title { j.title_group } else if j.phase == JobPhase.Replacement { j.park_group } else { j.group };
    let target = if title || j.current_wanted { job_target(term, group) } else { JobTarget { .. } };
    let with_args = !title && (if j.phase == JobPhase.Replacement { j.park_with_args } else { j.primary });
    let request = JobLookup { list: if listing { j.list_serial } else { 0 }, title: title, with_args: with_args,
                              current: if title { j.title_serial } else if j.current_wanted { j.current_serial } else { 0 }, target: target, .. };
    if !qput(request) { st_close_fd(target.master); return; }
    j.busy = true;
    if listing { j.list_wanted = false; }
    if title { j.title_wanted = false; }
    j.current_wanted = false;
}

fn stop_job_lookup(j: const Jobs&) {
    if j.worker < 0 { return; }
    if j.busy {
        qget<JobLookupDone>();
        qpoll<JobLabel>();
        qpoll<JobRows>();
    }
    assert(qput(JobLookup { stop: true, .. }));
    assert(thread_wait(j.worker));
}
