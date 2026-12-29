#!/bin/bash
# SPDX-License-Identifier: GPL-3.0-only
# Run the damaged-input test in parallel parts: damaged_inputs.sh PROGRAM NEW_WORK_DIRECTORY [options]
set -euo pipefail
program=$(cd "$(dirname "$1")" && pwd)/$(basename "$1")
work=$2
shift 2
parts=${DAMAGED_INPUT_PARTS:-6}
mkdir "$work"
work=$(cd "$work" && pwd)
"$(dirname "$0")/damaged_fixtures.sh" "$work/fixtures"
pids=()
for ((i=0; i<parts; ++i)); do
  "$program" "$work/fixtures" "$work/part-$i" --part "$i/$parts" "$@" > "$work/part-$i.log" 2>&1 &
  pids+=($!)
done
failed=0
for pid in "${pids[@]}"; do wait "$pid" || failed=1; done
for ((i=0; i<parts; ++i)); do
  echo "== part $i"
  grep -E 'FAIL|ERROR|runtime error|cases,|accepted|refused|damaged_inputs:' "$work/part-$i.log" || true
done
exit "$failed"
