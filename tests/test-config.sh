#!/bin/sh
# Config discovery and scrollback/GLES/Wayland tests with a disposable HOME.
set -eu
ulimit -c 0

# Invoked only by test-wayland.sh, after the isolated compositor is ready.
wayland_check() {
    client=$1 starter=$2 scratch=$3
    cd "$scratch"
    printf '%s\n' '[window' > invalid.toml
    mkdir -p "$XDG_CONFIG_HOME/striker"
    cp invalid.toml "$XDG_CONFIG_HOME/striker/striker.toml"
    rc=0
    "$client" --config-file invalid.toml -e /bin/touch should-not-run || rc=$?
    [ "$rc" -eq 2 ] && [ ! -e should-not-run ] || exit 1
    cp "$starter" 'relative config.toml'
    "$client" --config-file 'relative config.toml' -e sh -eu -c '
        [ "$#" -eq 5 ] && [ "$1" = --config-file ] && [ "$2" = no-file ] &&
        [ "$3" = "two words" ] && [ "$4" = "*" ] && [ -z "$5" ] || exit 12
        printf "%s\n" verified > argv-ok
    ' argv --config-file no-file 'two words' '*' ''
    [ -s argv-ok ]
    printf '%s\n' '#!/bin/sh' 'echo verified > shell-ok' > 'shell with spaces'
    chmod +x 'shell with spaces'
    SHELL='./shell with spaces' "$client" --config-file 'relative config.toml'
    [ -s shell-ok ]
    WAYLAND_DEBUG=client "$client" --demo --config-file 'relative config.toml' >demo.log 2>&1 &
    pid=$!
    trap 'kill "$pid" 2>/dev/null || :; wait "$pid" 2>/dev/null || :' EXIT
    for n in 1 2 3 4 5 6 7 8 9 10 11 12 13 14 15 16 17 18 19 20; do
        if grep -Eq 'wl_surface[@#].*attach\(wl_buffer[@#]' demo.log; then
            echo 'Wayland config: --demo rendered; -e argv and default shell preserved'
            exit 0
        fi
        if ! kill -0 "$pid" 2>/dev/null; then break; fi
        sleep .2
    done
    tail -20 demo.log >&2
    exit 1
}

if [ "$1" = --wayland-check ]; then shift; wayland_check "$@"; fi
scroll_only=0
if [ "$1" = --scroll-only ]; then shift; scroll_only=1; fi
script=$0
client=$1
scratch=$2
starter=$3
runner=${4-}
unset DISPLAY WAYLAND_DISPLAY WAYLAND_SOCKET DBUS_SESSION_BUS_ADDRESS ENV BASH_ENV
unset STRIKER_FONT STRIKER_TEST_FONTLESS XCOMPOSEFILE FONTCONFIG_FILE FONTCONFIG_PATH FONTCONFIG_SYSROOT
export HOME="$scratch/home" TMPDIR="$scratch" XDG_RUNTIME_DIR="$scratch"
export XDG_CONFIG_HOME="$scratch/xdg" XDG_CACHE_HOME="$scratch/cache" XDG_DATA_HOME="$scratch/data" XDG_STATE_HOME="$scratch/state"
export MESA_SHADER_CACHE_DISABLE=true
mkdir -p "$HOME/.config/striker" "$XDG_CONFIG_HOME/striker" "$scratch/preferences" "$scratch/no-fonts"
cd "$scratch"

probe() {
    alpha=$1 ink=$2 effect=$3
    shift 3
    case $effect in
        pop) message='popped and settled' ;;
        fade) message='faded and settled' ;;
        *) message="rose $effect px at bounce peak" ;;
    esac
    if ! timeout 10s "$@" >config.log 2>&1 ||
       ! grep -Fx "Config GLES readback: paper alpha=$alpha, accent distinct from missing glyph=$ink" config.log ||
       ! grep -Fx "GLES readback: echoed X $message" config.log ||
       ! grep -Fx "GLES readback: raw alternate-screen X $message" config.log; then
        cat config.log >&2
        exit 1
    fi
}

reject() {
    message=$1
    shift
    rc=0
    timeout 5s "$@" >config.log 2>&1 || rc=$?
    if [ "$rc" -ne 2 ] || ! grep -F -- "$message" config.log; then
        printf 'Expected exit 2 and diagnostic %s; got exit %s\n' "$message" "$rc" >&2
        cat config.log >&2
        exit 1
    fi
}

