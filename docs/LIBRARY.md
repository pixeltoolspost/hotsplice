# CLI integration and C library

Call the CLI with `--json` from a script or link the static C library. Both routes use the same engine and verification rules.

## JSON results

The command prints one JSON result to stdout. It contains `version` (the envelope schema), `status` (the exit code), `result` and `message`. Treat a nonzero process exit or status as a failure. An operation such as donor check, batch or verify can include diagnostic data in `result` even when it fails. Preserve stderr for diagnostics instead of merging it into stdout.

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
| `HOTSPLICE_INSPECT`, `HOTSPLICE_DESCRIBE` | `input` for a supported MOV or PCM WAVE |
| `HOTSPLICE_CHECK_DONOR` | `master`, `patch` |
| `HOTSPLICE_RESOLVE_TIMECODE` | `input`, `position`, `first` for offset magnitude. Set `HOTSPLICE_NEGATIVE_SLATE_OFFSET` when subtracting. |
| `HOTSPLICE_PLAN` | `master`, `patch`, `first`, `end`, `patch_first` |
| `HOTSPLICE_SPLICE` | `master`, `patch`, `position`, `output` |
| `HOTSPLICE_SPLICE_AUDIO` | `master`, `patch`, `output`, optional channel routes in `input`. Use `position` or set `HOTSPLICE_AUDIO_SAMPLE_START` and put the start in `first`. Sample count goes in `end` and the fix offset in `patch_first`. To set a fade, use `audio_fade_samples` with `HOTSPLICE_AUDIO_FADE`. |
| `HOTSPLICE_APPLY`, `HOTSPLICE_VERIFY` | `input` plan, `output` MOV |
| `HOTSPLICE_BATCH` | `input` batch list |

Zero-initialize the request and result and set both structs' size and ABI version. Request strings are borrowed UTF-8. Result strings belong to the library. Copy any text you need and call `hotsplice_result_dispose` before reusing the result.

Callbacks run synchronously on the calling thread. Return nonzero from `should_cancel` to request cancellation. Concurrent calls use separate requests, results, callback state and output paths. Keep the process working directory fixed or use absolute paths.

The library is [GPL-3.0-only](../LICENSE).
