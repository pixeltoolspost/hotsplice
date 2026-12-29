# CLI reference

```text
hotsplice --help
hotsplice inspect INPUT
hotsplice describe INPUT
hotsplice check-donor MASTER DONOR
hotsplice timecode INPUT LABEL [--slate-offset FRAMES]
hotsplice -i MASTER -patch DONOR -at POSITION [--full-decode] [--accept-levels] OUTPUT
hotsplice -i MASTER -audio DONOR [-map-a ROUTE] [-at POSITION | -at-sample SAMPLE] OUTPUT
hotsplice plan MASTER DONOR FIRST END DONOR_FIRST
hotsplice apply [--full-decode] [--accept-levels] PLAN OUTPUT
hotsplice verify [--full-decode] PLAN OUTPUT
hotsplice batch [--full-decode] LIST.json
```

The commands call your fix the donor or patch. Run `hotsplice` with no arguments for a guided repair. Use `--dry-run` with `splice`, `audio`, `apply` or `batch` to preview without writing the output movie. For writes, use a fresh output path in an existing folder.

## Inspect and check a donor

`describe` and the repair preview report recognized camera and color metadata
from the master. JSON exposes these fields under `master_metadata`. The preview
lists a field after “Not present” when the source supplies no recognized value
for it. The output keeps the master's metadata as stored.


Plain `inspect` prints a summary even when piped or redirected. Use `hotsplice --json inspect master.mov` for a structured result with the checksum, or `hotsplice --verbose inspect master.mov` for raw inspection JSON. `describe` shows the picture settings, visible frame count, start timecode if available, and retained tracks. In JSON mode it also identifies caption or subtitle tracks and HDR signaling when detected.

`check-donor` compares the two files and reports the range of possible starts for the whole donor. JSON includes the master's render settings when available and a reason code on refusal. Use `plan` to check your exact selected range.

## Positions and timecode

Use the [editor shorthand reference](SHORTHAND.md) for keypad timecode, relative offsets, inclusive marks, and named audio routes.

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

If the levels of a picture fix look wrong, `splice`, `splice-many` and `apply` stop before writing. In a terminal, Hot/Splice asks if you want to keep them. Elsewhere, add `--accept-levels` once you've checked the picture. See [data levels](MATCH-YOUR-EXPORT.md#data-levels).

## Several fixes to one master

Save a JSON array of 2 to 32 edits as `repairs.json`. Resolve relative paths from the directory where you run Hot/Splice. The master is supplied once on the command line.

```json
[
  {"kind":"picture","donor":"picture-a.mov","first":72,"end":84,"donor_first":0},
  {"kind":"picture","donor":"picture-b.mov","first":"01:00:08:00","end":"01:00:08:12","donor_first":0},
  {"kind":"audio","donor":"dialogue.wav","at_sample":144000,"donor_first":0,"samples":48000,"map":"1.2=1.1"}
]
```

Picture positions accept zero-based displayed frame indices or [editor positions](SHORTHAND.md) on the corresponding file's clock. `end` is exclusive. PCM indices count zero-based sample frames. Use `at_sample` for an exact PCM start or `at` to place it from a picture position. Use `map` with the same destination=source syntax as `-map-a`. Each PCM fix is a hard cut. Select separately qualified picture and PCM profiles as described in [Formats](FORMATS.md). Repair ranges can touch. Two picture fixes cannot share a frame, and two PCM fixes cannot target the same channel at the same sample. PCM fixes can cover the same time on different channels.

```sh
hotsplice splice-many --dry-run master.mov repairs.json corrected.mov
hotsplice plan-many master.mov repairs.json > repairs.plan.json
hotsplice apply repairs.plan.json corrected.mov
hotsplice verify repairs.plan.json corrected.mov
```

Use `splice-many master.mov repairs.json corrected.mov` to validate and apply a fix list directly. All fixes are checked before media writing starts. Hot/Splice streams one new candidate, compares the repaired samples and retained media to the original inputs, checks the movie identity and verifies the pictures. The final filename appears after verification. `--full-decode` also checks every decoded picture. Cancellation before publication discards the candidate. If storage fails after the verified file receives its final name, Hot/Splice reports the publication error. Check the file with the saved plan before using it. Keep the saved plan, original master and donors for later verification. Fix lists and saved plans are limited to 64 KiB.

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