if [ "$scroll_only" -eq 1 ]; then
    scroll_probe() {
        lines=$1
        shift
        if ! timeout 10s "$client" --test-config-scroll "$@" >config.log 2>&1 ||
           ! grep -Fx "Scrollback wheel: $lines lines per tick" config.log; then
            cat config.log >&2
            exit 1
        fi
    }
    discovered="$XDG_CONFIG_HOME/striker/striker.toml"
    scroll_probe 3 # Absent config file.
    printf '%s\n' '[scrolling]' > "$discovered"
    scroll_probe 3 # Absent key.
    scroll_probe 3 --config-file "$starter"
    printf '%s\n' '[scrolling]' 'lines_per_tick = 7' > "$discovered"
    scroll_probe 7
    for lines in 1 100; do
        printf '[scrolling]\nlines_per_tick = %s\n' "$lines" > wheel.toml
        scroll_probe "$lines" --config-file wheel.toml
    done
    for value in 0 -1 101 9223372036854775807 true 3.0 '"3"'; do
        printf '[scrolling]\nlines_per_tick = %s\n' "$value" > invalid.toml
        reject 'invalid.toml:2:18: scrolling.lines_per_tick must be an integer from 1 to 100' \
            "$client" --test-config-scroll --config-file invalid.toml
    done
    history_probe() {
        history=$1
        shift
        if ! timeout 10s "$client" --test-config-history "$@" >config.log 2>&1 ||
           ! grep -Fx "Scrollback limit: $history configured; trim, disable, resize and re-enable verified" config.log; then
            cat config.log >&2
            exit 1
        fi
    }
    history_probe 2000
    history_probe 2000 --config-file "$starter"
    for history in 0 1 10000; do
        printf '[scrolling]\nhistory = %s\n' "$history" > history.toml
        history_probe "$history" --config-file history.toml
    done
    for value in -1 10001 9223372036854775807 true 2.0 '"2"'; do
        printf '[scrolling]\nhistory = %s\n' "$value" > invalid.toml
        reject 'invalid.toml:2:11: scrolling.history must be an integer from 0 to 10000' \
            "$client" --test-config-history --config-file invalid.toml
    done
    for value in '"wiggle"' true; do
        printf '[window]\ncursor_animation = %s\n' "$value" > invalid.toml
        reject 'window.cursor_animation must be "off" or "neovide"' "$client" --test-config-scroll --config-file invalid.toml
        printf '[window]\ncursor_animation_strength = %s\n' "$value" > invalid.toml
        reject 'window.cursor_animation_strength must be "weak", "medium", or "strong"' "$client" --test-config-scroll --config-file invalid.toml
        printf '[window]\ncursor_shape = %s\n' "$value" > invalid.toml
        reject 'window.cursor_shape must be "underline", "block", or "beam"' "$client" --test-config-scroll --config-file invalid.toml
    done
    for axis in x y; do
        for value in -1 257 9223372036854775807 true 3.0 '"3"'; do
            printf 'window.padding.%s = %s\n' "$axis" "$value" > invalid.toml
            reject "invalid.toml:1:20: window.padding.$axis must be an integer from 0 to 256" \
                "$client" --test-config-scroll --config-file invalid.toml
        done
    done
    printf '%s\n' 'window.padding = 3' > invalid.toml
    reject 'window.padding must be a table' "$client" --test-config-scroll --config-file invalid.toml
    printf '%s\n' 'window.padding = { z = 3 }' > invalid.toml
    reject 'unknown setting window.padding.z' "$client" --test-config-scroll --config-file invalid.toml
    printf '%s\n' 'scrolling = 3' > invalid.toml
    reject 'scrolling must be a table' "$client" --config-file invalid.toml
    printf '%s\n' '[scrolling]' 'lines_per_tik = 3' > invalid.toml
    reject 'unknown setting scrolling.lines_per_tik' "$client" --config-file invalid.toml
    cp invalid.toml "$discovered"
    reject 'unknown setting scrolling.lines_per_tik' "$client" --test-config-scroll
    printf '%s\n' 'selection = false' > invalid.toml
    reject 'selection must be a table' "$client" --config-file invalid.toml
    printf '%s\n' '[selection]' 'copy_on_select = "true"' > invalid.toml
    reject 'selection.copy_on_select must be a boolean' "$client" --config-file invalid.toml
    printf '%s\n' '[selection]' 'copy_on_selec = true' > invalid.toml
    reject 'unknown setting selection.copy_on_selec' "$client" --config-file invalid.toml
    printf 'general.import = "theme.toml"\n' > invalid.toml
    reject 'general.import must be an array' "$client" --test-config-scroll --config-file invalid.toml
    printf 'general.import = [""]\n' > invalid.toml
    reject 'general.import requires a non-empty file path' "$client" --test-config-scroll --config-file invalid.toml
    printf 'general.import = ["missing-theme.toml"]\n' > invalid.toml
    reject 'missing-theme.toml' "$client" --test-config-scroll --config-file invalid.toml
    printf 'general.import = ["cycle.toml"]\n' > invalid.toml
    ln invalid.toml cycle.toml
    reject 'config import cycle' "$client" --test-config-scroll --config-file invalid.toml
    rm cycle.toml
    printf 'general.import = ["large.toml"]\n' > invalid.toml
    truncate -s 1048577 large.toml
    reject 'large.toml: config exceeds 1 MiB' "$client" --test-config-scroll --config-file invalid.toml
    { printf '#'; head -c 1048575 /dev/zero | tr '\000' ' '; } > large.toml
    { printf 'general.import = ['; for i in $(seq 1 16); do printf '"large.toml",'; done; printf ']\n'; } > invalid.toml
    reject 'config imports exceed 16 MiB total' "$client" --test-config-scroll --config-file invalid.toml
    for i in $(seq 0 31); do printf 'general.import = ["depth%s.toml"]\n' "$((i+1))" > "depth$i.toml"; done
    reject 'config import depth limit' "$client" --test-config-scroll --config-file depth0.toml
    : > empty.toml
    { printf 'general.import = ['; for i in $(seq 1 257); do printf '"empty.toml",'; done; printf ']\n'; } > invalid.toml
    reject 'config import count limit' "$client" --test-config-scroll --config-file invalid.toml
    printf '[colors.primary]\nforeground = "#01234g"\n' > invalid.toml
    reject 'expected a color string' "$client" --test-config-scroll --config-file invalid.toml
    printf '[[colors.indexed_colors]]\nindex = 256\ncolor = "#010203"\n' > invalid.toml
    reject 'requires an integer index from 0 to 255' "$client" --test-config-scroll --config-file invalid.toml
    # The original fixture doesn't read discovered config or accept --config-file.
    timeout 10s "$client" --test-scroll
    reject 'usage:' "$client" --test-scroll --config-file "$starter"
    exit 0
