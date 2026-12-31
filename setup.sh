#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-only
# Sets up Hot/Splice on a Mac or Linux computer, for your account only and without sudo:
#   curl -fsSL https://raw.githubusercontent.com/pixeltoolspost/hotsplice/v0.10.2/setup.sh | sh
#
# 1. Downloads one fixed release from GitHub and checks it against SHA256SUMS.
# 2. On a Mac, also checks PixelTools' signature and Apple's notarization.
# 3. Puts Hot/Splice in Applications (Mac) or ~/.local/share/hotsplice (Linux).
# 4. Lets you type "hotsplice" in a new Terminal window.
# 5. If you have Claude Code or Codex, offers to connect it. You type the confirmation yourself.
# Run it again to repair or update. It keeps the old copy until the new one has passed its checks.
#
# To remove everything it added, put "sh -s -- --remove" at the end instead of "sh".
#
# HOTSPLICE_VERSION picks another release. HOTSPLICE_APPS="$HOME/Applications" picks that folder on a Mac.
set -eu

version=${HOTSPLICE_VERSION:-0.10.2}
release="https://github.com/pixeltoolspost/hotsplice/releases/download/v$version"
team=7H2KHGLS7X
scratch=
disk=

say() { printf '%s\n' "$*"; }
stop() { printf '\n%s\n' "Setup stopped. $*" >&2; exit 1; }

tidy() {
    if [ -n "$disk" ]; then hdiutil detach "$disk" -quiet || true; fi
    if [ -n "$scratch" ]; then rm -rf -- "$scratch"; fi
}

download() {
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

version_of() { "$1" --version 2>/dev/null | awk 'NR == 1 { print $2 }'; }

not_running() {
    if command -v pgrep >/dev/null && pgrep -f "$1/" >/dev/null 2>&1; then
        stop "Hot/Splice is in use. Quit it and any AI tool connected to it, then paste the line again."
    fi
}

setup_mac() {
    system=$(sw_vers -productVersion)
    [ "${system%%.*}" -ge 13 ] || stop "Hot/Splice needs macOS 13 or later. This Mac has $system."
    apps=${HOTSPLICE_APPS:-/Applications}
    if [ -z "${HOTSPLICE_APPS:-}" ] && { [ ! -w /Applications ] || [ -d "$HOME/Applications/Hot-Splice.app" ]; }; then
        apps="$HOME/Applications"
    fi
    app="$apps/Hot-Splice.app"
    resources="$app/Contents/Resources"
    not_running "$app"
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
    mkdir -p "$apps"
    rm -rf -- "$apps/.Hot-Splice.new" "$apps/.Hot-Splice.old"
    ditto "$disk/Hot-Splice.app" "$apps/.Hot-Splice.new" || stop "Hot/Splice couldn't be copied to $apps."
    if [ -d "$app" ]; then mv "$app" "$apps/.Hot-Splice.old"; fi
    if ! mv "$apps/.Hot-Splice.new" "$app"; then
        if [ -d "$apps/.Hot-Splice.old" ]; then mv "$apps/.Hot-Splice.old" "$app"; fi
        stop "Hot/Splice couldn't be copied to $apps."
    fi
    rm -rf -- "$apps/.Hot-Splice.old"
    say "Put Hot/Splice in $apps."
    command="$resources/hotsplice"
    agent="$resources/hotsplice-agent"
    case "${SHELL##*/}" in
        zsh|bash) ;;
        *) stop "Hot/Splice is in $apps and works from there. To type hotsplice in ${SHELL##*/}, add $resources to its PATH." ;;
    esac
    "$resources/terminal-path" add "$HOME" "$profile" >/dev/null || stop "Hot/Splice is in $apps and works from there."
}

