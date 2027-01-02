#!/bin/bash
# SPDX-License-Identifier: GPL-3.0-only
# Refuses to make the source of the window public. Run it from a checkout with the private history.
#   check-public.sh COMMIT                    everything a push of this commit publishes, its history included
#   check-public.sh --archive SOURCE.tar.gz   one source archive. build.sh does this for every package.
# It looks for the folder, for any file that ever was in it under any other name, for the notice the window's files start
# with, and for files that share four or more longer lines with the window's code, whatever else was changed in them.
# It can't find a copy whose lines were all changed, a short piece, or code that was compiled, minified or packed again.
# So read what you publish too. Any error stops it.
set -euo pipefail
usage() { echo "Usage: $0 COMMIT | --archive SOURCE.tar.gz" >&2; exit 1; }
[[ $# == 1 && "$1" != -* || $# == 2 && "$1" == --archive ]] || usage
[[ $# == 1 ]] || archive=$(cd -- "$(dirname -- "$2")" && pwd -P)/$(basename -- "$2")
cd -- "$(dirname -- "$0")/.."
export LC_ALL=C
[[ $(git rev-parse --is-shallow-repository) == false ]] || { echo 'This clone has no full history to check.' >&2; exit 1; }
# For an object that is missing or damaged, the commands below can carry on without it.
git fsck --full --no-dangling --no-reflogs --no-progress >&2 ||
    { echo 'This clone lacks a part of the history, or it is damaged.' >&2; exit 1; }
work=$(mktemp -d "${TMPDIR:-/tmp}/hotsplice-public.XXXXXXXX")
trap 'rm -rf -- "$work"' EXIT
notice='Not open[ ]source\. See TERMS'

commit=HEAD
[[ $# == 2 ]] || commit=$(git rev-parse --verify "$1^{commit}")
# Every version of every file in the folder, on every branch here. Empty files say nothing.
git log --all "$commit" HEAD --full-history -m --raw --no-renames --no-abbrev --format= -- gui > "$work/history"
empty=$(git hash-object --stdin < /dev/null)
awk -v "empty=$empty" '{ for (i = 3; i < 5; i++) if ($i !~ /^0+$/ && $i != empty) print $i }' "$work/history" | sort -u > "$work/private"

# The lines of the window's code that are long enough to be told apart.
trim='{ gsub(/^[ \t]+|[ \t\r]+$/, "") }'
awk -F '\t' '$2 ~ /\.(rs|tsx?|css|[cm]?js|html|sh|ps1)$/ { split($1, field, " "); print field[3]; print field[4] }' "$work/history" |
    sort -u | join - "$work/private" > "$work/code"
git cat-file --batch='@@file' < "$work/code" | awk "$trim"' length($0) >= 40 && !/SPDX-License-Identifier/' | sort -u > "$work/lines"
# Reads files that each start with a line "@@file NAME", and names the ones with too many of those lines.
copies() {
    awk -v "lines=$work/lines" 'BEGIN { while ((getline line < lines) > 0) private[line] }
        /^@@file / { name = substr($0, 8); next }'"$trim"'
        ($0 in private) && !((name, $0) in seen) { seen[name, $0]; if (++count[name] == 4) print "a changed copy in " name }'
}

if [[ $# == 2 ]]; then
    mkdir "$work/files"
    tar -xzf "$archive" -C "$work/files"
    find "$work/files" -type f > "$work/names"
    [[ -s "$work/names" ]] || { echo 'The archive has no files.' >&2; exit 1; }
    git hash-object --no-filters --stdin-paths < "$work/names" | paste -d ' ' - "$work/names" | sort > "$work/public"
    { (cd "$work/files" && find . -path '*/gui' -o -path '*/gui/*'
       cd "$work/files" && { grep -rlE "$notice" . || [[ $? == 1 ]]; })
      join "$work/private" "$work/public" | cut -d ' ' -f 2-
      while IFS= read -r name; do printf '@@file %s\n' "${name#"$work/files/"}"; cat -- "$name"; echo; done < "$work/names" | copies
    } > "$work/found"
else
    git rev-list --objects "$commit" | sort > "$work/public"
    { git log --full-history -m --format='gui in %h' "$commit" -- gui
      git log --full-history -m --format='the notice in %h' -G"$notice" "$commit"
      join "$work/private" "$work/public"
      git cat-file --batch-check='%(objecttype) %(objectname) %(rest)' < "$work/public" | sed -n 's/^blob //p' |
          git cat-file --batch='@@file %(rest)' | copies
    } > "$work/found"
fi
if [[ -s "$work/found" ]]; then
    { echo 'Do not make this public. It has the source of the window:'; sort -u "$work/found" | head -5; } >&2
    exit 1
fi
echo "${2:-$commit} has no window source."
