# Verification

For independent delivery checks, see [MOV conformance checks](QC-CONFORMANCE.md).

Hot/Splice writes a new file and checks it before it gets its final name. It compares the compressed picture samples and supported retained media with the intended sources.

**Coded picture checks.** For H.264, H.265, XDCAM, AVC-Intra and JPEG 2000, the default checks compare coded pictures and supported timing, layout and metadata. They do not decode the pictures or measure their levels. A master or fix that was already damaged can pass. Where supported, [`--picture-check`](#check-the-pictures-with-another-decoder) compares decoded pictures using a separate decoder. D-10/IMX and UHD AVC picture repairs require the FFmpeg check. A decoder can miss damage too.

**Decoded picture checks.** For ProRes, DNx and CineForm, the table shows what Hot/Splice compares by default and with `--full-decode`.

| Check | Default seam decode | `--full-decode` |
| --- | --- | --- |
| Compressed picture bytes, timing and packet flags against the intended source | Every stored frame | Every stored frame |
| Displayed range and supported edit timing | Checked | Checked |
| Retained PCM samples, other supported track samples, timecode and metadata | Checked | Checked |
| Decoded pictures and active planes, including alpha where present | Fix plus the nearest master picture on either side, where present | Every displayed picture |

Some XDCAM files hold a timecode inside every picture. There the new pictures have five bytes from the master, and the check compares those with the master and all the others with the fix. See [what changes](MXF.md#timecode-inside-every-picture).

Two separate readers check each MOV repair. The second one reads the finished file and both sources again and works out the result from the frames and samples you asked for. It doesn't use the writer's copy list or sample positions. It checks every sound sample on a repaired track, compares other sound, timecode and data tracks with the master, and refuses a new picture repair that contains media its index doesn't use.

Before a supported decoded picture repair is written, a separate levels check examines every inserted picture for fixes of up to 100 frames. Longer fixes use a sample unless you add `--all-levels`. An unexpected difference can stop the repair. See [what it catches and what it can miss](MATCH-YOUR-EXPORT.md#data-levels).

For the decoded formats, use `--full-decode` to compare every displayed picture. Both modes compare the compressed picture bytes. Verification confirms what was copied. Watch the actual cut, confirm the content matches the intended correction and run any delivery checks your client requires.

## 0.11.0 test coverage

Generated H.265 repairs exercised open and closed joins, including refusals for incomplete donor pictures and conflicting picture order. VideoToolbox tests report partial and whole-file MOV and MP4 repairs separately. The AVFoundation sync-group test reports each restart type it exercised.

Generated CineForm MOV tests covered picture and PCM repairs. Real CineForm exports from editing apps were not retested in final qualification. Check your export and watch the joins in your own editing and QC tools.

## Verify a PCM repair

The saved-plan and seam-decode examples here are for picture fixes. For PCM, inspect both files and preview the change first.

```sh
hotsplice --dry-run -i master.mov -audio dialogue.wav -map-a 1.1=1.1 -at-sample 48000 dialogue-fixed.mov
```

Confirm the channel map, sample range and new filename. Then write the new movie and save a JSON report. Use a fresh name for the report as well as the movie.

```sh
hotsplice --json -i master.mov -audio dialogue.wav -map-a 1.1=1.1 -at-sample 48000 dialogue-fixed.mov > dialogue-report.json
```

Listen at both joins.

## Keep a picture repair report

For a supported decoded picture repair, prepare `patch.json` with `plan` and use fresh movie and report filenames. For a coded picture repair, omit `--full-decode` to use the coded checks.

```sh
hotsplice --json apply --full-decode patch.json delivery.mov > delivery-report.json
hotsplice --json verify --full-decode patch.json delivery.mov
```

Run delivery QC on the repaired file and generate a fresh checksum if your delivery requires one. Earlier QC results and any sidecar checksum describe the original file.

The apply result includes the verification mode, number of decoded frame pairs, elapsed phase timings and byte counts. Nothing is added to the movie to credit Hot/Splice. Keep the plan and both source files to repeat the check later.

## Verify restored archive copies

Before archiving, save the unchanged plan and record SHA-256 checksums of the plan file and the verified output in a separate trusted record. On macOS you can use `shasum -a 256 patch.json delivery.mov`, on Linux `sha256sum patch.json delivery.mov`, or on Windows `Get-FileHash patch.json,delivery.mov` in PowerShell. Keep the original master, donors and any linked MXF sound files.

After a restore, use the original checksums from that record and the path to the finished movie copy. If the master and donors are still at the saved paths, omit `--source-map`.

```sh
hotsplice --json verify --archive PLAN_SHA256 OUTPUT_SHA256 --source-map restored.json patch.json restored/delivery.mov
```

`restored.json` is an object with keys exactly as recorded in the plan. Values are the restored paths, absolute or relative to your current folder.

```json
{
  "/old/jobs/master.mov": "/restore/jobs/master.mov",
  "/old/jobs/fix.mov": "/restore/jobs/fix.mov"
}
```

Hot/Splice checks the plan's exact bytes, checks the full SHA-256 and size of every source and the finished movie, and runs the usual media verification. Include `--picture-check ffmpeg` for saved D-10/IMX and UHD AVC picture repairs. A saved PSE reset is verified against the restored movie's metadata. Hot/Splice never runs a PSE test. Preserve linked OP-Atom MXF sound filenames beside the restored master. The JSON `archive_verification` result lists the resolved source paths and the verified output identity. Archive verification works by file contents and reports extended attributes and native file flags as unchecked. Use normal `verify` to check extended attributes. `apply` still requires the original source paths and filesystem identities.

## File attributes

Supported extended attributes are copied and checked, including the macOS quarantine attribute. The one exception is `com.apple.provenance`, which macOS adds to new files itself and programs can't copy or remove. Hot/Splice leaves it out of the check. If a file attribute changes afterward, `verify --json` can report a failure with `media_verified: true` and `extended_attributes_verified: false`. Native file flags have separate semantics and the verify result reports `native_file_flags_verified: false`.

## If verification fails

If verification fails during apply, the new file does not get its final name. A separate verify leaves the checked movie alone and reports the problem. If an error occurs after a file becomes visible, run verify before using it. [Troubleshooting](TROUBLESHOOTING.md) covers destination and staging failures.

## Test the verifier

`tests/verifier.py` builds a scratch copy of the engine with deliberate writer faults, such as a fix placed one frame late, a dropped fix, swapped sound channels or a wrong sound offset. Every wrong movie must be refused. It also changes each index and header byte of finished movies, along with samples of the media, and requires `verify` to refuse every copy.

```sh
python3 tests/verifier.py /path/to/hotsplice /path/to/new-test-directory --deps /path/to/dependencies/prefix
```

## DNx MOV

See the [DNx format matrix](FORMATS.md#dnxhd-and-dnxhr-mov) for
accepted rasters, rates, CIDs and variants. Every stored MOV sample, including
trimmed pictures, must carry exactly one complete progressive VC-3 coding unit
or the two complete top-field-first DNxHD field units. Each field has its own
geometry, parity, line index, end marker and exact length checks. For DNxHR
above 1080 lines, the expected index and header sizes come from the coded
raster. The declared prefix and row count must agree before any row offset is
used. The verifier compares every compressed output packet against its exact
reference, and also compares decoded native planes, format, range and scan
for the selected verification window.

Hot/Splice keeps the complete sample entry and requires the donor's entry to
match byte for byte. The version 3 picture plan records CID, bit depth, sample
size and master identity policy. ACLR declares video or full range. A colr
matrix must agree with the color volume code in every stored coding unit:
BT.2020 for code 1, BT.709 for code 0, and also BT.601 for SD. FFmpeg must then
report the colr primaries, transfer and matrix. Primaries, transfer, gama, mdcv
and clli are labels that VC-3 can't confirm, so they are kept and matched between
master and fix. Without colr, primaries and transfer remain unspecified. 4:4:4
without the adaptive transform flag uses full range with no colr override.

When the header permits the adaptive color transform, it doesn't say whether a
4:4:4 picture is RGB or YCbCr, and FFmpeg names both YUV444. The colr matrix
doesn't help either, because Resolve writes BT.709 on RGB. The signal is the
transform flag at the start of each macroblock. FFmpeg sets it on every
macroblock of YCbCr and on none of RGB. In 41 Resolve 21.2.2 files (DNxHR 444 at
10 and 12 bits and DNxHD 440) it was 0 in the first macroblock of every row, and
the pictures were RGB. Parsing reads the flag of the first macroblock in every
stored picture, requires one color model per file and requires the fix to match
the master. The verifier reads the flag in every row of every output packet.
Macroblocks after the first in a row aren't checked, because finding them means
decoding the entropy-coded data before them.

Progressive metadata may omit fiel, pasp or clap when the stored picture and
track establish a progressive, full-raster picture. The track width and
aperture must be the coded width, or that width scaled by pasp to within one
pixel. FFmpeg must report the same pixel aspect, and the fix's display size must
equal the master's. Paired fields require agreeing APRG and ARES, with one
exception. Resolve's `Avid DNxHD` 1080i files say progressive in APRG and two
fields in ARES. Both field units are required in every sample and the decoder
must report interlaced pictures. When a fiel box is present, it must declare
top-field-first. Field parity in both units is checked either way.

Resolve 720p 100 MOV is a separate case. For CID 1258 the coding units must be
960 × 720. The tested MOV labels are 1280 × 720 in the sample entry, track
header and encoded aperture, 1706 × 720 in ARES, 1707 × 720 in the clean and
production apertures, and 4:3 pixel aspect. The fix must match the master's
labels. Verification checks the copied labels and compares decoded 960 × 720
pictures. This test did not include reimport into Resolve.

VC-3 header offsets 0x08–0x17, 0x1c, 0x1f–0x20, 0x22–0x27, 0x2d–0x169 and
0x16e–0x16f are unchecked. Master and donor headers can differ at these offsets.
The output still has its compressed bytes compared against the intended source.

The depth in a plan always comes from the VC-3 coding units. The MOV label must
agree, except for these exact names. Every stored coding unit must carry the
listed picture depth and the decoder must return it. The plan records the label
as `container_bit_depth`.

| Compressor name | Pictures | Label |
| --- | --- | --- |
| `Avid DNxHR LB 12-bit`, `Avid DNxHR SQ 12-bit`, `Avid DNxHR HQ 12-bit` | 8-bit | 12-bit |
| `Avid DNxHR HQX 10-bit`, `Avid DNxHR 444 10-bit` | 10-bit | 12-bit |
| `DNxHR HQX` | 12-bit | 10-bit |

We exported the same timelines from Resolve Studio 21.2.2 as DNx and as ProRes
4444. Decoded luma from the 4:2:2 exports measured 38 to 54 dB PSNR against the
ProRes file. The 12-bit 444 and DNxHD 444 exports measured 45 to 53 dB when read
as RGB and about 6 dB when read as YCbCr, so Resolve stores RGB. FFmpeg's decode
of the 10-bit 444 export measured 25 to 30 dB, with large errors in 0.1 to 0.3% of
samples. We haven't found whether Resolve's encoder or FFmpeg's decoder causes
this. It is present before Hot/Splice touches the file.

A PCM fix on a DNx master writes a file of the same size. It checks the audio
against the donor, then the MOV structure and every compressed picture against
the master. The tests compare the whole output, byte for byte, with a movie
patched by a separate program.

A list of fixes on a DNx master gets the same checks. The tests put two picture
fixes and two sound fixes into one new movie in 16 combinations of type, frame
size and scan, from 720 × 486 through 8192 × 4320, plus the two Resolve exports.
They compare every packet, decoded picture and PCM sample with the sources. They
also check that `verify` refuses damaged pictures, damaged sound and an
unrepaired picture. Run them with
`python3 tests/multi_fix.py --dnx-only /path/to/hotsplice /path/to/new-test-directory`.

On one M4 Mac mini with 24 GB of memory, replacing 4 frames in 8192 × 4320 MOVs
at 24 fps, with source and output on the internal SSD, took:

| Master | Default checks | Full decode | Peak memory |
| --- | --- | --- | --- |
| DNxHR 444 10-bit, 48 frames, 1.5 GB | 3.0 s | 15.5 s | 701 MiB |
| DNxHR LB, 240 frames, 766 MB | 0.7 s | 7.3 s | 216 MiB |

Run the generated checks with system FFmpeg and
`python3 tests/dnx_mov.py /path/to/hotsplice /path/to/new-test-directory`.
The raster matrix can run in independent parts. Use `--skip-expanded` for the
general checks and `--expanded-only --part 0/3` through `2/3` for the matrix.
`--edge-rasters-only` runs SD and 8K and takes the same `--part` option. Give
each part its own new directory. An 8K part can use several gigabytes of
temporary disk space.

`--delivery-only` covers delivery rasters, high rates, pixel aspects and color
tags. It isn't part of the default run, and also takes `--part`.
`--resolve-exports` repairs every Resolve DNx export in a directory as delivered.

`--fate-refusals` takes a directory with FFmpeg's `dnxhd` test files. It repairs
the QuickTime-written 12-bit HQX file as delivered and refuses the two it can't
support. `--hqx12-fate` takes the [FFmpeg 12-bit HQX fixture](https://fate-suite.ffmpeg.org/dnxhd/dnxhr_cid1271_12bit.mov)
and repairs a consistently labeled MOV built from its picture. The other 12-bit
cases mark FFmpeg's 10-bit HQX and 444 pictures as 12-bit. Both depths share the
same entropy coding, so the decoder reads them as valid 12-bit pictures.
`--resolve-fixtures` takes a directory of retained Resolve exports.

## H.264 and H.265

Hot/Splice has no decoder for H.264 or H.265. It proves these repairs from the stored pictures:

- The stored picture data outside the range comes from the master, and the picture data inside it comes from the fix. At an open H.265 join, only the type field in each slice header of the restart picture can change.
- Each joined run begins at a proven restart point and contains the reference pictures it needs.
- The check compares decoder settings and checks the selected runs for reference and picture-order conflicts. It refuses selected donor pictures when it detects missing slices.
- The new sample timing and order match the requested display positions, including at H.265 joins where the stored order changes.
- The new keyframe index points to samples the coded headers identify as usable entry points.

Two separate readers check the new file. The second reads the finished file and both sources again without using the writer's copy list.

Completed H.264 and H.265 picture operations report `"verification": "coded-pictures"` and `"decoded_frames": 0` for the built-in check. A master or a fix that was already damaged can pass. Play both cuts before you deliver the file.

### Check the pictures with another decoder

Add `--picture-check` to have a decoder that's already on your computer look at every picture:

```sh
hotsplice -i master.mp4 -patch fix.mp4 -at 48 --picture-check ffmpeg corrected.mp4
```

| Choice | What it uses |
| --- | --- |
| `apple` | The decoder in macOS, for 8-bit and 10-bit pictures |
| `ffmpeg` | The first FFmpeg on your PATH, version 6 or later |
| A full path | The FFmpeg program at that path |

Hot/Splice doesn't include either decoder. It runs the one you choose on the master, the fix and the new movie, then compares every picture. Expect it to take about as long as decoding all three files. It works with `splice`, `splice-many`, `apply`, `verify` and `batch`.

The check comes after the other checks and can't replace them. If the decoder isn't there or can't read the format, Hot/Splice says so and doesn't start. If a picture is different, missing or shown at the wrong time, or the decoder reports an error, the job fails and no new movie is saved. The same happens if the decoder shows more pictures than the file holds, goes 10 minutes without showing another one, or is still running 10 seconds after it closes its output.

Completed H.264 and H.265 picture operations report `picture_check`. It says `checked`, with the decoder, its version and the number of pictures, or `not_checked`. A preview with `--picture-check` can say `requested`. Without the check, Hot/Splice also prints `Picture check: not done. No decoder has looked at these pictures.` A damaged fix that decodes without an error can still pass, so play both cuts.

`tests/h26x_splice.py` decodes repaired files with FFmpeg's own decoder, and with Apple's on a Mac. Both are separate from Hot/Splice. It compares every decoded picture with the master and the fix, then jumps to frames inside the new groups and compares those too. `tests/h26x_damage.py` damages headers and tables, then decodes every file that Hot/Splice still accepted. If only the new file changes from one decode to the next, it reports that separately and fails, so someone can look at the files. Add `--codec h265` to either one for H.265. `tests/picture_check.py` gives the picture check wrong, missing and failed pictures from both decoders, and a decoder that never stops, and confirms that no movie is saved.

```sh
python3 tests/h26x_splice.py /path/to/hotsplice /path/to/new-test-directory
```

## HDR10

`python3 tests/hdr10.py /path/to/hotsplice /path/to/new-test-directory` repairs
ProRes 422 HQ, ProRes 4444, DNxHR HQX and DNxHR 444 files with HDR10 values.
FFmpeg writes the values and reads them back from the new file. The test also
compares the whole sample entry, every compressed and decoded picture, sound and
timecode with the sources. It changes each color, mastering display and light
level value in turn, and checks that the fix is refused by name and that a
changed output fails verification. FFmpeg leaves DNxHR pictures marked Rec.709,
so the test sets the Rec.2020 code in each picture, as Resolve does.

## MXF

[XDCAM](MXF.md#xdcam), [AVC-Intra](MXF.md#avc-intra) and [JPEG 2000](MXF.md#jpeg-2000) pictures aren't decoded. For XDCAM, the finished file check reads the start of every picture again with its own code, and proves that the index sends a player to the right place for each frame. For AVC-Intra, it checks that each new picture holds the decoder settings that the old one did. The report says `"verification": "coded-pictures"`. [D-10/IMX](MXF.md#d-10-picture-and-sound) and [UHD AVC](MXF.md#uhd-avc-intra-and-xavc-i) picture repairs also require a successful FFmpeg picture check. `tests/mxf_coded.py` decodes repaired files with FFmpeg, jumps to frames beside both cuts, compares the files with bmx's own reader and damages masters and finished files.

An MXF repair is written once from start to end and checked before it gets its final name. Hot/Splice compares retained media with the master. For supported ProRes and DNx picture repairs it also decodes the pictures around the fix by default, or every picture with `--full-decode`. Coded MXF picture repairs use the checks above and refuse `--full-decode`. The check uses separate code from the MXF reader and writer. It can't tell you how another application reads the file, so open the new MXF in the system that will receive it. See [MXF masters](MXF.md#before-delivery).

## CineForm MOV

CineForm MOV repair covers the
[files listed in Formats](FORMATS.md#cineform-mov). Two encoders write them:
GoPro's, which editing apps use, and FFmpeg's. They order and size their packets
differently, so each has its own rules, and a fix must come from the same encoder
as its master. The sample entries of both files must match. The one exception is
the space after the compressor name, where Resolve leaves random bytes.

The parser checks every stored packet, including trimmed samples, for one
spatial intra picture with the expected plane and band geometry. It reads every
coefficient code and requires every size stored in the packet to match its
contents. Encoder, pixel layout and quality must agree across all stored frames
and between master and donor. FFmpeg uses fixed quantization tables, so every band
must match one of them. GoPro's encoder adapts its tables to each picture, so
there the stored quality setting must match. Resolve can store display curves and
other color settings in the packets. Those must match too.

Variable packet lengths are supported within a raster-specific bound. The new file
retains the master's supported tracks and identity. Both verification modes compare
source packet bytes and FFmpeg's decoded native planes over their respective
windows, including the native RGB and alpha planes where present.

A PCM fix on a CineForm master writes a file of the same size and keeps every
compressed picture. The tests cover 10-bit YCbCr, 12-bit RGB and 12-bit RGBA from
720 × 576 through 3840 × 2160, at 23.976, 24, 25, 29.97 drop-frame and 50 fps. They
compare the whole output, byte for byte, with a movie patched by a separate
program, and every decoded picture with the master. For fades, only the chosen
samples on the chosen channel may change. Each combination also gets a list with
two picture fixes and two sound fixes, checked packet by packet, picture by
picture and sample by sample.

The parser reads the CineForm frame counter without checking its value.
After a splice, donor counters can appear mid-stream. Verification compares
those bytes with the intended source, and the MOV index controls picture placement.

CineForm validation scans every stored sample during input preparation and
again on the output before publication. Even seam decode includes this packet
scan. Use `--progress` to follow each scan and Ctrl+C to cancel. Percentages
restart for each input and for the separate output verification pass.

In a matched Mac Studio run with a noisy 20-second, 2.4 GB CineForm clip,
`describe` took 48.8 seconds with progress and cancellation support versus
43.9 seconds before. A direct seam-verified repair took 95.0 versus 91.3
seconds. That is about 11% and 4% higher wall time in this run. Larger or
noisier material can take considerably longer.

On the same class of Mac Studio, an eight-frame 7680 × 4320 10-bit
YCbCr 59.94 DF sample took 0.60 seconds to describe and 5.40 seconds for a
two-frame seam-verified repair (1,251 MiB peak RSS during repair). An
eight-frame 8192 × 4320 12-bit RGBA 24 fps sample took 1.11 seconds to
describe and 10.02 seconds to repair (2,620 MiB peak RSS during repair).
These timings cover those synthetic files on the Studio.

The 486-line and 8K boundaries were also checked with Hot/Splice and the
pinned FFmpeg decoder both built with address and undefined-behavior
sanitizers. The one diagnostic comes from FFmpeg's CineForm alpha
expansion, which left-shifts a negative integer for alpha values below 256
(`libavcodec/cfhd.c`, line 141). It involves no invalid memory access, and
those values are clipped to zero. Decoded comparison therefore cannot
distinguish alpha values in that range. The packet byte comparison does.

Unsupported rasters or pixel formats, interlace, stereo, protected pictures,
multi-frame GOPs and CineForm MOVs as the source of a sound fix aren't supported. GoPro and CineForm identify the codec and are
trademarks of GoPro, Inc.
