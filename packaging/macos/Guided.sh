#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-only
dir=$(CDPATH='' cd -- "$(dirname -- "$0")" && pwd) || exit 1
"$dir/hotsplice"
result=$?
printf '\nPress Return to close this session. '
read -r _line
exit "$result"
