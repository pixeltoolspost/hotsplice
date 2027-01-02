#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-only
# Sets up Hot/Splice on a Mac or Linux computer, for your account only and without sudo:
#   curl -fsSL https://raw.githubusercontent.com/pixeltoolspost/hotsplice/v0.11.0/setup.sh | sh
#
# 1. Downloads one fixed release from GitHub and checks it against SHA256SUMS.
# 2. On a Mac, also checks PixelTools' signature and Apple's notarization.
# 3. Puts Hot/Splice in Applications (Mac) or ~/.local/share/hotsplice (Linux).
# 4. Lets you type "hotsplice" in a new Terminal window.
# 5. If you have Claude Code or Codex, offers to connect it. You type the confirmation yourself.
# Run the 0.11.0 command above to upgrade to or repair 0.11.0.
# Do not rerun an older installer or use its uninstaller.
# For 0.10.2, quit Hot/Splice and your AI tools, then move the entire old copy
# somewhere safe outside setup's staging and recovery folders before installing.
# Keep your settings and matching command links. Check hotsplice --version
# before sorting through the saved copy.
#
# To remove a setup-managed copy, put "sh -s -- --remove" at the end instead of "sh".
#
# HOTSPLICE_VERSION picks another release. HOTSPLICE_APPS="$HOME/Applications" picks that folder on a Mac.
set -eu

version=${HOTSPLICE_VERSION:-0.11.0}
release="https://github.com/pixeltoolspost/hotsplice/releases/download/v$version"
team=7H2KHGLS7X
scratch=
disk=
stage_owned=
backup_owned=
install_committed=
profile_stage=
profile_work=
links_added=
transaction=
download_file=

say() { printf '%s\n' "$*"; }
stop() { printf '\n%s\n' "Setup stopped. $*" >&2; exit 1; }

tidy() {
    if [ -n "$transaction" ] && [ -z "$install_committed" ]; then
        if ! rollback_install; then
            say "Couldn't restore '$destination'. Check '$destination', '$new' and '$old' before retrying." >&2
            stage_owned=
            backup_owned=
        fi
    fi
    if [ -n "$stage_owned" ]; then clean_copy "$new" "$scratch/incoming"; fi
    if [ -n "$backup_owned" ]; then clean_copy "$old" "$scratch/previous"; fi
    tidy_profile
    if [ -n "$disk" ]; then
        hdiutil detach "$disk" -quiet || say "Couldn't eject the image mounted at '$disk'." >&2
    fi
    if [ -n "$scratch" ]; then
        # These names are written only by this setup in its private download folder.
        # Anything else prevents rmdir and is reported.
        for name in "$download_file" SHA256SUMS expected inventory incoming previous current \
            archive.tar archive-names archive-inventory member profile-original profile-edited reason; do
            if [ -n "$name" ] && regular "$scratch/$name"; then
                rm -- "$scratch/$name" || say "Couldn't clean up '$scratch/$name'." >&2
            fi
        done
        if [ -d "$scratch/disk" ]; then rmdir -- "$scratch/disk" 2>/dev/null || :; fi
        rmdir -- "$scratch" 2>/dev/null || say "Kept other files in '$scratch'." >&2
    fi
}

download() {
    download_file=$1
    say "Downloading Hot/Splice $version..."
    curl -fL --retry 3 --progress-bar -o "$scratch/$1" "$release/$1" ||
        stop "The download didn't finish. Check your internet connection, then paste the line again."
    curl -fsSL --retry 3 -o "$scratch/SHA256SUMS" "$release/SHA256SUMS" ||
        stop "The checksum file didn't download. Paste the line again."
    awk -v name="$1" '$2 == name' "$scratch/SHA256SUMS" > "$scratch/expected"
    [ -s "$scratch/expected" ] || stop "The release has no checksum for $1."
    if command -v sha256sum >/dev/null; then checker=sha256sum; else checker='shasum -a 256'; fi
    (cd "$scratch" && $checker -c expected >/dev/null 2>&1) ||
        stop "The download is damaged, so nothing was changed. Paste the line again."
    say "Checked the download."
}

