function __striker_history
    status is-interactive; or return
    if status is-interactive-read; or status is-breakpoint; or commandline --paging-mode; or commandline --search-mode
        return
    end
    # Fish would otherwise donate the tty to the binding's own subprocesses.
    set -l jobs none
    if status is-full-job-control
        set jobs full
    else if status is-interactive-job-control
        set jobs interactive
    end
    status job-control none
    set -l ticket (command $__striker_history_helper arm 2>/dev/null)
    if test -z "$ticket"; or not builtin printf 'A%s' "$ticket" 2>/dev/null >&$STRIKER_HISTORY_FD
        status job-control $jobs
        return
    end
    if set -q fish_private_mode; or begin
            set -q fish_history; and not string match -qr '^[a-zA-Z0-9_]+$' -- "$fish_history"
        end
        command $__striker_history_helper disabled "$ticket" 2>/dev/null
        status job-control $jobs
        return
    end
    set -l insertion (builtin history search --max 256 --null 2>/dev/null | \
        command $__striker_history_helper select "$ticket" 2>/dev/null | string split0)
    status job-control $jobs
    if set -q insertion[1]
        commandline --insert -- "$insertion[1]"
        commandline -f repaint
    end
end

if status is-interactive; and set -q STRIKER_HISTORY_FD STRIKER_HISTORY_PID STRIKER_HISTORY_HELPER; and test "$fish_pid" = "$STRIKER_HISTORY_PID"
    set -g __striker_history_helper "$STRIKER_HISTORY_HELPER"
    if test -x "$__striker_history_helper"; and builtin printf R 2>/dev/null >&$STRIKER_HISTORY_FD
        for mode in default insert
            bind -M $mode ctrl-shift-h __striker_history
        end
    end
    set -eg STRIKER_HISTORY_HELPER
end
