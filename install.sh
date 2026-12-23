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
releases=https://github.com/D0nnieD4rk0/striker/releases
url=$releases/latest/download/$asset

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
        case $reply in
            [yY]|[yY][eE][sS]) return 0;;
            '') [ "$1" = install ] && return 0;;
        esac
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
    trap cleanup EXIT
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

public_directories() {
    [ "$(realpath -m -- "$target")" = "$target" ] || fail "Symlink in default install path: $target"
    plain_directory "$target"
    directories plain_directory
}

public_path() {
    found=$(command -v striker) || return 0
    case $found in
        */striker) [ "$(realpath -ms -- "${found%striker}")" = "$root/bin" ] &&
            [ "$(realpath -m -- "${found%striker}")" = "$root/bin" ] && return 0;;
    esac
    fail "Found a foreign or custom Striker on PATH: $found; leaving it unchanged"
}

read_receipt() {
    [ ! -L "$1" ] && [ -f "$1" ] && [ "$(stat -c %a -- "$1")" = 644 ] || return 1
    contents=$({ if cat -- "$1"; then printf '!'; else printf '?'; fi; } | tr -c 'a-zA-Z0-9 ._!/\n-' '?')
    case $contents in *'
!') printf '%s' "$contents";; *) return 1;; esac
}

entry_path() { printf '%s\n' "$1"; }

entry_state() {
    case $2 in
        link)
            [ -L "$1" ] && [ "$(readlink -n -- "$1" && printf .)" = "$link." ] && printf link;;
        *)
            [ ! -L "$1" ] && [ -f "$1" ] && [ "$(stat -c %a -- "$1")" = "$2" ] || return 1
            digest=$(sha256sum < "$1") || return 1
            printf '%s' "${digest%% *}";;
    esac
}

receipt_entry() {
    printf '%s' "${1%!}" | awk -v file="$2" '$2 == file { print $1; exit }'
}

verify_owned() {
    recorded=$(receipt_entry "$old_receipt" "$1")
    mode=$2; [ "$mode" != desktop ] || mode=644
    if [ -z "$recorded" ]; then
        available "$1"
    elif [ "$(entry_state "$root/$1" "$mode")" != "$recorded" ]; then
        fail "Missing or changed Striker file: $root/$1"
    fi
}

managed() {
    public_path
    public_directories
    check_receipt=$(read_receipt "$receipt") || fail "Changed Striker receipt: $receipt"
    [ "$check_receipt" = "$old_receipt" ] || fail "Changed Striker receipt: $receipt"
    entries verify_owned
}

load_receipt() {
    old_receipt=$(read_receipt "$receipt") || fail "Not a plain managed Striker receipt: $receipt"
    printf '%s' "${old_receipt%!}" | awk -v names="$(entries entry_path)" \
        -v rc="$lib/history-bash.rc" -v so="$lib/striker-history-bash.so" '
        BEGIN { n = split(names, files, "\n"); for (i = 1; i <= n; i++) wanted[files[i]] = 1 }
        NF != 2 || $0 != ($1 " " $2) || !($2 in wanted) || seen[$2]++ { exit 1 }
        $2 == "bin/striker" { if ($1 != "link") exit 1; next }
        length($1) != 64 || $1 ~ /[^0-9a-f]/ { exit 1 }
        END {
            if ((rc in seen) != (so in seen)) exit 1
            for (file in wanted) if (!(file in seen) && file != rc && file != so) exit 1
        }
    ' || fail "Incomplete or invalid Striker receipt: $receipt"
}

stable_version() {
    printf '%s\n' "$1" | awk '
        NR != 1 || !/^v?(0|[1-9][0-9]*)\.(0|[1-9][0-9]*)(\.(0|[1-9][0-9]*))?$/ { exit 1 }
        { sub(/^v/, ""); version = $0 }
        END { if (!length(version)) exit 1; print version }
    '
}

version_order() {
    awk -v left="$1" -v right="$2" 'BEGIN {
        nl = split(left, l, "."); nr = split(right, r, ".")
        for (i = 1; i <= 3; i++) {
            a = (i <= nl ? l[i] : "0"); b = (i <= nr ? r[i] : "0")
            if (length(a) != length(b)) { print (length(a) > length(b) ? 1 : -1); exit }
            if ("v" a != "v" b) { print ("v" a > "v" b ? 1 : -1); exit }
        }
        print 0
    }'
}

binary_version() {
    version_line=$({ if "$1" --version; then printf '!'; else printf '?'; fi; } | tr -c 'a-zA-Z0-9. !\n' '?')
    case $version_line in 'Striker '*!) version_line=${version_line%!};; *) return 1;; esac
    version_line=${version_line%'
'}
    stable_version "${version_line#Striker }"
}

latest_release() {
    response=$({
        if curl -q --fail --silent --show-error --head --max-time 15 --proto '=https' \
            --output /dev/null --write-out '%{http_code} %{redirect_url}' -- "$releases/latest"; then printf '!'; else printf '?'; fi
    } | tr -c 'a-zA-Z0-9. /:!\n-' '?')
    case $response in *!) response=${response%!};; *) fail 'Could not check the latest stable Striker release';; esac
    case $response in
        "302 $releases/tag/"*) tag=${response#"302 $releases/tag/"};;
        *) fail 'Unexpected latest Striker release redirect';;
    esac
    latest=$(stable_version "$tag") || fail 'Latest Striker release does not have a stable version tag'
}