# The files and folders that setup and remove both need to know about.
places() {
    # shellcheck disable=SC2016
    line='case ":$PATH:" in *":$HOME/.local/bin:"*) ;; *) export PATH="$HOME/.local/bin:$PATH" ;; esac # Hot/Splice'
    if [ "$(uname -s)" = Darwin ]; then
        media="$HOME/Movies/Hot-Splice"
        state="$HOME/Library/Application Support/hotsplice"
        profile="$HOME/.bash_profile"
        for name in .bash_profile .bash_login .profile; do
            if [ -e "$HOME/$name" ]; then profile="$HOME/$name"; break; fi
        done
    else
        media="$HOME/Videos/Hot-Splice"
        state="${XDG_STATE_HOME:-$HOME/.local/state}/hotsplice"
        profile="$HOME/.bashrc"
    fi
    case "${SHELL##*/}" in zsh) profile="${ZDOTDIR:-$HOME}/.zshrc" ;; esac
}

version_of() {
    output=$("$1" --version 2>/dev/null) || return 1
    printf '%s\n' "$output" | awk 'NR == 1 { print $2 }'
}

not_running() {
    if command -v pgrep >/dev/null && pgrep -f "$1/" >/dev/null 2>&1; then
        stop "Hot/Splice is in use. Quit it and any AI tool connected to it, then paste the line again."
    fi
}

exists() { [ -e "$1" ] || [ -L "$1" ]; }
regular() { [ ! -L "$1" ] && [ -f "$1" ]; }
directory() { [ ! -L "$1" ] && [ -d "$1" ]; }

hash_bytes() {
    if command -v sha256sum >/dev/null; then sha256sum; else shasum -a 256; fi
}

vacant() {
    if exists "$1"; then stop "Move '$1' somewhere safe before retrying. Setup left it in place."; fi
}

# Record exact file contents and directory names, without following links. Reject
# paths that cannot be represented unambiguously in the inventory.
inventory() (
    cd -P -- "$1" || exit 1
    digest=shasum
    if command -v sha256sum >/dev/null; then digest=sha256sum; fi
    find . -xdev -exec sh -c '
        result=$1; shift
        for item do
            case "$item" in *"
"*) exit 1 ;; esac
            if [ -L "$item" ]; then
                exit 1
            elif [ -d "$item" ]; then
                printf "directory %s\n" "$item"
            elif [ -f "$item" ]; then
                if [ "$result" = sha256sum ]; then sha256sum "$item"; else shasum -a 256 "$item"; fi || exit 1
            else
                exit 1
            fi
        done
    ' sh "$digest" {} + > "$scratch/inventory" || exit 1
    LC_ALL=C sort "$scratch/inventory"
)

check_install() {
    if ! exists "$1"; then vacant "$2"; : > "$3"; return; fi
    if ! { directory "$1" && regular "$2" && inventory "$1" > "$3" && cmp -s "$3" "$2"; }; then
        stop "Setup couldn't identify every file in '$1'. Move that copy and its inventory at '$2', if present, somewhere safe before retrying."
    fi
}

install_paths() {
    parent=$1
    install_name=$2
    receipt_name=$3
    new="$parent/$4.new"
    old="$parent/$4.old"
    destination="$parent/$install_name"
    receipt="$parent/$receipt_name"
    resources="$destination${5:-}"
}

preflight_install() {
    vacant "$new"
    vacant "$old"
    check_install "$destination" "$receipt" "$scratch/previous"
    not_running "$destination"
}

# The old and staged copies live beside the destination so moves stay on one
# filesystem. An existing staging or recovery folder is never reused.
stage_install() {
    mkdir -- "$new" || stop "Couldn't reserve '$new'. Check the staging folder before retrying."
    stage_owned=yes
}

move_install_item() {
    # Name the parent, so a concurrently created directory cannot nest the source.
    directory "$2" && mv -n -- "$1" "$2" && ! exists "$1"
}

save_install() {
    mkdir -- "$old" || stop "Couldn't reserve '$old'. Check the recovery folder before retrying."
    backup_owned=yes
    transaction=saving
    if exists "$destination"; then
        move_install_item "$destination" "$old" || stop "Couldn't save the previous installation."
        move_install_item "$receipt" "$old" || stop "Couldn't save the previous installation inventory."
    fi
}

