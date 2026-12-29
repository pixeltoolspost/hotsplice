#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-only
dir=$(CDPATH='' cd -- "$(dirname -- "$0")" && pwd -P) || exit 1
case "${SHELL##*/}" in
    zsh) profile="${ZDOTDIR:-$HOME}/.zshrc" ;;
    bash)
        profile="$HOME/.bash_profile"
        for file in "$HOME/.bash_profile" "$HOME/.bash_login" "$HOME/.profile"; do
            if [ -e "$file" ]; then profile=$file; break; fi
        done
        ;;
    *) printf '%s\n' "On this shell, add the app’s Contents/Resources folder to PATH manually."
       printf '\nPress Return to close this session. '; read -r _line; exit 1 ;;
esac
"$dir/terminal-path" "${1:-add}" "$HOME" "$profile"
result=$?
printf '\nPress Return to close this session. '
read -r _line
exit "$result"