fi

# Restrict lookup to an empty font tree, then explicitly add one usable face.
# fc-match runs with the scratch HOME and XDG values set above.
font=$(fc-match -f '%{file}' 'Noto Sans Mono:charset=004d 0058 00e9:scalable=true')
[ -f "$font" ] || { printf '%s\n' 'No scalable font for the config test' >&2; exit 1; }
cp "$font" 'preferences/chosen font.ttf'
cat > no-fonts.conf <<EOF
<?xml version="1.0"?>
<!DOCTYPE fontconfig SYSTEM "urn:fontconfig:fonts.dtd">
<fontconfig><dir>$scratch/no-fonts</dir><cachedir>$scratch/cache/fontconfig</cachedir></fontconfig>
EOF
export FONTCONFIG_FILE="$scratch/no-fonts.conf"

probe 128 0 3 "$client" --test-config-gpu # Absent implicit config.
grep -Fx 'Config cursor: shape=2, animation=1, strength=2' config.log
grep -Fx 'Config padding: x=8, y=8, surface=656x376' config.log
probe 128 0 3 "$client" --test-config-gpu --config-file "$starter"
grep -Fx 'Config cursor: shape=2, animation=1, strength=2' config.log
printf '%s\n' '[window]' 'padding = { x = 12, y = 6 }' > padding.toml
probe 128 0 3 "$client" --test-config-gpu --config-file padding.toml
grep -Fx 'Config padding: x=12, y=6, surface=664x372' config.log
printf '%s\n' '[window.padding]' 'x = 0' 'y = 0' > padding.toml
probe 128 0 3 "$client" --test-config-gpu --config-file padding.toml
grep -Fx 'Config padding: x=0, y=0, surface=640x360' config.log
printf '%s\n' 'window.padding.x = 256' > padding.toml
probe 128 0 3 "$client" --test-config-gpu --config-file padding.toml
grep -Fx 'Config padding: x=256, y=8, surface=1152x376' config.log
cat > "$HOME/.config/striker/striker.toml" <<'EOF'
[window]
opacity = 0
# Omit typing_animation to keep its default (bounce).
EOF
probe 128 0 3 "$client" --test-config-gpu # Absolute XDG chosen even when it has no file.
cat > "$XDG_CONFIG_HOME/striker/striker.toml" <<'EOF'
[window]
opacity = 0xA0 # TOML hexadecimal integer
"typing_animation" = 'off'
EOF
probe 160 0 0 "$client" --test-config-gpu
probe 0 0 3 env -u XDG_CONFIG_HOME "$client" --test-config-gpu
probe 160 0 0 env -u HOME "$client" --test-config-gpu
probe 0 0 3 env XDG_CONFIG_HOME=relative "$client" --test-config-gpu
probe 0 0 3 env XDG_CONFIG_HOME= HOME=home "$client" --test-config-gpu

