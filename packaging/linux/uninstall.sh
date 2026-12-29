#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-only
set -eu

dir=$(CDPATH='' cd -- "$(dirname -- "$0")" && pwd -P)
if [ "${dir##*/}" != hotsplice ] || [ ! -f "$dir/hotsplice-package" ]; then
    echo 'Run uninstall.sh from the installed Hot/Splice directory.' >&2
    exit 1
fi
bin="$dir/../../bin"
for utility in hotsplice hotsplice-agent; do
    link="$bin/$utility"
    if [ -L "$link" ] && [ "$(readlink "$link")" = "$dir/$utility" ]; then
        rm -- "$link"
    fi
done
rm -r -- "$dir"
echo 'Removed Hot/Splice.'
