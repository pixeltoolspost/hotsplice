#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-only
# Start the Claude Desktop extension on a Mac. Desktop apps don't get the terminal's PATH,
# so look where Python installers put it. Apple's own Python is too old and may only
# open a window offering developer tools, so it is left out.
set -u
dir=$(CDPATH='' cd -- "$(/usr/bin/dirname -- "$0")" && pwd -P) || exit 1

for python in /Library/Frameworks/Python.framework/Versions/3.*/bin/python3 \
    /opt/homebrew/bin/python3 /opt/homebrew/bin/python3.1[1-9] \
    /usr/local/bin/python3 /usr/local/bin/python3.1[1-9] \
    /opt/local/bin/python3 /opt/local/bin/python3.1[1-9] \
    "${HOME:-/var/empty}"/.local/bin/python3 "${HOME:-/var/empty}"/.local/bin/python3.1[1-9]; do
    [ -x "$python" ] || continue
    if "$python" -I -c 'import sys; sys.exit(sys.version_info < (3, 11))' </dev/null >/dev/null 2>&1; then
        exec "$python" -I "$dir/hotsplice_agent.py" "$@"
    fi
done

# Answer the first request, so the reason reaches the person instead of a closed connection.
message='Hot/Splice needs Python 3.11 or later. Install it from python.org, then quit Claude completely and open it again.'
printf '%s\n' "$message" >&2
IFS= read -r request || exit 1
id=$(printf '%s' "$request" | /usr/bin/sed -n 's/.*"id"[[:space:]]*:[[:space:]]*\([0-9][0-9]*\).*/\1/p')
printf '{"jsonrpc":"2.0","id":%s,"error":{"code":-32000,"message":"%s"}}\n' "${id:-null}" "$message"
exit 1