save_entry() {
    [ "$2" != link ] || return 0
    if [ -e "$root/$1" ]; then ln -PT -- "$root/$1" "$tx/old/$1"; fi
}

replace_entry() {
    [ "$2" != link ] || return 0
    public_directories
    if [ -e "$tx/old/$1" ]; then
        [ ! -L "$root/$1" ] && [ "$root/$1" -ef "$tx/old/$1" ] || fail "Changed during update: $root/$1"
        if [ "$1" = "$manifest" ]; then
            check_receipt=$(read_receipt "$receipt") || fail "Changed during update: $receipt"
            [ "$check_receipt" = "$old_receipt" ] || fail "Changed during update: $receipt"
        else
            verify_owned "$1" "$2"
        fi
        ln -T -- "$tx/new/$1" "$tx/replace"
        mv -fT -- "$tx/replace" "$root/$1"
    else
        ln -T -- "$tx/new/$1" "$root/$1"
    fi
}

restore_entry() {
    [ "$2" != link ] || return 0
    live=$root/$1
    backup=$tx/old/$1
    if [ ! -L "$live" ] && [ "$live" -ef "$backup" ]; then return 0; fi
    if [ ! -e "$backup" ] && [ ! -e "$live" ] && [ ! -L "$live" ]; then return 0; fi
    if [ ! -L "$live" ] && [ "$live" -ef "$tx/new/$1" ]; then
        if [ "$1" = "$manifest" ]; then
            check_receipt=$(read_receipt "$live") || return 1
            [ "$check_receipt" = "$new_receipt" ] || return 1
        else
            mode=$2; [ "$mode" != desktop ] || mode=644
            actual=$(entry_state "$live" "$mode") || return 1
            [ "$actual" = "$(receipt_entry "$new_receipt" "$1")" ] || return 1
        fi
        if [ -e "$backup" ]; then mv -fT -- "$backup" "$live"; else rm -- "$live"; fi
    else
        return 1
    fi
}

rollback_entry() { restore_entry "$@" || recovery=1; }

cleanup() {
    status=$?
    trap - EXIT
    trap '' HUP INT TERM
    if [ "${committing-}" = yes ]; then
        recovery=0
        if (public_directories); then
            entries rollback_entry
            rollback_entry "$manifest" 644
        else
            recovery=1
        fi
        if [ "$recovery" -ne 0 ]; then
            printf 'Could not fully restore Striker; recovery files kept in %s\n' "$tx" >&2
            tx=
            status=1
        fi
    fi
    if [ -n "${tx-}" ]; then rm -rf -- "$tx" || status=1; fi
    rm -rf -- "$work" || status=1
    exit "$status"
}

replace_install() {
    managed
    tx=$(mktemp -d -- "$root/.striker-update.XXXXXXXX")
    (
        root=$tx/new
        target=$root
        receipt=$root/$manifest
        install_files
    )
    new_receipt=$(read_receipt "$tx/new/$manifest")
    staged=$(binary_version "$tx/new/$lib/striker") || fail 'Update archive has an unknown Striker version'
    [ "$(version_order "$staged" "$latest")" = 0 ] || fail 'Update archive version does not match the stable release tag'
    (
        root=$tx/new
        [ "$(read_receipt "$root/$manifest")" = "$new_receipt" ] || fail 'Staged Striker receipt changed'
        old_receipt=$new_receipt
        entries verify_owned
    )
    managed
    (root=$tx/old; directories mkdir_directory)
    entries save_entry
    save_entry "$manifest" 644
    managed
    committing=yes
    entries replace_entry
    replace_entry "$manifest" 644
    committing=no
}

public_platform() {
    uid=$(id -u)
    [ "$uid" != 0 ] || fail 'Run the installer as an unprivileged user'
    platform=$(uname -sm)
    [ "$platform" = 'Linux x86_64' ] || fail 'This release requires Linux x86_64'
}

update() {
    printf 'Found Striker at %s\n' "$root/bin/striker"
    load_receipt
    managed
    public_platform
    current=$(binary_version "$root/$lib/striker") || fail 'Installed Striker version is unknown or not stable; leaving it unchanged'
    printf 'Installed Striker version: %s\n' "$current"
    latest_release
    if [ "$(version_order "$latest" "$current")" != 1 ]; then
        printf 'No update: latest stable Striker is %s\n' "$latest"
        return
    fi
    printf 'Update Striker from %s to %s:\n' "$current" "$latest"
    entries preview
    preview "$manifest"
    printf '%s' 'update ? [y/N] '
    confirm update 2>/dev/null < /dev/tty || fail 'Update not confirmed'
    managed
    url=$releases/download/$tag/$asset
    fetch_payload
    replace_install
    printf 'Updated Striker to %s\n' "$latest"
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
    public_path
    public_directories
    if [ -e "$receipt" ] || [ -L "$receipt" ]; then update; return; fi
    preflight
    entries preview
    preview "$manifest"
    printf '%s' 'install ? [Y/n] '
    confirm install 2>/dev/null < /dev/tty || fail 'Installation not confirmed'
    public_platform
    public_path
    public_directories
    preflight
    fetch_payload
    install_files
}

main "$@"
