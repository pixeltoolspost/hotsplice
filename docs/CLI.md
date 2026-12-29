# CLI reference

```text
hotsplice --help
hotsplice inspect INPUT
hotsplice describe INPUT
hotsplice check-donor MASTER DONOR
hotsplice timecode INPUT LABEL [--slate-offset FRAMES]
hotsplice -i MASTER -patch DONOR -at POSITION [--full-decode] OUTPUT
hotsplice -i MASTER -audio DONOR [-map-a ROUTE] [-at POSITION | -at-sample SAMPLE] OUTPUT
hotsplice plan MASTER DONOR FIRST END DONOR_FIRST
hotsplice apply [--full-decode] PLAN OUTPUT
hotsplice verify [--full-decode] PLAN OUTPUT
hotsplice batch [--full-decode] LIST.json
```

The commands call your fix the donor or patch. Run `hotsplice` with no arguments for a guided repair. Use `--dry-run` with `splice`, `audio`, `apply` or `batch` to preview without writing the output movie. For writes, use a fresh output path in an existing folder.

## Inspect and check a donor

Plain `inspect` prints a summary even when piped or redirected. Use `hotsplice --json inspect master.mov` for a structured result with the checksum, or `hotsplice --verbose inspect master.mov` for raw inspection JSON. `describe` shows the picture settings, visible frame count, start timecode if available, and retained tracks. In JSON mode it also identifies caption or subtitle tracks and HDR signaling when detected.

`check-donor` compares the two files and reports the range of possible starts for the whole donor. JSON includes the master's render settings when available and a reason code on refusal. Use `plan` to check your exact selected range.

## Positions and timecode

Frame indices start at zero on the first displayed picture. The direct splice accepts either an index or an absolute label covered by the master's linked picture clock. It uses the whole displayed patch. Use `HH:MM:SS:FF` for non-drop and quote labels such as `'01:00:03;00'` for drop-frame. At 100 fps or higher use three frame digits. Use an index if the clock is missing or does not cover the position.

```sh
hotsplice timecode master.mov 01:00:03:00 --slate-offset -2
hotsplice -i master.mov -patch fix.mov -at 72 --full-decode direct-full.mov
```

The offset is in frames. A positive offset moves the result later. In the quick-start example the offset above resolves frame 72 to 70.

## Replace PCM audio

```sh
hotsplice -i master.mov -audio dialogue.wav -map-a 1.1=1.1 -at-sample 48000 dialogue-fixed.mov
```

The left side of `-map-a` names the master track and channel. The right side names the fix track and channel. Tracks and channels count from 1. Sample positions count from 0. At 48 kHz, sample 48000 is one second in. Timecode examples assume the linked master clock covers the selected position. Without timecode, use `-at 72` for picture frame 72 or `-at-sample 48000` for audio sample 48000. Both count from zero. Use `-at bext` only with a Broadcast WAVE time reference and a matching linked master clock.

You can omit `-map-a` if each file has one matching audio track. For stereo dialogue on master track 2, use `-map-a 2.1-2=1.1-2`. The `-from-sample` option sets the fix offset, `-samples` sets the length and `--fade` blends the edges for integer PCM. Run `hotsplice audio --help` for options.

Match the sample rate, bit depth and integer or float format. The default is a hard cut. Hot/Splice checks the new audio against the fix and checks the untouched audio and pictures against the master. See the [working examples](EXAMPLES.md#replace-part-of-a-dialogue-stem).

## Plan, apply and verify

Use a fresh plan filename so redirection leaves earlier plans intact. In Bash or Zsh, save the plan and read it first.

```sh
hotsplice plan master.mov fix.mov 72 96 0 > patch.json && cat patch.json
```

Once the range looks right, write and verify a new file.

```sh
hotsplice apply patch.json reviewed.mov && hotsplice verify --full-decode patch.json reviewed.mov
```

`FIRST` is included, `END` is excluded, and `DONOR_FIRST` is the first donor frame. All three are numeric frame indices. When the master has a matching clock, the plan can include labels for the affected range. Redirect plain `plan` output to a new file or save the [JSON envelope's plan text](LIBRARY.md#json-results). Keep the canonical text intact. For Windows PowerShell, see the [plan command in the quick start](QUICK-START.md#review-a-picture-plan-by-hand).

`apply` writes and checks a new movie. `verify` checks an existing movie without changing it. Either command accepts `--full-decode` before the two paths.

## Batch

Save this as `fixes.json` in the practice folder. Relative paths are resolved from the current working directory and all four field values are strings.

```json
[
  {"master": "master.mov", "patch": "fix.mov", "at": "72", "output": "batch-a.mov"},
  {"master": "master.mov", "patch": "fix.mov", "at": "120", "output": "batch-b.mov"}
]
```

```sh
hotsplice --json batch fixes.json
```

Jobs run in order. The first failure stops the batch and leaves previously published movies available. JSON reports the count completed and, when a job fails, its zero-based index.

## Output and exit codes

Add `--json` if a script needs to read the [result](LIBRARY.md#json-results). Add `--progress` to show how far along a splice, check or batch is and, when available, how long it has left. Standard output carries the JSON result. Standard error carries progress and diagnostics.

| Status | Plain CLI | JSON CLI and C library |
| --- | --- | --- |
| 0 | Success | Success |
| 1 | Operation failed | |
| 2 | Invalid arguments | Invalid arguments |
| 3 | | Input rejected |
| 4 | | Destination already exists |
| 5 | | Verification failed |
| 6 | | Cancelled |
| 7 | | I/O error |
| 8 | | Internal error |
| 130 | Interrupted with Ctrl+C | |