rollback_install() {
    for utility in $links_added; do
        remove_link "$resources/$utility" || return 1
    done
    for name in "$receipt_name" "$install_name"; do
        # Only after saving both old items can a missing staged item mean it
        # was placed in the active location. Never replace an occupied path.
        if [ "$transaction" = placing ] && ! exists "$new/$name" && exists "$parent/$name"; then
            move_install_item "$parent/$name" "$new" || return 1
        fi
        if exists "$old/$name"; then
            move_install_item "$old/$name" "$parent" || return 1
        fi
    done
}

enter_item_parent() {
    folder=${2%/*}
    location=$1
    if [ "$folder" != . ]; then location="$1/${folder#./}"; fi
    CDPATH='' cd -P -- "$folder" && [ "$(pwd -P)" = "$location" ]
}

# The receipt used for cleanup is independent of the tree being cleaned. If
# a user changed that tree, leave the whole copy. Even after the comparison
# succeeds, remove only individual recorded files and use rmdir for folders.
clean_copy() (
    slot=$1
    recorded=$2
    if ! directory "$slot"; then
        if exists "$slot"; then say "Kept files at '$slot'." >&2; fi
        exit 0
    fi
    tree="$slot/$install_name"
    manifest="$slot/$receipt_name"
    if { exists "$manifest" && ! { regular "$manifest" && cmp -s "$manifest" "$recorded"; }; } ||
        { exists "$tree" && ! { directory "$tree" && inventory "$tree" > "$scratch/current" &&
            cmp -s "$scratch/current" "$recorded"; }; }; then
        say "Kept changed or unverified files in '$slot'." >&2
        exit 0
    fi
    if ! exists "$tree" && ! exists "$manifest"; then
        rmdir -- "$slot" 2>/dev/null || say "Kept other files in '$slot'." >&2
        exit 0
    fi
    claim=$(mktemp -d "$slot/.hotsplice-cleanup.XXXXXXXX") || {
        say "Couldn't reserve cleanup space. Kept files in '$slot'." >&2
        exit 0
    }
    if ! clean_recorded_items "$tree" "$manifest" "$recorded" "$claim"; then
        say "Kept remaining files in '$slot'." >&2
    fi
    rmdir -- "$claim" 2>/dev/null || say "Kept files moved during cleanup in '$claim'." >&2
    rmdir -- "$slot" 2>/dev/null || say "Kept other files in '$slot'." >&2
)

clean_recorded_items() (
    tree=$1
    manifest=$2
    recorded=$3
    claim=$4
    if directory "$tree"; then
        CDPATH='' cd -P -- "$tree" || exit 1
        [ "$(pwd -P)" = "$tree" ] || exit 1
        while IFS= read -r entry; do
            case "$entry" in
                'directory '*) continue ;;
                *'  ./'*)
                    item=${entry#*  }
                    (
                        enter_item_parent "$tree" "$item" || exit 1
                        item=./${item##*/}
                        regular "$item" || exit 1
                        move_install_item "$item" "$claim" || exit 1
                        claimed="$claim/${item##*/}"
                        regular "$claimed" || exit 1
                        digest=$(hash_bytes < "$claimed") || exit 1
                        [ "${digest%% *}" = "${entry%% *}" ] && rm -- "$claimed"
                    ) || exit 1 ;;
                *) exit 1 ;;
            esac
        done < "$recorded"
        # Descendants sort after their parents, so empty them first.
        LC_ALL=C sort -r "$recorded" > "$scratch/current" || exit 1
        while IFS= read -r entry; do
            case "$entry" in
                'directory ./'*)
                    item=${entry#directory }
                    (enter_item_parent "$tree" "$item" && rmdir -- "./${item##*/}") || exit 1 ;;
            esac
        done < "$scratch/current"
        CDPATH='' cd -P -- "$claim" || exit 1
        rmdir -- "$tree" || exit 1
    fi
    if exists "$manifest"; then
        regular "$manifest" || exit 1
        move_install_item "$manifest" "$claim" || exit 1
        claimed="$claim/${manifest##*/}"
        regular "$claimed" && cmp -s "$claimed" "$recorded" && rm -- "$claimed"
    fi
)

