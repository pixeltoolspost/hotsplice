#!/bin/bash
# SPDX-License-Identifier: GPL-3.0-only
# Use a disposable 48 MiB filesystem to exercise the kernel's ENOSPC path.
set -euo pipefail
binary="$1"
plan="$2"
work="$3"
mkdir "$work"
mountpoint="$work/mount"
mkdir "$mountpoint"
hdiutil create -size 48m -fs HFS+ -volname MediaPatchFull "$work/media.dmg"
hdiutil attach "$work/media.dmg" -nobrowse -owners off -mountpoint "$mountpoint"
trap 'hdiutil detach "$mountpoint"' EXIT
status=0
"$binary" apply "$plan" "$mountpoint/patched.mov" > "$work/apply.log" 2>&1 || status=$?
cat "$work/apply.log"
test "$status" -eq 1
rg -F "preflight destination free space: No space left on device" "$work/apply.log"
test ! -e "$mountpoint/patched.mov"
if compgen -G "$mountpoint/.media-patch-*.tmp" || compgen -G "$mountpoint/.media-patch-stage-*"; then exit 1; fi
printf 'PASS free-space preflight on mounted 48 MiB volume, no output or orphan\n'

# Free space can be consumed after preflight. Overestimate it in the test so
# that the real mounted volume still exercises cleanup on kernel write ENOSPC.
if [[ "${4:-}" ]]; then
    status=0
    DYLD_INSERT_LIBRARIES="$4" PATCH_TEST_FAULT=space-overestimate \
        "$binary" apply "$plan" "$mountpoint/patched.mov" > "$work/write.log" 2>&1 || status=$?
    cat "$work/write.log"
    test "$status" -eq 1
    rg -F "write: No space left on device" "$work/write.log"
    test ! -e "$mountpoint/patched.mov"
    if compgen -G "$mountpoint/.media-patch-*.tmp" || compgen -G "$mountpoint/.media-patch-stage-*"; then exit 1; fi
    printf 'PASS kernel write ENOSPC on mounted 48 MiB volume, no output or orphan\n'
fi
