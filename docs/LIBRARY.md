# CLI integration and C library

Call the CLI with `--json` from a script or link the static C library. Both routes use the same engine and verification rules.

## JSON results

The command prints one JSON result to stdout. It contains `version` (the envelope schema), `status` (the exit code), `result` and `message`. Treat a nonzero process exit or status as a failure. An operation such as donor check, batch or verify can include diagnostic data in `result` even when it fails. Preserve stderr for diagnostics instead of merging it into stdout.

Successful repairs and saved-plan verification include the lowercase hexadecimal MD5 of the verified file in `result.output_md5`. Batch receipts include it in each completed job. Previews have no output checksum.

If the levels of a picture fix look wrong, a preview has `levels_warning` and `"levels_accepted": false` in `result`. A write returns status 3 with the same fields and creates no file. A plan still returns status 0, with the warning in `message`. `levels_note` carries advice that doesn't stop the write. Show the warning to a person. After they accept it, use `--accept-levels`, or `HOTSPLICE_ACCEPT_LEVELS` in the C library. A batch refuses the flag. See [data levels](MATCH-YOUR-EXPORT.md#data-levels).

For planning, `findings.levels_check` gives the count examined and the number of inserted pictures. For previews, writes and levels refusals, look under `result.levels_check`. Archive verification reports the copy's size and full checksum and the resolved source paths in `result.archive_verification`.

After a successful JSON plan, save the `plan_text` string as-is. That's the text `apply` and `verify` expect. This example uses `jq` and creates a new plan file.

```sh
hotsplice --json plan master.mov fix.mov 72 96 0 > plan-envelope.json &&
jq -er .plan_text plan-envelope.json > json-patch.json
```

On stderr the CLI emits newline-delimited progress events in JSON mode. Parse events independently of any diagnostics. Each event gives the phase and job index and count. With `--progress`, write and verify events can also carry percentages and a time estimate. Ctrl+C requests cooperative cancellation. An output already published stays available.

The source includes a [TypeScript example](../examples/splice.ts) that reads the result and progress. From the source checkout, substitute the paths to your installed executable and practice files. The example below uses the macOS install folder from the install guide and expects the three media paths to be in the current directory.

```sh
node --experimental-strip-types examples/splice.ts out/install-macos/bin/hotsplice master.mov fix.mov 72 node-output.mov
```

## Link the C library

The installed SDK exposes the [C header](../include/hotsplice.h) and the CMake target `Hotsplice::engine`. Use `find_package(Hotsplice CONFIG REQUIRED)` in a project with C++ enabled for runtime linkage. Point `CMAKE_PREFIX_PATH` at your install prefix. Build and run the bundled [C example](../examples/splice.c) with the macOS prefix:

```sh
cmake -S examples -B out/c-example -DCMAKE_PREFIX_PATH="$PWD/out/install-macos"
cmake --build out/c-example
out/c-example/splice_c master.mov fix.mov 72 c-output.mov
```

| Operation | Request fields |
| --- | --- |
| `HOTSPLICE_INSPECT`, `HOTSPLICE_DESCRIBE` | `input` for a supported MOV, MXF or PCM WAVE |
| `HOTSPLICE_CHECK_DONOR` | `master`, `patch` |
| `HOTSPLICE_RESOLVE_TIMECODE` | `input`, `position`, `first` for offset magnitude. Set `HOTSPLICE_NEGATIVE_SLATE_OFFSET` when subtracting. |
| `HOTSPLICE_PLAN` | `master`, `patch`, `first`, `end`, `patch_first` |
| `HOTSPLICE_SPLICE` | `master`, `patch`, `position`, `output` |
| `HOTSPLICE_SPLICE_AUDIO` | `master`, `patch`, `output`, optional channel routes in `input`. Use `position` or set `HOTSPLICE_AUDIO_SAMPLE_START` and put the start in `first`. Sample count goes in `end` and the fix offset in `patch_first`. To set a fade, use `audio_fade_samples` with `HOTSPLICE_AUDIO_FADE`. |
| `HOTSPLICE_APPLY`, `HOTSPLICE_VERIFY` | `input` plan, `output` MOV or MXF |
| `HOTSPLICE_BATCH` | `input` batch list |

For H.264 and H.265, set `HOTSPLICE_PICTURE_CHECK` and `picture_check` to have [another decoder](VERIFICATION.md#check-the-pictures-with-another-decoder) compare every picture. Use `apple`, `ffmpeg` or the path to an FFmpeg program, which Hot/Splice then runs.

Set `HOTSPLICE_ALL_LEVELS` for picture planning or writing to check every inserted picture when an internal decoder is available. For archive verification only, set `HOTSPLICE_ARCHIVE_VERIFY` on a `HOTSPLICE_VERIFY` request. Supply the saved plan and output SHA-256 checksums in `master` and `patch` respectively. Set `position` to the optional JSON source-map path. The `input` and `output` fields keep their usual meaning.

Zero-initialize the request and result and set both structs' size and ABI version. Request strings are borrowed UTF-8. Result strings belong to the library. Copy any text you need and call `hotsplice_result_dispose` before reusing the result.

Callbacks run synchronously on the calling thread. Return nonzero from `should_cancel` to request cancellation. Concurrent calls use separate requests, results, callback state and output paths. Keep the process working directory fixed or use absolute paths.

The library is [GPL-3.0-only](../LICENSE) and comes without warranty. The [notice](../NOTICE) covers codecs, patents and trademarks.

## Several fixes from another program

For a subprocess integration, call `hotsplice --json plan-many MASTER FIXES.json` with the
[fix list schema](CLI.md#several-fixes-to-one-master). Save the returned `plan_text` exactly.
Show each resolved edit from `result.edits`, including its donor, picture range or PCM sample
range and channel routes, and the intended output path. Obtain approval for the exact plan,
output and verification mode. Use `hotsplice --json apply --dry-run PLAN OUTPUT` for a
destination-aware preview. After approval, call `hotsplice --json --progress apply PLAN OUTPUT`.
To check a finished movie, call `hotsplice --json --progress verify PLAN OUTPUT`. An exit status
of zero plus `result.media_verified` confirms verification. Keep the original inputs available
for both calls. Use the saved plan even if the editable fix list changes afterward.

The C ABI offers `HOTSPLICE_PLAN_MANY` and `HOTSPLICE_SPLICE_MANY` with the existing
`hotsplice_request_v1` layout. Set `master` and `input` (the fix-list path, or the UTF-8 JSON
array with `HOTSPLICE_PLAN_TEXT`). Set `output` for `HOTSPLICE_SPLICE_MANY`. Plan creation
returns the canonical version 4 JSON in `hotsplice_result_v1.json`. Existing
`HOTSPLICE_APPLY` and `HOTSPLICE_VERIFY` accept the saved version 4 plan path.
For approved workflows, pass the previewed plan into the existing apply operation.
Release results with `hotsplice_result_dispose`. No request layout change is required.