cat > 'preferences/alternate settings.toml' <<'EOF'
window.opacity = 2_55
window.padding.y = 12
window.typing_animation = "\u006Fff"
window.cursor_animation = 'neovide'
window.cursor_shape = 'underline'
font.path = 'chosen font.ttf'
EOF
# Config path is relative to cwd; font path is relative to that config.
# Without the configured face, the accented glyph renders as the missing box.
probe 255 1 0 env STRIKER_FONT="$scratch/not-a-font" "$client" --config-file 'preferences/alternate settings.toml' --test-config-gpu

grep -Fx 'Config cursor: shape=0, animation=1, strength=2' config.log
grep -Fx 'Config padding: x=8, y=12, surface=656x384' config.log
for strength in weak strong; do
    printf 'window.cursor_animation = "neovide"\nwindow.cursor_animation_strength = "%s"\n' "$strength" > preferences/cursor.toml
    probe 128 0 3 "$client" --config-file preferences/cursor.toml --test-config-gpu
    if [ "$strength" = weak ]; then preset=0; else preset=2; fi
    grep -Fx "Config cursor: shape=2, animation=1, strength=$preset" config.log
done
for mode in pop fade; do
    printf 'window.opacity = 128\nwindow.typing_animation = "%s"\nwindow.cursor_shape = "block"\nwindow.cursor_animation = "off"\nwindow.cursor_animation_strength = "medium"\nfont.path = "chosen font.ttf"\n' "$mode" > preferences/typing.toml
    probe 128 1 "$mode" "$client" --config-file preferences/typing.toml --test-config-gpu
    grep -Fx 'Config cursor: shape=1, animation=0, strength=1' config.log
done

mkdir -p "$HOME/themes/nested"
cat > "$HOME/themes/nested/base.toml" <<'EOF'
[colors.primary]
foreground = '#c0a080'
background = '0x204060'
[colors.bright]
red = '#406080'
[[colors.indexed_colors]]
index = 16
color = '#204080'
EOF
cat > "$HOME/themes/theme.toml" <<'EOF'
general.import = ['nested/base.toml']
window.opacity = 0
[colors.primary]
foreground = '#e0b080'
bright_foreground = '#ffffff'
[colors.cursor]
text = 'CellBackground'
cursor = 'CellForeground'
[colors.normal]
red = '#e0a040'
[colors.selection]
background = '#304050'
[[colors.indexed_colors]]
index = 255
color = '#6080a0'
EOF
cat > preferences/second.toml <<'EOF'
[[colors.indexed_colors]]
index = 1
color = '#908070'
[[colors.indexed_colors]]
index = 255
color = '#102030'
EOF
cat > preferences/colors.toml <<EOF
general.import = ['~/themes/theme.toml', '$scratch/preferences/second.toml']
colors.draw_bold_text_with_bright_colors = true
[colors.primary]
foreground = '#f0c080'
[[colors.indexed_colors]]
index = 255
color = '#000000'
EOF
probe 128 0 3 "$client" --test-config-gpu --config-file preferences/colors.toml
if ! grep -Fx "Theme GLES ARGB: $((0x80102030)) $((0xff908070)) $((0x80203040)) $((0xff000000)) $((0x80102040)) $((0xff204060)) $((0x80786040)) $((0xffe0c060)) $((0x800e2946))" config.log; then
    cat config.log >&2
    exit 1