remove_link() (
    link="$HOME/.local/bin/${1##*/}"
    if [ ! -L "$link" ] || [ "$(readlink "$link")" != "$1" ]; then exit 0; fi
    holding=$(mktemp -d "$link.hotsplice.XXXXXXXX") || exit 1
    saved_link="$holding/${link##*/}"
    if move_install_item "$link" "$holding"; then
        if [ -L "$saved_link" ] && [ "$(readlink "$saved_link")" = "$1" ]; then
            rm -- "$saved_link" || exit 1
        else
            move_install_item "$saved_link" "$HOME/.local/bin" || :
        fi
    fi
    rmdir -- "$holding" 2>/dev/null || say "Kept terminal command files in '$holding'." >&2
    if [ -L "$link" ] && [ "$(readlink "$link")" = "$1" ]; then exit 1; fi
)

prepare_terminal() {
    bin="$HOME/.local/bin"
    for utility in hotsplice hotsplice-agent; do
        link="$bin/$utility"
        if exists "$link"; then
            [ -L "$link" ] && [ "$(readlink "$link")" = "$resources/$utility" ] ||
                stop "Move the existing '$link' before installing Hot/Splice."
        fi
    done
    stage_profile add
}

stage_profile() {
    operation=$1
    remaining=40
    while [ -L "$profile" ]; do
        [ -f "$profile" ] && [ "$remaining" -gt 0 ] ||
            stop "The shell profile link '$profile' needs manual editing."
        target=$(readlink "$profile")
        case "$target" in
            /*) profile=$target ;;
            *) profile="$(dirname -- "$profile")/$target" ;;
        esac
        remaining=$((remaining - 1))
    done
    if exists "$profile"; then
        regular "$profile" && [ -r "$profile" ] ||
            stop "The shell profile '$profile' needs manual editing."
        if grep -Fxq "$line" "$profile"; then
            [ "$operation" = remove ] || return 0
        else
            [ "$operation" = add ] || return 0
        fi
        [ -w "$profile" ] || stop "The shell profile '$profile' needs manual editing."
        cp -- "$profile" "$scratch/profile-original" || stop "Couldn't copy the shell profile '$profile'."
    elif [ "$operation" = remove ]; then
        return 0
    fi
    profile_dir=$(CDPATH='' cd -P -- "$(dirname -- "$profile")" && pwd -P) ||
        stop "Couldn't open the folder for '$profile'."
    profile="$profile_dir/${profile##*/}"
    profile_work=$(mktemp -d "$profile.hotsplice.XXXXXXXX") || stop "Couldn't stage the shell profile '$profile'."
    mkdir -- "$profile_work/new" "$profile_work/old" || stop "Couldn't prepare '$profile_work'."
    profile_stage="$profile_work/new/${profile##*/}"
    profile_saved="$profile_work/old/${profile##*/}"
    if exists "$scratch/profile-original"; then
        cp -pn -- "$profile" "$profile_stage" || stop "Couldn't copy the shell profile '$profile'."
        cmp -s "$profile_stage" "$scratch/profile-original" ||
            stop "The shell profile '$profile' changed during setup. Try again."
    else
        (set -C; : > "$profile_stage") || stop "Couldn't stage the shell profile '$profile'."
    fi
    if [ "$operation" = add ]; then
        printf '\n%s\n' "$line" >> "$profile_stage" || stop "Couldn't stage the PATH change."
    else
        awk -v line="$line" '$0 != line' "$scratch/profile-original" > "$profile_stage" ||
            stop "Couldn't stage the PATH change."
    fi
    cp -- "$profile_stage" "$scratch/profile-edited" || stop "Couldn't record the staged shell profile."
}

tidy_profile() {
    if [ -z "$profile_work" ]; then return; fi
    if [ -n "${profile_saved:-}" ] && exists "$profile_saved"; then
        if [ -n "${profile_published:-}" ]; then
            if regular "$profile_saved" && cmp -s "$profile_saved" "$scratch/profile-original"; then
                rm -- "$profile_saved" || say "Couldn't clean up '$profile_saved'." >&2
            fi
        else
            move_install_item "$profile_saved" "$profile_dir" ||
                say "Couldn't restore '$profile'. Its previous contents are at '$profile_saved'." >&2
        fi
    fi
    if [ -n "$profile_stage" ] && regular "$profile_stage" && cmp -s "$profile_stage" "$scratch/profile-edited"; then
        rm -- "$profile_stage" || say "Couldn't clean up '$profile_stage'." >&2
    fi
    for path in "$profile_work/new" "$profile_work/old"; do
        if directory "$path"; then rmdir -- "$path" 2>/dev/null || :; fi
    done
    rmdir -- "$profile_work" 2>/dev/null || say "Kept shell profile files in '$profile_work'." >&2
    profile_work=
    profile_stage=
}

