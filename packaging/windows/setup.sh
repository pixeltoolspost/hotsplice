#!/bin/bash
# SPDX-License-Identifier: GPL-3.0-only
# Packs the Windows installer from the setup folder build.sh makes: setup.sh SETUP_FOLDER NEW_INSTALLER.exe
# HOTSPLICE_TEST_STOPS=1 builds a preview that can be stopped at any step, to test what an interrupted install leaves.
set -euo pipefail
fail() { echo "$*" >&2; exit 1; }
[[ $# == 2 && ! -e "$2" ]] || fail "Usage: $0 SETUP_FOLDER NEW_INSTALLER.exe"
setup=$(cd -- "$1" && pwd -P)
output=$(cd -- "$(dirname -- "$2")" && pwd -P)/$(basename -- "$2")
script=$(cd -- "$(dirname -- "$0")" && pwd -P)/installer.nsi
read -r display_version numeric_version < "$setup/version.txt"
work=$(mktemp -d "${TMPDIR:-/tmp}/hotsplice-setup.XXXXXXXX")
trap 'rm -rf -- "$work"' EXIT

options=("-DDISPLAY_VERSION=$display_version" "-DNUMERIC_VERSION=$numeric_version" "-DPAYLOAD=$setup/payload"
    "-DPACKAGE_FILE=$output" "-DLICENSE_FILE=$setup/license.txt" "-DPLACE_FILES=$work/files.nsh"
    "-DCLEAR_FILES=$work/clear.nsh" "-DREMOVE_FILES=$work/remove.nsh")
if [[ -f "$setup/identifier.txt" ]]; then
    # The uninstaller removes the window's own data folder, which has this name.
    identifier=$(cat "$setup/identifier.txt")
    [[ "$identifier" =~ ^[A-Za-z0-9-]+(\.[A-Za-z0-9-]+){2,}$ ]] || fail 'identifier.txt names no app.'
    command_version=$(cat "$setup/command.txt")
    [[ "$command_version" =~ ^[0-9]+\.[0-9]+\.[0-9]+$ ]] || fail 'command.txt names no version of the command.'
    options+=("-DWINDOW_ID=$identifier" "-DCOMMAND_VERSION=$command_version" "-DICON=$setup/icon.ico")
fi
if [[ -n ${HOTSPLICE_TEST_STOPS:-} ]]; then
    [[ "$display_version" == preview* ]] || fail 'Only a preview can be stopped for a test.'
    options+=("-DTEST_STOPS")
fi

# One line for each payload file and folder: each FORMAT gets the path with backslashes.
files() { find . -type f "${@:2}" | sort | while IFS= read -r path; do printf "$1\n" "$(tr / '\\' <<< "${path#./}")"; done; }
folders() { find . -mindepth 1 -type d | sort $2 | while IFS= read -r path; do printf "$1\n" "$(tr / '\\' <<< "${path#./}")"; done; }
(
    cd "$setup/payload"
    # The installer moves each file into place by name. The window's program goes last, so it isn't in this list.
    { folders 'CreateDirectory "$INSTDIR\\%s"' ''; files '!insertmacro Place "%s"' ! -path ./Hot-Splice.exe; } > "$work/files.nsh"
    { files '!insertmacro ClearStaged "%s"'; folders 'RMDir "$Stage\\%s"' -r; } > "$work/clear.nsh"
    # The marker goes last, in installer.nsi.
    { files 'Delete "$INSTDIR\\%s"' ! -path ./hotsplice-package; folders 'RMDir "$INSTDIR\\%s"' -r; } > "$work/remove.nsh"
)
if LC_ALL=C grep -hEqv '^(CreateDirectory|RMDir|Delete|!insertmacro (Place|ClearStaged)) "(\$(INSTDIR|Stage))?[A-Za-z0-9 ._+\\-]+"$' "$work"/*.nsh; then
    fail 'A payload file has a name the installer script can’t hold.'
fi
makensis -WX "${options[@]}" "$script"
