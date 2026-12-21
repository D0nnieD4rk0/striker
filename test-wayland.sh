#!/bin/sh
# A virtual monitor only: no live compositor, session bus, user config or input.
set -eu
ulimit -c 0
client=$1
scratch=$2
unset DISPLAY WAYLAND_DISPLAY WAYLAND_SOCKET DBUS_SESSION_BUS_ADDRESS
unset STRIKER_FONT XCOMPOSEFILE FONTCONFIG_FILE FONTCONFIG_PATH FONTCONFIG_SYSROOT ENV BASH_ENV
export DBUS_SYSTEM_BUS_ADDRESS="unix:path=$scratch/no-system-bus"
export HOME="$scratch/home" XDG_RUNTIME_DIR="$scratch" TMPDIR="$scratch"
export XDG_CONFIG_HOME="$scratch/config" XDG_CACHE_HOME="$scratch/cache"
export XDG_DATA_HOME="$scratch/data" XDG_STATE_HOME="$scratch/state"
export GSETTINGS_BACKEND=memory GIO_USE_VFS=local NO_AT_BRIDGE=1 MESA_SHADER_CACHE_DISABLE=true
mkdir -p "$HOME" "$XDG_CONFIG_HOME" "$XDG_CACHE_HOME" "$XDG_DATA_HOME" "$XDG_STATE_HOME"
# No service directories (including system services) in this private bus.
printf '%s\n' '<busconfig><type>session</type><listen>unix:tmpdir='"$scratch"'</listen>' \
  '<policy context="default"><allow send_destination="*"/><allow receive_sender="*"/><allow own="*"/></policy></busconfig>' > "$scratch/dbus.conf"
if [ "$#" -eq 2 ]; then
    set -- "$client" --test-wayland
    expected='^Wayland: .* compositor frame callbacks; PTY echo and released dma-buf reuse verified$'
else
    expected=$3
    shift 3 # Explicit isolated test command and its arguments.
fi
timeout 12s dbus-run-session --config-file="$scratch/dbus.conf" -- \
    mutter --wayland --headless --no-x11 --virtual-monitor 800x600 --wayland-display striker-isolated -- \
    "$@" > "$scratch/wayland.log" 2>&1 || { tail -30 "$scratch/wayland.log"; exit 1; }
# Mutter's status is not necessarily its client's exit status.
if ! grep "$expected" "$scratch/wayland.log"; then
    tail -30 "$scratch/wayland.log"
    exit 1
fi
