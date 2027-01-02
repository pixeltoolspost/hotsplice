#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-only
set -eu

source_dir=$(CDPATH='' cd -- "$(dirname -- "$0")" && pwd)
cat "$source_dir/NOTICE.txt"
if [ "${1:-}" = --license ]; then
    printf '\n'
    cat "$source_dir/LICENSE"
    exit 0
fi
if [ "$#" -ne 0 ]; then
    echo 'Usage: sh install.sh [--license]' >&2
    exit 2
fi
printf '\nRead the full GNU GPL v3 text with sh install.sh --license.\n\n'
prefix=${HOT_SPLICE_PREFIX:-"$HOME/.local"}
mkdir -p "$prefix/bin" "$prefix/share"
prefix=$(CDPATH='' cd -- "$prefix" && pwd)
install_dir="$prefix/share/hotsplice"
if [ -e "$install_dir" ] || [ -L "$install_dir" ]; then
    echo "Hot/Splice already exists at '$install_dir'. Follow the 0.11.0 upgrade steps in the included README. Do not run an older installer or uninstaller." >&2
    exit 1
fi
for utility in hotsplice hotsplice-agent; do
    if [ -e "$prefix/bin/$utility" ] || [ -L "$prefix/bin/$utility" ]; then
        echo "Move the existing '$prefix/bin/$utility' before installing Hot/Splice." >&2
        exit 1
    fi
done

stage=$(mktemp -d "$prefix/share/.hotsplice.XXXXXXXX")
trap 'rm -rf -- "$stage"' EXIT
trap 'exit 1' HUP INT TERM
cp -R "$source_dir/payload/." "$stage/"
mv -Tn -- "$stage" "$install_dir"
if [ -d "$stage" ]; then
    echo "The install directory was created by another process. Retry after checking '$install_dir'." >&2
    exit 1
fi
if ! ln -s "$install_dir/hotsplice" "$prefix/bin/hotsplice" ||
   ! ln -s "$install_dir/hotsplice-agent" "$prefix/bin/hotsplice-agent"; then
    "$install_dir/uninstall.sh"
    exit 1
fi
printf 'Installed Hot/Splice in %s.\n' "$prefix/bin"
if ! command -v hotsplice >/dev/null; then
    printf 'Add %s to your shell PATH. You can also run %s directly.\n' "$prefix/bin" "$prefix/bin/hotsplice"
fi
