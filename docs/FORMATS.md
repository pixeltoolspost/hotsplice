# Formats

Start with a finished QuickTime MOV master. MXF masters have [their own page](MXF.md). The picture can be ProRes, [DNxHD or DNxHR](#dnxhd-and-dnxhr-mov) or [CineForm](#cineform-mov). The MOV must contain its own media and use a single picture track. The .mov on the end doesn't tell you what's inside, so check your master and fix together with [`check-donor`](CLI.md#inspect-and-check-a-donor).

| Part | Current coverage |
| --- | --- |
| Picture | One constant-rate track. For DNx and CineForm, see the sections below. The rest of this table describes ProRes. Tests cover 422 Proxy, LT, 422 and HQ, plus 4444 and 4444 XQ with and without alpha. |
| Raster | Tested ProRes sizes run from 720 × 480 through 7680 × 4320 UHD and 8192 × 4320 DCI. The coded frame area is capped at 8192 × 4320 pixels. See the [raster QC matrix](QC-CONFORMANCE.md#prores-and-pcm-raster-matrix). |
| Scan | Progressive, top field first and bottom field first in supported ProRes MOV layouts. Use a donor with the same scan and field order. |
| Timing | Exact rates from the MOV sample table, including tested integer and fractional rates. Frame zero follows any supported sample-aligned leading trim. |
| Sound | Picture-only masters and donors work. PCM can be 16-, 24- or 32-bit integer or 32-bit float, with up to 32 channels per track. Tests cover 44.1, 48 and 96 kHz. A sound track can have its own duration. Supported AAC tracks are copied as stored packets. |
| Timecode | Optional. A matching linked clock enables non-drop placement or drop-frame placement at 29.97, 59.94 and 119.88 fps, within the range covered by that clock. |
| Other tracks | The timing tests cover retention of AAC and timed-text tracks. Additional tracks are accepted only when their structure and samples can be copied and verified. |

Run `hotsplice describe master.mov` before exporting your fix to check the master’s picture settings and tracks. The timing suite covers picture-only files, separate track lengths, drop-frame boundaries, varied rasters and simple leading trims. See [tested platforms](INSTALL.md#tested-platforms).

## Camera, reel and color metadata

The repair preserves supported inline QuickTime metadata and retained tracks
from the master. This includes original `mdta` and `udta` values, supported
inline vendor atoms, timecode data, and the timecode track's reel name.
Donor camera and clip tags do not replace master tags.

`describe` and repair previews show the recognized camera make, model,
identifier, lens, reel, scene, take, and descriptive vendor and log/gamut
tags. The color section names the movie and picture color settings with their
stored code numbers, then the range, mastering display, content light, gamma and
ICC profile. The text lists missing fields after “Not present.” JSON keeps the
stored values. There, mastering display coordinates are in units of 1/50,000 and
luminance is in units of 1/10,000 cd/m².
Opaque or non-displayable tag values remain in the file. Previews identify
their presence when the key is recognized. Use `describe` for the metadata
summary when a multi-fix plan is close to its 64 KiB size limit.

ProRes accepts matching embedded `prof` or `rICC` ICC descriptions. Different
color, range or HDR declarations are refused for picture fixes. Only static HDR10
values are covered, as described under [HDR10](#hdr10). See [Apple’s HDR metadata guidance](https://developer.apple.com/av-foundation/High-Dynamic-Range-Metadata-for-Apple-Devices.pdf).

## Match the donor

Match the master’s codec profile, raster, pixel aspect, time per frame, field order, color and relevant sample-description metadata. This includes HDR signaling and alpha where present. The fix supplies picture only. Supported sound, caption and timecode tracks come from the master. See [match your export](MATCH-YOUR-EXPORT.md) for settings.

## DNxHD and DNxHR MOV

Picture repair needs matching, self-contained QuickTime MOVs with one
constant-rate picture track. Hot/Splice keeps the master's supported audio and
timecode tracks. One run can make a single fix or work through
[a list of picture and sound fixes](CLI.md#several-fixes-to-one-master).

| Picture | Raster | Frame rates |
| --- | --- | --- |
| Progressive DNxHD LB, SQ, HQ and HQX, YCbCr 4:2:2 | 1920 × 1080 | 23.976, 24, 25, 29.97, 50, 59.94 |
| Progressive DNxHD SQ, HQ and HQX, YCbCr 4:2:2 | 1280 × 720 | 23.976, 24, 25, 29.97, 50, 59.94 |
| Top-field-first DNxHD SQ, HQ and HQX, YCbCr 4:2:2 | 1920 × 1080 | 25 and 29.97 frames/s (50 and 59.94 fields/s) |
| Progressive DNxHD 444, 10-bit 4:4:4 | 1920 × 1080 | 23.976, 24, 25, 29.97, 50, 59.94 |
| Progressive DNxHR LB, SQ and HQ (8-bit YCbCr 4:2:2), HQX (10- or 12-bit YCbCr 4:2:2) and 444 (10- or 12-bit 4:4:4) | Any even width from 256 and any height from 120, up to 8192 on either side and 8192 × 4320 in area | 15, 23.976, 24, 25, 29.97, 30, 47.952, 48, 50, 59.94, 60, 72, 100, 119.88, 120 |

The fractional rates are exactly 24000/1001, 30000/1001, 48000/1001,
60000/1001 and 120000/1001. DNxHD uses CIDs 1253, 1237, 1238, 1235 and 1256 for
1080p, 1252, 1251 and 1250 for 720p, and 1242, 1243 and 1241 for 1080i. DNxHR
uses CIDs 1274 through 1270. DNxHR rasters tested include SD, HD, 1998 × 1080,
2048 × 858, 3840 × 1600, 3996 × 2160, UHD, DCI 4K, 5120 × 2880, 8K, square and
vertical sizes.

**4:4:4.** DNx 4:4:4 can hold RGB or YCbCr. The MOV labels can be the same for
both, so Hot/Splice reads the color model from the pictures themselves and
`describe` reports `RGB 4:4:4` or `YCbCr 4:4:4`. A fix in the other color model
is refused, and the message says which one to export. Hot/Splice never converts
between them. Resolve's DNxHR 444 and DNxHD 440 exports are RGB.

**Pixel aspect.** DNxHR supports anamorphic SD and other pixel aspects. DNxHD
must be square. The master and fix must have the same pixel aspect and display
size.

**Color and HDR.** Rec.709, Rec.601, P3 and Rec.2020 color tags, including PQ and
HLG, are kept exactly as the master has them. Rec.2020 files need the same
Rec.2020 code inside every picture, which Resolve writes. See [HDR10](#hdr10).

PCM audio fixes work on these DNx masters. The fix must be a WAVE file or a MOV
without DNx picture.

### Files from editing apps

The table below was tested with DaVinci Resolve Studio
21.2.2 on macOS. Export the fix with the same Resolve settings as the master.

| Resolve type | Result |
| --- | --- |
| DNxHR LB, SQ, HQ | Supported. Resolve labels them 12-bit. The pictures are 8-bit. |
| DNxHR HQX 10-bit and 12-bit | Supported. Resolve labels both 12-bit. |
| DNxHR 444 10-bit and 12-bit | Supported. Resolve labels both 12-bit and stores RGB. |
| DNxHD 1080p 36, 145, 220, 220 10-bit and 440 | Supported |
| DNxHD 1080i 145, 220 and 220 10-bit | Supported at 25 and 29.97 frames/s |
| DNxHD 720p 145, 220 and 220 10-bit | Supported |
| DNxHD 1080p 100, 1080i 100, 720p 100 and 1080i 145 TR | Refused. These store a narrower picture, and Resolve's MOV and its pictures disagree about the size. |

When a MOV labels its bit depth differently from its pictures, `describe` and
the preview tell you, and the new file keeps the label. Hot/Splice accepts this
only for the [exact names it has tested](VERIFICATION.md#dnx-mov), and only
when every stored picture carries the same depth. A fix from another writer usually has a
different label and is refused.

### What is refused

- DNxHD that stores a narrower picture (CIDs 1244, 1258, 1259 and 1260), and rasters or rates outside the table
- Bottom-field-first and MBAFF pictures
- FFmpeg files tagged Rec.2020, because FFmpeg writes Rec.709 inside the pictures
- 4:4:4 without the adaptive color transform flag when it has a color tag or video range
- 4:4:4 that mixes RGB and YCbCr in one file, or a fix in the other color model
- MOVs without Avid's `ACLR` range information
- Alpha
- Any other disagreement between the MOV labels and the pictures

The tests use Resolve exports, a 12-bit HQX sample from the FFmpeg test suite and
generated MOVs. YCbCr 4:4:4 was tested with FFmpeg files only.
Media Composer files are untested. Check your output in your editing and QC tools
before delivery. See [verification](VERIFICATION.md#dnx-mov).

## MXF

MXF support covers ProRes and DNx masters in OP1a, and DNx picture files in OP-Atom. See [MXF masters](MXF.md) for the tested limits. The rest of this page describes MOV.

## CineForm MOV

Picture fixes work on CineForm MOVs from editing apps and from FFmpeg.

| Property | Accepted |
| --- | --- |
| Size | 64 × 64 to 8192 × 4320. The width must be a multiple of 16, or of 8 for RGB. FFmpeg's 720 × 486 4:2:2 files are refused. |
| Frame rate | Any constant rate |
| Scan and aspect | Progressive, square pixels, full frame |
| Picture | 10-bit YCbCr 4:2:2, 12-bit RGB 4:4:4, or 12-bit RGBA 4:4:4:4 |
| Quality | Any, when the master and the fix use the same setting |
| Color tags | None, or the same `nclc` tag in both files, with standard color codes |
| Timecode | Frame numbers or a matching linked timecode track, including drop-frame |

Export the fix from the same app as the master, with the same settings. Resolve can store display curves
inside each CineForm picture. If those differ between the two files, Hot/Splice refuses the fix.

These writers were tested with real files. Two older Adobe files were repaired using another part of each file,
so a master and a fix exported separately from an Adobe app haven't been tested:

| Writer | Tested |
| --- | --- |
| DaVinci Resolve 21.2.2 | HD, 1998 × 1080, UHD and DCI 4K timelines, 10-bit YUV and 16-bit RGB, 23.976, 25 and 29.97 fps. HD at all five quality settings. RGB with alpha in HD and UHD |
| DaVinci Resolve in 2015 | HD exports, 10-bit YUV and 16-bit RGB, 23.976 and 24 fps |
| Older Adobe apps | HD RGBA files, including ones labeled 2015 and CC 2017, 23.976 and 25 fps |
| GoPro CineForm codec for QuickTime | HD 10-bit files, 23.976 and 29.97 drop-frame |
| CineForm HD (2013 QuickTime files) | HD 10-bit files, 23.976 fps |
| FFmpeg 9.0.2 | SD to 8K, 13 quality settings, 23.976 to 120 fps |

GoPro's open-source encoder, which these apps are built on, was also tested at six quality settings and other
frame sizes. In the 10-bit YUV test, Resolve stored its 1998 × 1080 picture 2000 pixels wide and showed it as 1998. CineForm from a current version of Premiere Pro hasn't been tested yet.

Interlaced, 3D and protected CineForm, and CineForm in AVI or MXF, are refused. So are sound fixes in a CineForm
master. See [verification](VERIFICATION.md#cineform-mov) for details.

## Audio fixes

Use matching PCM in MOV or WAVE, including supported Broadcast WAVE, RF64 and BW64 files. Match the sample rate, bit depth and integer or float format. Hot/Splice can handle different byte orders. Use the [channel map](CLI.md#replace-pcm-audio) to choose which tracks or channels to change. Encoded audio such as AAC can be retained in supported picture jobs. Encoded audio replacement is unavailable.

PCM replacement works on ProRes and [DNx](#dnxhd-and-dnxhr-mov) masters. CineForm masters accept picture fixes only. ProRes and DNx sound fixes passed independent checks on macOS, Windows and Linux.

## Size limits

Picture rewraps use 64-bit QuickTime chunk offsets (`co64`) and an extended-size
media atom. PCM-only repairs preserve the source layout. MOV metadata is
limited to 256 MiB and each stored picture sample to 1 GiB. Hot/Splice also
checks that declared sample positions stay inside the file and that the
destination has enough free space for a complete new movie.

## Codec names and patents

Codec names belong to their owners. PixelTools is not affiliated with them. Hot/Splice includes no license to anyone else's patents, and you may need one. Read the [notice](../NOTICE).

## HDR10

For the steps, see [fix an HDR10 master](HDR10.md).

Picture repair works on HDR10 ProRes and DNxHR MOVs with Rec.2020 primaries, PQ,
mastering display values and MaxCLL/MaxFALL. The new file keeps every HDR value
exactly as the master has it. The fix must have the same values. If one differs,
Hot/Splice names the setting to change and doesn't write a file.

Set MaxCLL and MaxFALL in the fix to the master's numbers instead of measuring
the fix. Hot/Splice never measures light levels, so after a repair those numbers
still describe the old picture. The preview, `describe` and `check-donor` show
them. If the fix could be brighter or replaces the brightest pictures, measure
the new file and check them before delivery.

The mastering display and light level tests use FFmpeg-written files. The
Resolve PQ and HLG exports we tested had color tags but none of those values.

## What can trigger a refusal

External media references, multiple picture tracks, fragmented or encrypted files, unsupported rotation or edit lists, ambiguous timing, and media chunks outside or overlapping the sample area can all cause a refusal. For timecode edits, use a label that exists in the master's clock. Use a numeric position when that clock is absent or short. MP4, MKV, H.264 and HEVC are refused. They are next on the [roadmap](../ROADMAP.md).
