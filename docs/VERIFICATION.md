# Verification

For independent delivery checks, see [MOV conformance checks](QC-CONFORMANCE.md).

Hot/Splice writes a new file and checks it before it gets its final name. It copies the compressed frames using the movie's own list of where they're stored, then reads the result back with FFmpeg and compares it with your files.

| Check | Default seam decode | Full decode |
| --- | --- | --- |
| Compressed picture bytes, timing and packet flags against the intended source | Every stored frame | Every stored frame |
| Displayed range and supported edit timing | Checked | Checked |
| Retained PCM samples, other supported track samples, timecode and metadata | Checked | Checked |
| Decoded pictures and active planes, including alpha where present | Fix plus the nearest master picture on either side, where present | Every displayed picture |

Two separate readers check each MOV repair. The second one reads the finished file and both sources again and works out the result from the frames and samples you asked for. It doesn't use the writer's copy list or sample positions. It checks every sound sample on a repaired track, compares other sound, timecode and data tracks with the master, and refuses a new picture repair that contains media its index doesn't use.

Before a picture repair is written, a separate check compares the levels of the fix with the master. It stops when the fix looks like it was exported at the wrong data levels, or is much lighter or darker. If a sampled picture can't be decoded, nothing is written. See [what it catches and what it can miss](MATCH-YOUR-EXPORT.md#data-levels).

Use `--full-decode` when you want all pictures decoded and compared. Both modes always compare the compressed picture bytes. Verification confirms that the donor was copied as intended. It can't tell you that the fix is right or that the file meets a delivery spec. A donor with visible damage can still decode and pass verification. Watch the actual cut, confirm the content matches the intended correction and run any delivery checks your client requires.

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

After preparing `patch.json` with `plan`, use a fresh movie and report filename.

```sh
hotsplice --json apply --full-decode patch.json delivery.mov > delivery-report.json
hotsplice --json verify --full-decode patch.json delivery.mov
```

The apply result includes the verification mode, number of decoded frame pairs, elapsed phase timings and byte counts. Nothing is added to the movie to credit Hot/Splice. Keep the plan and both source files to repeat the check later.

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

An MXF repair is written once from start to end and checked before it gets its final name. Hot/Splice compares every kept byte with the master and decodes the pictures around the fix, or every picture with `--full-decode`. The check uses separate code from the MXF reader and writer. It can't tell you how another application reads the file, so open the new MXF in the system that will receive it. See [MXF masters](MXF.md#before-delivery).

## CineForm MOV

CineForm MOV picture replacement covers the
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
multi-frame GOPs and PCM replacement involving CineForm aren't supported. GoPro and CineForm identify the codec and are
trademarks of GoPro, Inc.