setup_linux() {
    case "$(uname -m)" in
        x86_64|amd64) build=linux-x86_64 ;;
        aarch64|arm64) build=linux-arm64 ;;
        *) stop "Hot/Splice has no download for this kind of computer ($(uname -m))." ;;
    esac
    folder="$HOME/.local/share/hotsplice"
    not_running "$folder"
    file="hotsplice-$version-$build.tar.gz"
    download "$file"
    mkdir "$scratch/package"
    tar -xzf "$scratch/$file" -C "$scratch/package" --strip-components=1
    [ "$(version_of "$scratch/package/payload/hotsplice")" = "$version" ] ||
        stop "Hot/Splice can't run on this version of Linux. It needs Ubuntu 24.04 or something as new."
    if [ -x "$folder/uninstall.sh" ]; then "$folder/uninstall.sh" >/dev/null; fi
    (unset HOT_SPLICE_PREFIX; sh "$scratch/package/install.sh" >/dev/null) || stop "Read the message above."
    say "Put Hot/Splice in $folder."
    command="$folder/hotsplice"
    agent="$folder/hotsplice-agent"
    if ! grep -Fxq "$line" "$profile" 2>/dev/null; then printf '\n%s\n' "$line" >> "$profile"; fi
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
    mkdir -p "$media"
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

remove_all() {
    agent=
    folder="$HOME/.local/share/hotsplice"
    if [ "$(uname -s)" = Darwin ]; then
        for app in /Applications/Hot-Splice.app "$HOME/Applications/Hot-Splice.app"; do
            if [ -x "$app/Contents/Resources/hotsplice-agent" ]; then agent="$app/Contents/Resources/hotsplice-agent"; not_running "$app"; fi
        done
    elif [ -x "$folder/hotsplice-agent" ]; then
        agent="$folder/hotsplice-agent"
        not_running "$folder"
    fi
    if [ -n "$agent" ] && [ -d "$media" ] && [ -d "$state" ] &&
        "$agent" --root "$media" --json doctor 2>/dev/null | grep -q '"managed_setup":true'; then
        (: </dev/tty) 2>/dev/null || stop "Paste this in a terminal window, so you can confirm. Nothing was removed."
        say "First, disconnect your AI tool. Check the list, then type the code at the end."
        "$agent" --root "$media" uninstall </dev/tty || stop "Nothing was removed."
    fi
    if [ "$(uname -s)" = Darwin ]; then
        for app in /Applications/Hot-Splice.app "$HOME/Applications/Hot-Splice.app"; do
            [ -d "$app" ] || continue
            "$app/Contents/Resources/terminal-path" remove "$HOME" "$profile" >/dev/null || say "Left the terminal commands as they were."
            rm -rf -- "$app"
            say "Removed $app."
        done
    else
        if [ -x "$folder/uninstall.sh" ]; then "$folder/uninstall.sh"; fi
        if grep -Fxq "$line" "$profile" 2>/dev/null; then
            awk -v line="$line" '$0 != line' "$profile" > "$scratch/profile"
            cat "$scratch/profile" > "$profile"
        fi
    fi
    # Folders you connected yourself keep their own settings files, so name them.
    others=$(find "$state/agent" -name setup.json -exec cat {} + 2>/dev/null | grep -o '"path":"[^"]*"' | cut -d '"' -f 4 || true)
    if [ -n "$others" ]; then
        say "These files still mention Hot/Splice. Delete its entry from each one:"
        say "$others"
    else
        rm -rf -- "$state"
    fi
    # Setup's own folders are left empty. Anything with a file in it stays.
    for name in .agents .claude .codex; do
        if [ -d "$media/$name" ]; then find "$media/$name" -type d -empty -delete; fi
    done
    rmdir "$media" 2>/dev/null || true
    claude_app_note "In the Claude app, also remove Hot/Splice on the Extensions page in Settings."
    say ""
    say "Hot/Splice is removed. Your movies are still where you left them."
}

main() {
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
    [ "$(version_of "$command")" = "$version" ] || stop "Hot/Splice was copied, but it doesn't start."
    connect_ai
    say ""
    "$command" --version
    say ""
    say "Hot/Splice $version is ready."
    say "Next: open a NEW terminal window, type hotsplice and press Return. Then drag in your master."
    if [ -n "$connected" ]; then say "For AI: put your master and fix in $media, then open your AI tool there."; fi
}

main "$@"
