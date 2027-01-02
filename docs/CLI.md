# CLI reference

Run `hotsplice` with no arguments for a guided fix. It asks for the master, the fix and the position, shows you the edit, and writes nothing until you type `yes`.

```text
hotsplice -i MASTER -patch FIX [-at POSITION] OUTPUT
hotsplice -i MASTER -patch FIX --in POSITION (--out POSITION | --duration COUNT) [--source-in POSITION] OUTPUT
hotsplice -i MASTER -audio FIX [-map-a ROUTE] [-at POSITION | -at-sample SAMPLE] [-from-sample SAMPLE] [-samples COUNT] [--fade SAMPLES] OUTPUT
hotsplice splice-many MASTER FIXES.json OUTPUT
hotsplice describe INPUT [--expect-codec NAME] [--expect-rate RATE] [--expect-raster NAME]
hotsplice inspect INPUT
hotsplice check-donor MASTER FIX
hotsplice timecode INPUT LABEL [--slate-offset FRAMES]
hotsplice plan MASTER FIX FIRST END FIX_FIRST
hotsplice plan MASTER FIX --in POSITION (--out POSITION | --duration COUNT) [--source-in POSITION]
hotsplice plan-many MASTER FIXES.json
hotsplice apply PLAN OUTPUT
hotsplice verify PLAN OUTPUT
hotsplice batch LIST.json
hotsplice about
hotsplice help [COMMAND | shorthand]
```

Some messages and commands call your fix the donor or patch. The output is always a new file in an existing folder. Hot/Splice never replaces a file. If a file name starts with a dash, put `./` in front of it.

## Commands

| Command | Other names | What it does |
| --- | --- | --- |
| `splice` | `patch`, `overwrite`, `drop-in` | Replaces pictures. You can leave the name out and start with `-i`. |
| `audio` | `punch-in` | Replaces PCM sound. You can leave the name out and start with `-i`. |
| `splice-many` | | Makes 2 to 32 fixes from a list and writes one new master. MOV only. |
| `describe` | `desc` | Shows a movie's format, timecode, camera details and tracks |
| `inspect` | | Shows the same summary. With `--json` or `--verbose`, adds the checksum and technical details. |
| `check-donor` | `check` | Checks that a fix matches the master |
| `timecode` | `tc` | Finds the frame for a timecode |
| `plan` | | Prints a picture plan that you can save and read before writing |
| `plan-many` | | Prints one plan for 2 to 32 fixes. MOV only. |
| `apply` | | Writes and checks a new movie from a saved plan |
| `verify` | | Checks an existing movie against its plan |
| `batch` | | Makes one picture fix to each of several masters |
| `about`, `--version` | | Shows the version and the license notice. `about` adds links. |
| `help` | `--help`, `-h` | Shows help, or help for one command |

## Options