fi

mkdir -p "$scratch/installed"
for style in Regular Bold Italic 'Bold Italic'; do
    source=$(env -u FONTCONFIG_FILE fc-list -f '%{file}\n' "Liberation Mono:style=$style:scalable=true" | sort | head -n 1)
    [ -f "$source" ] || { echo "Missing Liberation Mono $style for the font fixture" >&2; exit 1; }
    cp "$source" "$scratch/installed/$style.ttf"
done
source=$(env -u FONTCONFIG_FILE fc-match -f '%{file}' 'Noto Sans CJK JP:charset=4e2d:scalable=true')
[ -f "$source" ] || { echo 'Missing a scalable CJK font for the font fixture' >&2; exit 1; }
cp "$source" "$scratch/installed/"
cat > installed.conf <<EOF
<?xml version="1.0"?>
<!DOCTYPE fontconfig SYSTEM "urn:fontconfig:fonts.dtd">
<fontconfig><dir>$scratch/installed</dir><cachedir>$scratch/cache/fontconfig</cachedir></fontconfig>
EOF
font_probe() {
    if ! FONTCONFIG_FILE="$scratch/installed.conf" timeout 10s "$client" --test-config-fonts --config-file "$1" >config.log 2>&1; then
        cat config.log >&2
        exit 1
    fi
    width=${2:-13}
    grep -Fx "Font GLES: styled cells, combining ink, wide fallback, block cursor and Ctrl+0 at ${width}x$((2*width))" config.log >&2
    grep '^Font GLES signatures: ' config.log
}
cat > auto.toml <<'EOF'
[font]
size = 15.5
normal = { family = "Liberation Mono", style = "Regular" }
EOF
auto=$(font_probe auto.toml)
rc=0
WAYLAND_DISPLAY=striker-no-such-display FONTCONFIG_FILE="$scratch/installed.conf" \
    timeout 5s "$client" --config-file auto.toml -e /bin/touch should-not-run >config.log 2>&1 || rc=$?
if [ "$rc" -ne 1 ] || ! grep -F 'cannot initialize its Wayland client' config.log || [ -e should-not-run ]; then
    cat config.log >&2
    exit 1
fi
set -- $auto
[ "$#" -eq 7 ]
regular=$4 bold=$5 italic=$6 bold_italic=$7
[ "$(printf '%s\n' "$regular" "$bold" "$italic" "$bold_italic" | sort -u | wc -l)" -eq 4 ]
cp auto.toml override.toml
cat >> override.toml <<'EOF'
bold = { family = "liberation mono", style = "italic" }
italic = { family = "Liberation Mono", style = "Bold Italic" }
bold_italic = { family = "Liberation Mono", style = "Bold" }
EOF
[ "$(font_probe override.toml)" = "Font GLES signatures: $regular $italic $bold_italic $bold" ]
sed 's/style = "Regular"/style = "Italic"/' auto.toml > normal-italic.toml
[ "$(font_probe normal-italic.toml)" = "Font GLES signatures: $italic $bold $italic $bold_italic" ]
sed 's/normal = .*/path = "installed\/Regular.ttf"/' auto.toml > path.toml
[ "$(font_probe path.toml)" = "$auto" ]
sed 's/size = 15.5/size = 15/' auto.toml > integer.toml
font_probe integer.toml >/dev/null
sed 's/size = 15.5/size = 7.2/' auto.toml > minimum.toml
font_probe minimum.toml 6 >/dev/null
sed 's/size = 15.5/size = 24.0/' auto.toml > maximum.toml
font_probe maximum.toml 20 >/dev/null
mv "$scratch/installed/Bold Italic.ttf" "$scratch/"
[ "$(font_probe auto.toml)" = "Font GLES signatures: $regular $bold $italic $regular" ]
mv "$scratch/Bold Italic.ttf" "$scratch/installed/"
echo 'Font GLES: auto-discovered, explicit and unavailable styles verified against distinct raster signatures'
mkdir -p "$scratch/reload/striker"
XDG_CONFIG_HOME="$scratch/reload" FONTCONFIG_FILE="$scratch/installed.conf" timeout 15s "$client" --test-config-reload

for value in 0 -1 7.19 24.01 inf nan true '"12"'; do
    printf '[font]\nsize = %s\n' "$value" > invalid.toml
    reject 'font.size must be a number from 7.2 to 24 points' "$client" --config-file invalid.toml