publish_profile() {
    if [ -z "$profile_stage" ]; then return; fi
    if ! { regular "$profile_stage" && cmp -s "$profile_stage" "$scratch/profile-edited"; }; then
        stop "The staged shell profile '$profile_stage' changed during setup. Try again."
    fi
    if exists "$scratch/profile-original"; then
        if ! { regular "$profile" && cmp -s "$profile" "$scratch/profile-original"; }; then
            stop "The shell profile '$profile' changed during setup. Try again."
        fi
        move_install_item "$profile" "$profile_work/old" || stop "Couldn't save the shell profile '$profile'."
        if ! { regular "$profile_saved" && cmp -s "$profile_saved" "$scratch/profile-original"; }; then
            stop "The shell profile '$profile' changed during setup. Try again."
        fi
    fi
    move_install_item "$profile_stage" "$profile_dir" || stop "Couldn't publish the shell profile '$profile'."
    profile_published=yes
    tidy_profile
}

activate_install() {
    check_install "$new/$install_name" "$new/$receipt_name" "$scratch/current"
    cmp -s "$scratch/current" "$scratch/incoming" || stop "The staged installation changed."
    [ "$(version_of "$1")" = "$version" ] || stop "The downloaded command doesn't start on this computer."
    check_install "$destination" "$receipt" "$scratch/previous"
    not_running "$destination"
    prepare_terminal
    mkdir -p -- "$bin" || stop "Couldn't open '$bin'."
    save_install
    transaction=placing

    move_install_item "$new/$install_name" "$parent" || stop "Couldn't put the new installation in '$destination'."
    move_install_item "$new/$receipt_name" "$parent" || stop "Couldn't put the new inventory in '$receipt'."
    for utility in hotsplice hotsplice-agent; do
        link="$bin/$utility"
        if ! exists "$link"; then
            ln -s -- "$resources/$utility" "$bin" || stop "Couldn't create '$link'."
            links_added="$links_added $utility"
        fi
        [ -L "$link" ] && [ "$(readlink "$link")" = "$resources/$utility" ] ||
            stop "Move the existing '$link' before installing Hot/Splice."
    done
    version_message=$("$command" --version) &&
        [ "$(printf '%s\n' "$version_message" | awk 'NR == 1 { print $2 }')" = "$version" ] ||
        stop "The new command doesn't start."
    publish_profile
    install_committed=yes
    say "Put Hot/Splice in $destination."
}

setup_mac() {
    system=$(sw_vers -productVersion)
    [ "${system%%.*}" -ge 13 ] || stop "Hot/Splice needs macOS 13 or later. This Mac has $system."
    apps=${HOTSPLICE_APPS:-/Applications}
    if [ -z "${HOTSPLICE_APPS:-}" ] && { [ ! -w /Applications ] || [ -d "$HOME/Applications/Hot-Splice.app" ]; }; then
        apps="$HOME/Applications"
    fi
    case "${SHELL##*/}" in
        zsh|bash) ;;
        *) stop "Setup configures Terminal commands for bash or zsh. Use the manual macOS install for other shells." ;;
    esac
    mkdir -p -- "$apps"
    install_paths "$(CDPATH='' cd -- "$apps" && pwd -P)" Hot-Splice.app .Hot-Splice.install-files .Hot-Splice /Contents/Resources
    preflight_install
    command="$resources/hotsplice"
    agent="$resources/hotsplice-agent"
    file="hotsplice-$version-macos-universal.dmg"
    download "$file"
    mkdir "$scratch/disk"
    hdiutil attach "$scratch/$file" -nobrowse -readonly -quiet -mountpoint "$scratch/disk" ||
        stop "The download didn't open. Paste the line again."
    disk="$scratch/disk"
    codesign --verify --deep --strict -R="anchor apple generic and certificate leaf[subject.OU] = \"$team\"" \
        "$disk/Hot-Splice.app" 2>/dev/null || stop "The app isn't signed by PixelTools, so nothing was changed."
    spctl --assess --type execute "$disk/Hot-Splice.app" 2>/dev/null ||
        stop "Your Mac's security check didn't accept the app, so nothing was changed."
    inventory "$disk/Hot-Splice.app" > "$scratch/incoming" || stop "Couldn't record the new installation."
    stage_install
    write_receipt
    cp -pPRn -- "$disk/Hot-Splice.app" "$new" || stop "Hot/Splice couldn't be copied to $apps."
    activate_install "$new/$install_name/Contents/Resources/hotsplice"
}