| Option | Works with | What it does |
| --- | --- | --- |
| `-i FILE` | `splice`, `audio` | The master |
| `-patch FILE` | `splice` | The picture fix |
| `-audio FILE` | `audio` | The sound fix, a PCM WAV or MOV |
| `-at`, `--at` | `splice`, `audio` | Where the fix starts, as a frame or timecode. For sound, `bext` uses the time in a Broadcast WAVE. A picture fix as long as the master starts at frame 0 if you leave this out. |
| `--in`, `--mark-in`, `--record-in` | `splice`, `plan` | First master frame to replace |
| `--out`, `--mark-out`, `--record-out` | `splice`, `plan` | Last master frame to replace |
| `--duration`, `--dur` | `splice`, `plan` | Number of frames to replace, in place of `--out` |
| `--source-in`, `--donor-in` | `splice`, `plan` | First frame of the fix to use |
| `--track V1` | `splice`, `plan` | Names the picture track. There's only one. |
| `-at-sample N` | `audio` | First master sample to replace, counting from 0 |
| `-from-sample N` | `audio` | First sample of the fix to use, counting from 0 |
| `-samples N` | `audio` | Number of samples to replace |
| `-map-a`, `--map` | `audio` | Which channels go where, master on the left |
| `--fade SAMPLES` | `audio` | Blends both edges of an integer PCM fix. `-xfade-samples` is the older name. |
| `--slate-offset FRAMES` | `timecode` | Moves the result later, or earlier with a minus sign |
| `--expect-codec`, `--expect-rate`, `--expect-raster` | `describe` | Refuses a movie that doesn't match your [delivery notes](SHORTHAND.md#assistant-editors-and-conform) |
| `--pse-not-tested` | `splice`, `plan`, `plan-many`, `splice-many`, `batch` | Marks the existing UK DPP MXF PSE result Not tested on a picture repair. A saved plan carries this setting into apply and verify. |
| `--dry-run` | `splice`, `splice-many`, `audio`, `apply`, `batch` | Shows the edit without writing anything |
| `--full-decode` | `splice`, `splice-many`, `audio`, `apply`, `verify`, `batch` | Compares every picture, not only the fix and the pictures beside it. Not available for H.264, H.265, XDCAM, D-10/IMX, AVC-Intra or JPEG 2000. |
| `--picture-check DECODER` | `splice`, `splice-many`, `apply`, `verify`, `batch` | For H.264, H.265, XDCAM, D-10/IMX, AVC-Intra and JPEG 2000. Compares every picture with [a decoder on your computer](VERIFICATION.md#check-the-pictures-with-another-decoder): `apple`, `ffmpeg` or the path to an FFmpeg program. `apple` doesn't read MXF. Required for [D-10/IMX](MXF.md#d-10-picture-and-sound) and [UHD AVC](MXF.md#uhd-avc-intra-and-xavc-i) picture repairs and verification. |
| `--all-levels` | `plan`, `plan-many`, `splice`, `splice-many`, `apply`, `batch` | Examines every inserted picture for levels on supported decoded formats. Fixes of 100 frames or fewer already get this check. |
| `--archive PLAN_SHA256 OUTPUT_SHA256` | `verify` | Checks restored or moved copies using the saved plan and output checksums and the source sizes and checksums in the plan. |
| `--source-map MAP.json` | `verify --archive` | Maps exact source paths in the saved plan to restored paths. |
| `--accept-levels` | `splice`, `splice-many`, `apply` | Keeps a picture fix whose [levels look wrong](MATCH-YOUR-EXPORT.md#data-levels) |
| `--progress` | Writes and checks | Shows how far along it is and, when known, the time left |
| `--verbose` | All | Shows technical details |
| `--json` | All | Prints a result a script can read |

If the levels of a picture fix look wrong, `splice`, `splice-many` and `apply` stop before writing. In a terminal, Hot/Splice asks if you want to keep them. Elsewhere, add `--accept-levels` once you've checked the picture. A batch can't accept them.

The output name for an MXF master should end in `.mxf`. See [Formats](FORMATS.md) and [MXF](MXF.md).

## Inspect and check a donor

`describe` and the preview show the camera and color details stored in the master. Anything they can't find is listed after "Not present". The new movie keeps the master's metadata as stored. In JSON, these fields are under `master_metadata`.

After a repair, Hot/Splice reminds you that earlier QC results and any sidecar checksum no longer describe the new file. With `--json`, the message is in the top-level `repair_notice` field. If a batch stops after publishing some outputs, the notice still applies to those files.

Plain `inspect` prints a summary even when piped or redirected. Use `hotsplice --json inspect master.mov` for a structured result with the checksum, or `hotsplice --verbose inspect master.mov` for raw inspection JSON. `describe` shows the picture settings, visible frame count, start timecode if available, and retained tracks. In JSON mode it also identifies caption or subtitle tracks and HDR signaling when detected.

`check-donor` compares the two files and reports the range of possible starts for the whole donor. JSON includes the master's render settings when available and a reason code on refusal. Use `plan` to check your exact selected range.

For ProRes MOV, `inspect`, `describe` and `check-donor` warn when specified color primaries, transfer or matrix tags disagree with the picture headers in the same file. The JSON `color_warnings` array contains the same messages. These warnings are advisory. Donor compatibility still compares the two files' settings.

For an H.264, H.265 or XDCAM master, `inspect` lists `cut_points`, the frames where a fix can start, and `longest_group_frames`. A fix ends just before another cut point or runs to the end of the master. If `range_end_points` is listed too, end just before one of those instead. `check-donor` lists `usable_start_frames`, the starts that work for the whole fix. If every frame works, both report `every_frame_is_a_cut_point` instead. See [H.264 and H.265](FORMATS.md#h264-and-h265) and [XDCAM](MXF.md#xdcam).

## Positions and timecode

You can also type [editor shorthand](SHORTHAND.md), such as keypad timecode, In and Out marks, and speaker names for sound.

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

The left side of `-map-a` names the master track and channel. The right side names the fix track and channel. Tracks and channels count from 1. Sample positions count from 0. At 48 kHz, sample 48000 is one second in. Timecode examples assume the linked master clock covers the selected position. Without timecode, use `-at 72` for picture frame 72 or `-at-sample 48000` for audio sample 48000. Both count from zero. Use `-at bext` only with a Broadcast WAVE time reference and a matching linked master clock. In PCM previews and receipts, a picture frame starts at its nearest sample boundary. The last affected timecode labels the final included sample.

You can omit `-map-a` if each file has one matching audio track. For stereo dialogue on master track 2, use `-map-a 2.1-2=1.1-2`. The `-from-sample` option sets the fix offset, `-samples` sets the length and `--fade` blends the edges for integer PCM. Run `hotsplice audio --help` for options.

Match the sample rate, bit depth and integer or float format. The default is a hard cut. Hot/Splice checks the new audio against the fix and checks the untouched audio and pictures against the master. See the [working examples](EXAMPLES.md#replace-part-of-a-dialogue-stem).

For [sound-only repair with unsupported AVC picture](MXF.md#sound-only-repair-with-unsupported-avc-picture), the JSON preview and result report `verification: "retained-bytes"`. The write verifies byte identity outside the routed PCM and reports zero decoded frames.

The audio repair checks the selected master and fix channels for SMPTE ST 337 burst preambles, including Dolby E. It scans integer PCM in MOV, MXF and WAVE for 16-, 20- and 24-bit burst words, including left-aligned words in wider samples. It checks sequential words on a channel, neighboring channels in one track, and the shared samples of aligned neighboring mono tracks even if their lengths differ. For MOV, it checks both orders of a split mono pair. If it finds a preamble, it refuses repairs on the affected carrier even outside the detected burst, since it cannot establish safe cuts or channel routing. The check cannot detect every carrier, including damaged preambles, nonadjacent channel pairs or other packings. It does not decode or validate the payload.

## Plan, apply and verify

Use a fresh plan filename so redirection leaves earlier plans intact. In Bash or Zsh, save the plan and read it first.

```sh
hotsplice plan master.mov fix.mov 72 96 0 > patch.json && cat patch.json
```

Once the range looks right, write and verify a new file.

```sh
hotsplice apply patch.json reviewed.mov && hotsplice verify --full-decode patch.json reviewed.mov
```

`FIRST` is included, `END` is excluded, and `DONOR_FIRST` is the first donor frame. All three are numeric frame indices. When the master has a matching clock, the plan can include labels for the affected range. Redirect plain `plan` output to a new file or save the [JSON envelope's plan text](LIBRARY.md#json-results). Keep the canonical text intact. Plans and fix lists can be UTF-8, or UTF-16 with a byte order mark, which is how Windows PowerShell 5.1 saves them. On Windows, a redirected plan has its accented letters written as `\u` codes.

`apply` writes and checks a new movie. `verify` checks an existing movie without changing it. Either command accepts `--full-decode` before the two paths.

If the levels of a picture fix look wrong, `splice`, `splice-many` and `apply` stop before writing. In a terminal, Hot/Splice asks if you want to keep them. Elsewhere, add `--accept-levels` once you've checked the picture. See [data levels](MATCH-YOUR-EXPORT.md#data-levels).

Use `plan --all-levels` or `plan-many --all-levels` to check a long fix during planning. D-10/IMX and UHD AVC report unchecked levels even when FFmpeg verifies every output picture. Pass `--all-levels` again at `apply` to run the same check before writing. The plan text stays the same. With `--json`, planning puts coverage in `findings.levels_check`. A preview, write or levels refusal puts it in `result.levels_check`. A batch reports completed jobs under `result.jobs` and the levels refusal under `result.failed_result`. Coverage is `all`, `sample` or `none`, with `checked` and `inserted` picture counts. See [archive verification](VERIFICATION.md#verify-restored-archive-copies) for copying or relocating the finished movie and its sources.

For a UK DPP MXF picture repair, use `--pse-not-tested` when making the plan or running a direct splice to mark the existing PSE result **Not tested** in the new file. The guided workflow offers the same choice. The default preserves the original declaration. Hot/Splice never runs a PSE test. Run one on the repaired programme in either case.

## Several fixes to one master

New to fix lists? [This guide](FIX-LISTS.md) builds one from a page of QC notes. This section is the full reference.

Save a JSON array of 2 to 32 edits as `repairs.json`. Relative paths start from the folder where you run Hot/Splice. You name the master once, on the command line.

```json
[
  {"kind":"picture","donor":"picture-a.mov","first":72,"end":84,"donor_first":0},
  {"kind":"picture","donor":"picture-b.mov","first":"01:00:08:00","end":"01:00:08:12","donor_first":0},
  {"kind":"audio","donor":"dialogue.wav","at_sample":144000,"donor_first":0,"samples":48000,"map":"1.2=1.1"}
]
```

Picture positions accept zero-based displayed frame indices or [editor positions](SHORTHAND.md) on the corresponding file's clock. `end` is exclusive. PCM indices count zero-based sample frames. Use `at_sample` for an exact PCM start or `at` to place it from a picture position. Use `map` with the same destination=source syntax as `-map-a`. Each PCM fix is a hard cut. Every fix has to be in a [supported format](FORMATS.md). Repair ranges can touch. Two picture fixes cannot share a frame, and two PCM fixes cannot target the same channel at the same sample. PCM fixes can cover the same time on different channels.

```sh
hotsplice splice-many --dry-run master.mov repairs.json corrected.mov
hotsplice plan-many master.mov repairs.json > repairs.plan.json
hotsplice apply repairs.plan.json corrected.mov
hotsplice verify repairs.plan.json corrected.mov
```

Use `splice-many master.mov repairs.json corrected.mov` to validate and apply a fix list directly. All fixes are checked before media writing starts. Hot/Splice writes one new movie, compares it with the master and every fix, and gives it the final name after it passes. `--full-decode` also checks every decoded picture. If you cancel before then, the unfinished file is removed. If the drive fails just after the file gets its final name, Hot/Splice tells you. Check that file with `verify` before you use it. Keep the saved plan, original master and donors for later verification. Fix lists and saved plans are limited to 64 KiB.

## Batch

A batch puts one picture fix into each of several masters, or makes several versions of one. Save this as `batch.json` in the folder with your files. It uses the files from the [quick start](QUICK-START.md#try-it-without-your-own-footage). Relative paths start from the folder you're in, and all four values need quotes.

```json
[
  {"master": "master.mov", "patch": "fix.mov", "at": "72", "output": "batch-a.mov"},
  {"master": "master.mov", "patch": "fix.mov", "at": "120", "output": "batch-b.mov"}
]
```

```sh
hotsplice --json batch batch.json
```

Jobs run in order. The first failure stops the batch and leaves previously published movies available. Hot/Splice tells you which job failed and how many finished before it. In JSON, `failed_index` counts from zero.

## Output and exit codes

A successful repair or saved-plan verification reports the file's MD5. The JSON field is `result.output_md5`, or `result.jobs[].output_md5` for a batch. Use this checksum for the repaired file's delivery paperwork. An existing sidecar checksum still describes the original file.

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