done
printf '%s\n' '[font]' 'normal = { family = "Liberation Mono", style = "Regular" }' 'path = "missing.ttf"' > invalid.toml
reject 'font.path and font.normal cannot be used together' "$client" --config-file invalid.toml
printf '%s\n' '[font]' 'normal = "Liberation Mono"' > invalid.toml
reject 'font.normal must be a table' "$client" --config-file invalid.toml
printf '%s\n' '[font]' 'normal = { family = "Liberation Mono" }' > invalid.toml
reject 'font.normal.style must be a non-empty string' "$client" --config-file invalid.toml
printf '%s\n' '[font]' 'italic = { family = "", style = "Italic" }' > invalid.toml
reject 'font.italic.family must be a non-empty string' "$client" --config-file invalid.toml
printf '%s\n' '[font]' 'bold = { family = "Liberation Mono", style = "Bold", file = "font.ttf" }' > invalid.toml
reject 'unknown setting font.bold.file' "$client" --config-file invalid.toml
for face in normal bold italic bold_italic; do
    printf '[font]\n%s = { family = "Striker Nonexistent Face", style = "Regular" }\n' "$face" > invalid.toml
    reject "font.$face: could not load" env FONTCONFIG_FILE="$scratch/installed.conf" "$client" --config-file invalid.toml -e /bin/touch should-not-run
    printf '[font]\n%s = { family = "Liberation Mono", style = "Striker Nonexistent Style" }\n' "$face" > invalid.toml
    reject "font.$face: could not load" env FONTCONFIG_FILE="$scratch/installed.conf" "$client" --config-file invalid.toml -e /bin/touch should-not-run
done
[ ! -e should-not-run ]

printf '%s\n' '[window' > broken.toml
reject 'broken.toml:1:' "$client" --demo --config-file broken.toml
reject 'invalid TOML' "$client" --config-file broken.toml -e /bin/true
cp broken.toml "$XDG_CONFIG_HOME/striker/striker.toml"
reject "$XDG_CONFIG_HOME/striker/striker.toml:1:" "$client" --demo
reject 'missing.toml' "$client" --config-file missing.toml --demo
reject 'regular file' "$client" --config-file preferences --demo
mkfifo fifo.toml
reject 'regular file' "$client" --config-file fifo.toml --demo
for assignment in 'opacity = 256' 'opacity = -1' 'opacity = true' 'opacity = 0.5'; do
    printf '[window]\n%s\n' "$assignment" > invalid.toml
    reject 'window.opacity must be an integer from 0 to 255' "$client" --config-file invalid.toml
done
for value in '"wiggle"' true; do
    printf '[window]\ntyping_animation = %s\n' "$value" > invalid.toml
    reject 'window.typing_animation must be "bounce", "off", "pop", or "fade"' "$client" --config-file invalid.toml
done
for value in '"client"' true; do
    printf '[window]\ndecorations = %s\n' "$value" > invalid.toml
    reject 'window.decorations must be "none" or "auto"' "$client" --config-file invalid.toml
done
printf '[terminal]\nnotifications = "off"\n' > invalid.toml
reject 'terminal.notifications must be a boolean' "$client" --config-file invalid.toml
printf '[font]\npath = ""\n' > invalid.toml
reject 'font.path must be' "$client" --config-file invalid.toml
printf '[font]\npath = "missing.ttf"\n' > invalid.toml
reject 'font.path: could not load' "$client" --config-file invalid.toml --demo
printf '[font]\npath = "fifo.toml"\n' > invalid.toml
reject 'font.path: could not load' "$client" --config-file invalid.toml --demo
printf '[window]\nopaicty = 128\n' > invalid.toml
reject 'unknown setting window.opaicty' "$client" --config-file invalid.toml
reject 'usage:' "$client" --config-file
reject 'usage:' "$client" --config-file "$starter" --config-file "$starter"
reject 'usage:' "$client" --config-file "$starter" -e

# The old fixtures stay at their defaults, even with invalid discovered config.
[ "$(timeout 5s "$client" --version)" = 'Striker development build' ]
timeout 10s "$client" --test
mkdir -p "$scratch/wayland"
sh "$runner" "$client" "$scratch/wayland" \
    '^Wayland config: --demo rendered; -e argv and default shell preserved$' \
    sh "$script" --wayland-check "$client" "$starter" "$scratch/wayland"