write_receipt() {
    (set -C; cat "$scratch/incoming" > "$new/$receipt_name") || stop "Couldn't write the installation inventory."
}

# Read names and exact contents from the checked package before populating the
# staging folder. Use one uncompressed copy for portable tar member lookups.
linux_inventory() (
    LC_ALL=C; export LC_ALL
    tar -tf "$scratch/archive.tar" > "$scratch/archive-names" || exit 1
    printf 'directory .\n' > "$scratch/archive-inventory" || exit 1
    while IFS= read -r member; do
        case "$member" in "$1/payload/"?*) ;; *) continue ;; esac
        path=./${member#"$1/payload/"}
        case "${path%/}/" in *'/../'*|*'/./'*|*'//'*) exit 1 ;; esac
        case "$path" in
            */) printf 'directory %s\n' "${path%/}" ;;
            *)
                tar -xOf "$scratch/archive.tar" "$member" > "$scratch/member" || exit 1
                digest=$(hash_bytes < "$scratch/member") || exit 1
                printf '%s  %s\n' "${digest%% *}" "$path" ;;
        esac || exit 1
    done < "$scratch/archive-names" >> "$scratch/archive-inventory"
    sort "$scratch/archive-inventory"
)

setup_linux() {
    case "$(uname -m)" in
        x86_64|amd64) build=linux-x86_64 ;;
        aarch64|arm64) build=linux-arm64 ;;
        *) stop "Hot/Splice has no download for this kind of computer ($(uname -m))." ;;
    esac
    mkdir -p -- "$HOME/.local/share"
    install_paths "$(CDPATH='' cd -- "$HOME/.local/share" && pwd -P)" hotsplice hotsplice.install-files .hotsplice
    preflight_install
    command="$resources/hotsplice"
    agent="$resources/hotsplice-agent"
    package="hotsplice-$version-$build"
    file="$package.tar.gz"
    download "$file"
    gzip -dc "$scratch/$file" > "$scratch/archive.tar" || stop "Couldn't decompress the download."
    linux_inventory "$package" > "$scratch/incoming" || stop "Couldn't record the downloaded files."
    stage_install
    write_receipt
    mkdir -- "$new/$install_name"
    tar -xf "$scratch/archive.tar" -C "$new/$install_name" --strip-components=2 --keep-old-files "$package/payload/" ||
        stop "Couldn't unpack the downloaded files."
    activate_install "$new/$install_name/hotsplice"
}

connect_ai() {
    clients=
    names=
    found() { clients="$clients $1"; names="${names:+$names and }$2"; }
    if command -v claude >/dev/null; then found claude "Claude Code"; fi
    if command -v codex >/dev/null; then found codex Codex; fi
    if [ -z "$clients" ]; then
        say "No AI tool to connect, so that step was skipped."
        return
    fi
    mkdir -p "$media" || return 1
    if "$agent" --root "$media" --json doctor 2>/dev/null | grep -q '"managed_setup":true'; then
        say "Your AI tool is already connected to $media."
        return
    fi
    # shellcheck disable=SC2086
    if ! "$agent" --root "$media" setup --print --clients $clients >/dev/null 2>"$scratch/reason"; then
        say "Didn't connect $names. $(tail -n 1 "$scratch/reason")"
        return
    fi
    if ! [ -t 1 ] || ! (: </dev/tty) 2>/dev/null; then
        say "Didn't connect $names, because that needs you to type a confirmation in a terminal window."
        return
    fi
    say ""
    say "Found $names. Connect it to Hot/Splice?"
    say "It will only see movies in $media."
    say "The settings it adds are listed below. Type the code at the end to connect, or press Return to skip."
    say ""
    # shellcheck disable=SC2086
    if "$agent" --root "$media" setup --clients $clients </dev/tty; then
        connected=yes
    else
        say "Skipped. Hot/Splice works without it. Paste the line again if you change your mind."
    fi
}

