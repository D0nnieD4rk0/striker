#!/bin/sh
set -eu
LC_ALL=C
export LC_ALL

app=local.striker.milestone
lib=lib/striker
doc=share/doc/striker
desktop=share/applications/$app.desktop
icon=share/icons/hicolor/scalable/apps/$app.svg
manifest=$lib/.install-manifest
link=../$lib/striker
programs='striker libstriker_native.so striker-history-fish'
bash_files='history-bash.rc striker-history-bash.so'
data="history.fish $bash_files"
icon_source=assets/striker.svg
config_source=examples/striker.toml
legal_files='LICENSE COPYING.LESSER THIRD_PARTY_NOTICES'
legal_source=.
bash_license_source=src/bash/LICENSE
payload=.
asset=striker-linux-x86_64.tar.zst
url=https://github.com/D0nnieD4rk0/striker/releases/latest/download/$asset

fail() { printf '%s\n' "$*" >&2; exit 1; }

install_root() {
    if [ "${PREFIX+x}" != x ]; then
        case ${HOME-} in /*) ;; *) fail 'HOME must be absolute';; esac
        [ "$(realpath -m -- "$HOME")" != / ] || fail 'HOME must not resolve to /'
        PREFIX=${HOME%/}/.local
    fi
    case $PREFIX in /*) ;; *) fail 'PREFIX must be absolute';; esac
    case $PREFIX in *=*|*[![:print:]]*) fail 'PREFIX must be printable ASCII without =';; esac
    prefix=$(realpath -ms -- "$PREFIX")
    target=${DESTDIR-}${prefix%/}
    target=${target:-/}
    root=$(realpath -m -- "$target")
    if [ -n "${DESTDIR-}" ]; then
        stage=$(realpath -m -- "$DESTDIR")
        case $root/ in "${stage%/}/"*) ;; *) fail 'Installation path escapes DESTDIR';; esac
    fi
    root=${root%/}
    receipt=$root/$manifest
}

entries() {
    for member in $programs; do "$1" "$lib/$member" 755 "$payload/$member"; done
    for member in $data; do "$1" "$lib/$member" 644 "$payload/$member"; done
    "$1" "$icon" 644 "$icon_source"
    for member in $legal_files; do "$1" "$doc/$member" 644 "$legal_source/$member"; done
    "$1" "$doc/LICENSE.bash" 644 "$bash_license_source"
    "$1" "$doc/striker.toml" 644 "$config_source"
    "$1" "$desktop" desktop
    "$1" bin/striker link
}

plain_directory() {
    [ ! -L "$1" ] && { [ ! -e "$1" ] || [ -d "$1" ]; } || fail "Not a plain directory: $1"
}

directories() {
    for dir in bin lib "$lib" share share/applications share/icons share/icons/hicolor \
        share/icons/hicolor/scalable share/icons/hicolor/scalable/apps share/doc "$doc"; do
        "$1" "$root/$dir"
    done
}

available() {
    [ ! -e "$root/$1" ] && [ ! -L "$root/$1" ] || fail "Refusing to overwrite: $root/$1"
}

preflight() {
    plain_directory "$target"
    directories plain_directory
    entries available
    available "$manifest"
}

preview() { printf '%s\n' "$root/$1"; }

confirm() {
    head -n 1 | tr -c 'yYeEsS\n' '?' | {
        IFS= read -r reply || return 1
        case $reply in ''|[yY]|[yY][eE][sS]) return 0;; esac
        return 1
    }
}

download() {
    status=$(curl -q --fail --silent --show-error --location --max-redirs 5 \
        --proto '=https' --proto-redir '=https' --output "$work/$1" \
        --write-out '%{http_code}' -- "$url$2") || fail "Download failed: $1"
    [ "$status" = 200 ] || fail "Unexpected HTTP status $status: $1"
}

fetch_payload() {
    work=$(mktemp -d -- "${TMPDIR:-/tmp}/striker-install.XXXXXXXX")
    trap 'rm -rf -- "$work"' EXIT
    trap 'exit 129' HUP
    trap 'exit 130' INT
    trap 'exit 143' TERM
    download "$asset" ''
    download "$asset.sha256" .sha256
    expected=$(awk -v asset="$asset" '
        NR == 1 {
            digest = substr($0, 1, 64)
            suffix = substr($0, 65)
            if (length(digest) != 64 || digest ~ /[^0-9a-fA-F]/ ||
                (suffix != "" && suffix != "  " asset && suffix != " *" asset)) exit 1
        }
        END { if (NR != 1) exit 1; print tolower(digest) }
    ' "$work/$asset.sha256") || fail 'Invalid SHA-256 checksum file'
    sum=$(sha256sum < "$work/$asset")
    [ "${sum%% *}" = "$expected" ] || fail 'Archive SHA-256 checksum mismatch'

    unset TAR_OPTIONS
    zstd -dc -- "$work/$asset" > "$work/payload.tar"
    names="$programs $data striker.svg $legal_files LICENSE.bash striker.toml"
    tar --list --verbose --absolute-names --numeric-owner --quoting-style=c \
        --file "$work/payload.tar" > "$work/members"
    awk -v names="$names" '
        BEGIN {
            count = split(names, files, " ")
            for (i = 1; i <= count; i++) wanted["\"" files[i] "\""] = 1
        }
        NF != 6 || $1 !~ /^-/ || !($6 in wanted) || seen[$6]++ { exit 1 }
        END { if (NR != count) exit 1 }
    ' "$work/members" || fail 'Archive must contain exactly the expected flat regular files'
    payload=$work/payload
    icon_source=$payload/striker.svg
    config_source=$payload/striker.toml
    legal_source=$payload
    bash_license_source=$payload/LICENSE.bash
    mkdir -- "$payload"
    tar --extract --no-same-owner --no-same-permissions --file "$work/payload.tar" \
        --directory "$payload" -- $names
}

verify_input() {
    [ "$#" -eq 3 ] || return 0
    [ ! -L "$3" ] && [ -f "$3" ] && [ -r "$3" ] || fail "Not a readable regular file: $3"
}

put() {
    case $2 in
        link) ln -sT -- "$link" "$root/$1"; sum=link;;
        *)
            if [ "$2" = desktop ]; then
                exec_path=$(printf '%s' "${prefix%/}/bin/striker" | sed 's/\\/\\\\\\\\/g; s/["`$]/\\\\&/g; s/%/%%/g')
                (set -C; umask 077; printf '%s\n' '[Desktop Entry]' 'Type=Application' 'Name=Striker' "Exec=\"$exec_path\"" \
                    "Icon=$app" 'Terminal=false' 'Categories=System;TerminalEmulator;' > "$root/$1")
                mode=644
            else
                (set -C; umask 077; cat -- "$3" > "$root/$1")
                mode=$2
            fi
            chmod "$mode" "$root/$1"
            sum=$(sha256sum < "$root/$1");;
    esac
    printf '%s %s\n' "${sum%% *}" "$1" >> "$receipt"
}

install_files() {
    entries verify_input
    preflight
    directories mkdir_directory
    (set -C; umask 022; : > "$receipt")
    entries put
}

mkdir_directory() { mkdir -p -- "$1"; }

remove_owned() {
    expected=$(awk -v file="$1" '$2 == file { print $1; exit }' "$receipt")
    path=$root/$1
    if [ -z "$expected" ] || { [ ! -e "$path" ] && [ ! -L "$path" ]; }; then return; fi
    actual=
    if [ "$2" = link ]; then
        if [ -L "$path" ] && [ "$(readlink -- "$path")" = "$link" ]; then actual=link; fi
    elif [ ! -L "$path" ] && [ -f "$path" ] && [ -r "$path" ]; then
        sum=$(sha256sum < "$path")
        actual=${sum%% *}
    fi
    if [ -n "$actual" ] && [ "$actual" = "$expected" ]; then
        rm -- "$path"
    else
        printf 'Keeping changed file: %s\n' "$path" >&2
        kept=1
    fi
}

uninstall_files() {
    plain_directory "$target"
    directories plain_directory
    [ ! -L "$receipt" ] || fail "Refusing symlink manifest: $receipt"
    [ -f "$receipt" ] || return 0
    kept=0
    entries remove_owned
    [ "$kept" -eq 0 ] || return 1
    rm -- "$receipt"
}

main() {
    if [ "$#" -gt 0 ]; then
        case $0 in install.sh|*/install.sh) ;; *) fail 'Local modes require an install.sh file';; esac
        case $1:$# in
            --source:3)
                payload=$2
                case $3 in with-bash) ;; without-bash) data=history.fish;; *) fail 'Invalid source mode';; esac
                install_root
                install_files;;
            --uninstall:1) install_root; uninstall_files;;
            *) fail 'Invalid install.sh arguments';;
        esac
        return
    fi
    unset PREFIX DESTDIR
    install_root
    entries preview
    preview "$manifest"
    printf '%s' 'install ? [Y/n] '
    confirm 2>/dev/null < /dev/tty || fail 'Installation not confirmed'
    uid=$(id -u)
    [ "$uid" != 0 ] || fail 'Run the installer as an unprivileged user'
    platform=$(uname -sm)
    [ "$platform" = 'Linux x86_64' ] || fail 'This release requires Linux x86_64'
    preflight
    fetch_payload
    install_files
}

main "$@"
