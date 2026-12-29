# MOV conformance checks

Run conformance on a repaired MOV before judging it against a delivery specification.
Use the original master, edited output and known source ranges. Keep the original
donors available. The check streams inputs read-only, records observations from
independent readers and flags changes outside the declared repair.

## Run a matrix

The matrix is a JSON array of named pairs. Each pair has `master`, `output`,
`source` (the provenance label) and `operation`. Put picture ranges in `picture`
with `donor`, `first`, `end` and `source_first`. These positions are displayed
zero-based frames with an exclusive end. Put PCM channel ranges in `audio` with
`donor`, `track`, `channel`, `source_track`, `source_channel`, `first`,
`end`, `source_first` and optional `fade`. Track and channel numbers start at
one. PCM ranges are zero-based sample frames with an exclusive end. Select
`native_export` for a pair to test macOS passthrough export and re-open.

```sh
swiftc -parse-as-library -O tests/qc_avfoundation.swift -o /path/to/evidence/avfoundation-qc
python3 tests/qc_mov.py pairs.json /path/to/evidence/observations.ndjson \
  --avfoundation /path/to/evidence/avfoundation-qc \
  --mediainfo-library /Applications/MediaInfo.app/Contents/Resources/libmediainfo.dylib
```

The runner requires FFprobe and FFmpeg. It detects ExifTool on PATH and uses
the existing MediaInfo library and AVFoundation probe when supplied. The tool
record in the report identifies which readers were available. FFmpeg decodes
every picture and audio track and matches displayed picture hashes at and away
from both joins. FFprobe checks stored picture packets, packet timing, stream
descriptors, timecode, cover art and non-picture tracks. For PCM repairs an independent
sample-word check verifies the declared map, byte-order conversion, fades and
untouched samples. The atom check compares the retained movie and track payloads,
including color tags, mastering display and content light metadata, clean
aperture, pixel aspect, field order, language, handler names, edit lists, timecode,
channel descriptions and other descriptive atoms. A matching native-reader
decode refusal appears as a coverage limit with the specific track and error.
On the tested macOS 26.7.1 build, stock AVFoundation reported `Cannot Decode`
for both sides of the DNxHD, DNxHR and CineForm pairs while FFmpeg decoded them.
A successful passthrough export measures container support. Check playback for
these codecs in the intended editor and recipient's reader.

Use `tests/qc_matrix.py` to collect the fixture roots retained by the timing,
broadcast, DNx, CineForm, ProRes and PCM qualification suites. The input directory
contains `timing`, `broadcast-fixtures`, `broadcast-verified`, `dnx`, `cineform`,
`pcm-passthrough`, `metadata`, `prores-committed`, `receipt-check-proof` and
`audio` from those runs. To produce additional cases from those fixtures, supply
the CLI binary and an empty destination path.

```sh
python3 tests/qc_matrix.py /path/to/qualification-evidence /path/to/new-matrix.json \
  --with-controls --generate-many /path/to/hotsplice /path/to/new-output-dir
```

## Expected differences

A picture rewrap regenerates chunk offsets, video sample sizes and the associated
atom lengths. It uses a 64-bit chunk offset table and a fresh media header.
Top-level `free` and `wide` padding can disappear, and an unchanged file-level
metadata atom can move. Fast-start placement, brand, retained atom payloads,
sample order and packet timing are checked. A native reader can choose a different
timescale for an identical rational duration. The native comparison checks the
rational time and keeps both representations in the report. PCM-only repair preserves the physical
container layout. Measured encoded bitrate and byte counts can change with
replacement picture packets. The report keeps structural observations available
for an operator whose delivery specification constrains those fields.

## ProRes and PCM raster matrix

The Mac Studio matrix applies a mixed picture-and-PCM repair and a PCM-only
repair on each five-frame master. It decodes the retained and repaired
pictures, checks the selected PCM sample words, and compares QuickTime
geometry, timing and sample descriptions. The AVFoundation probe checks
native decode and reopens a passthrough export.

| Rasters | Tested scan and geometry |
| --- | --- |
| 720 × 480 | Progressive, anamorphic pixel aspect and clean aperture |
| 720 × 486 | Top field first, anamorphic pixel aspect and clean aperture |
| 720 × 576 | Bottom field first, anamorphic pixel aspect and clean aperture |
| 960 × 540 and 1280 × 720 | Progressive |
| 1920 × 1080 | Progressive and top field first |
| 2048 × 1080, 3840 × 2160 and 4096 × 2160 | Progressive |
| 7680 × 4320 UHD and 8192 × 4320 DCI | Progressive, ProRes 422 HQ and 4444 XQ respectively |

Generate the matrix with `tests/qc_raster.py HOTSPLICE NEW_DIRECTORY` and
pass its `matrix.json` to the conformance runner above. The generator
records elapsed time, peak resident memory on macOS, and file sizes.
`tests/qc_large_mov.py` exercises picture and PCM offsets beyond 4 GiB.
It also tests refusal of a picture larger than 1 GiB and metadata larger
than 256 MiB. Both 8K rasters run through the official SDK with
`agent/tests/agent_raster.py`.

The companion budgets 4 hours for inspect, 10 minutes for describe and donor
checks, 24 hours for planning jobs and 6 hours for apply or verify jobs.
Planning and write jobs return a job ID so clients can poll rather than
holding the tool call open during processing. These are time budgets, not
media duration limits. The 8K metrics describe five-frame fixtures.
Measure your intended duration, codec profile and media storage for a
long-form delivery estimate.

## Camera and color metadata

`tests/metadata.py` exercises known camera keys, multiple model labels, lens,
scene, take, reel, inline vendor payloads, linked timecode and its reel name,
and visible versus opaque tag values. It also covers separate encoded and MOV
color tags, explicit range, HDR mastering display and content light, and
embedded ICC profiles. The reader compares raw metadata atoms independently
of the preview and checks that a damaged camera value, color range or reel
name is rejected by verification. Pass the optional fourth argument as a path
to a local ICC profile to exercise `prof` and `rICC` preservation. The
independent QC runner can also validate its `metadata-matrix.json` output.

## Inherited master findings

Hot/Splice reports a master timecode track that is unlinked, disagrees with the
picture clock, or covers only part of the displayed picture. Compare the
`master_timecode_warning` field in JSON plan and preview output or read the
warning in the terminal and approval preview. The repair preserves the
master's timecode track and its original timing. An unsupported or malformed
master that fails container validation is refused before writing.

If the master and donors pass the intended delivery checks, a new file-level
QC failure in the repaired export blocks release. Keep the original input QC
reports and identify the check and the affected file in the output report. The
independent repair matrix measures the checks described here. It cannot stand
in for a recipient's delivery profile.

## Delivery acceptance

A passing matrix supports the named inputs, tools and operations on that machine.
The published limits permit a range of raster and exact-rate combinations, and
the fixture matrix samples that range. Use the recipient's written delivery spec,
real master and donor exports from each relevant app and encoder, and the
recipient's commercial QC report to sign off delivery. Provide the required
color and HDR signaling, audio layout and loudness, timecode, frame rate and
raster constraints. Native editor reimport and playback at the joins remain
separate acceptance steps.