claude_app_note() {
    if [ "$(uname -s)" = Darwin ] && find "$HOME/Library/Application Support/Claude/Claude Extensions" \
        -maxdepth 1 -iname '*hotsplice*' 2>/dev/null | grep -q .; then
        say "$1"
    fi
}

remove_paths() {
    case "$system" in
        Darwin) install_paths "$1" Hot-Splice.app .Hot-Splice.install-files .Hot-Splice /Contents/Resources ;;
        Linux) install_paths "$1" hotsplice hotsplice.install-files .hotsplice ;;
    esac
}

remove_all() {
    agent=
    system=$(uname -s)
    case "$system" in
        Darwin)
            if [ -n "${HOTSPLICE_APPS:-}" ]; then
                set -- "$HOTSPLICE_APPS"
            else
                set -- /Applications "$HOME/Applications"
            fi ;;
        Linux) set -- "$HOME/.local/share" ;;
        *) stop "This line is for Mac and Linux. Windows has its own." ;;
    esac
    for location do
        [ -d "$location" ] || continue
        remove_paths "$(CDPATH='' cd -- "$location" && pwd -P)"
        preflight_install
        if exists "$destination"; then agent="$resources/hotsplice-agent"; fi
    done
    if [ -n "$agent" ] && [ -d "$media" ] && [ -d "$state" ] &&
        "$agent" --root "$media" --json doctor 2>/dev/null | grep -q '"managed_setup":true'; then
        (: </dev/tty) 2>/dev/null || stop "Paste this in a terminal window, so you can confirm. Nothing was removed."
        say "First, disconnect your AI tool. Check the list, then type the code at the end."
        "$agent" --root "$media" uninstall </dev/tty || stop "Nothing was removed."
    fi
    stage_profile remove
    for location do
        [ -d "$location" ] || continue
        remove_paths "$(CDPATH='' cd -- "$location" && pwd -P)"
        preflight_install
        if ! exists "$destination"; then continue; fi
        save_install
        publish_profile
        for utility in hotsplice hotsplice-agent; do
            remove_link "$resources/$utility" || stop "Couldn't remove the terminal command '$utility'."
        done
        install_committed=yes
        clean_copy "$old" "$scratch/previous"
        backup_owned=
        transaction=
        profile_stage=
        install_committed=
        say "Removed $destination."
    done
    publish_profile
    # Folders you connected yourself keep their own settings files, so name them.
    others=$(find "$state/agent" -name setup.json -exec cat {} + 2>/dev/null | grep -o '"path":"[^"]*"' | cut -d '"' -f 4 || true)
    if [ -n "$others" ]; then
        say "These files still mention Hot/Splice. Delete its entry from each one:"
        say "$others"
    fi
    if exists "$state"; then say "Remaining Hot/Splice settings and history are in $state."; fi
    claude_app_note "In the Claude app, also remove Hot/Splice on the Extensions page in Settings."
    say ""
    say "Hot/Splice is removed. Your movies are still where you left them."
}

main() {
    case "$version" in ''|*[!0-9A-Za-z.-]*) stop "Choose a release version such as 0.11.0." ;; esac
    [ "$(id -u)" -ne 0 ] || stop "Run this without sudo."
    scratch=$(mktemp -d)
    trap tidy EXIT
    trap 'exit 1' HUP INT TERM
    connected=
    places
    case "${1:-}" in
        '') ;;
        --remove) remove_all; return ;;
        *) stop "The only option is --remove." ;;
    esac
    case "$(uname -s)" in
        Darwin) setup_mac ;;
        Linux) setup_linux ;;
        *) stop "This line is for Mac and Linux. Windows has its own." ;;
    esac
    if ! connect_ai; then say "Couldn't finish connecting your AI tool. Hot/Splice is ready to use."; fi
    say ""
    say "$version_message"
    say ""
    say "Hot/Splice $version is ready."
    say "Next: open a NEW terminal window, type hotsplice and press Return. Then drag in your master."
    if [ -n "$connected" ]; then say "For AI: put your master and fix in $media, then open your AI tool there."; fi
}

main "$@"
