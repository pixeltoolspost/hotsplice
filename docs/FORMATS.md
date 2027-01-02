# Formats

Start with a finished QuickTime MOV master. MXF masters have [their own page](MXF.md). The picture can be ProRes, [DNxHD or DNxHR](#dnxhd-and-dnxhr-mov), [CineForm](#cineform-mov), or [H.264 or H.265](#h264-and-h265), which also work in MP4. The movie must contain its own media and use a single picture track. The .mov on the end doesn't tell you what's inside, so check your master and fix together with [`check-donor`](CLI.md#inspect-and-check-a-donor).

| Part | Current coverage |
| --- | --- |
| Picture | One constant-rate track. For DNx, CineForm, H.264 and H.265, see the sections below. The rest of this table describes ProRes. Tests cover 422 Proxy, LT, 422 and HQ, plus 4444 and 4444 XQ with and without alpha. |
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
| Resolve DNxHD 720p 100, CID 1258, with matching labels | 960 × 720 coded | 24 tested |
| Top-field-first DNxHD SQ, HQ and HQX, YCbCr 4:2:2 | 1920 × 1080 | 25 and 29.97 frames/s (50 and 59.94 fields/s) |
| Progressive DNxHD 444, 10-bit 4:4:4 | 1920 × 1080 | 23.976, 24, 25, 29.97, 50, 59.94 |
| Progressive DNxHR LB, SQ and HQ (8-bit YCbCr 4:2:2), HQX (10- or 12-bit YCbCr 4:2:2) and 444 (10- or 12-bit 4:4:4) | Any even width from 256 and any height from 120, up to 8192 on either side and 8192 × 4320 in area | 15, 23.976, 24, 25, 29.97, 30, 47.952, 48, 50, 59.94, 60, 72, 100, 119.88, 120 |

The fractional rates are exactly 24000/1001, 30000/1001, 48000/1001,
60000/1001 and 120000/1001. DNxHD uses CIDs 1253, 1237, 1238, 1235 and 1256 for
1080p, 1252, 1251 and 1250 for full-width 720p, and 1242, 1243 and 1241 for 1080i. DNxHR
uses CIDs 1274 through 1270. DNxHR rasters tested include SD, HD, 1998 × 1080,
2048 × 858, 3840 × 1600, 3996 × 2160, UHD, DCI 4K, 5120 × 2880, 8K, square and
vertical sizes.

**4:4:4.** DNx 4:4:4 can hold RGB or YCbCr. The MOV labels can be the same for
both, so Hot/Splice reads the color model from the pictures themselves and
`describe` reports `RGB 4:4:4` or `YCbCr 4:4:4`. A fix in the other color model
is refused, and the message says which one to export. Hot/Splice never converts
between them. Resolve's DNxHR 444 and DNxHD 440 exports are RGB.

**Pixel aspect.** DNxHR supports anamorphic SD and other pixel aspects. DNxHD uses
square pixels except for the tested Resolve 720p 100 labels, which carry 4:3 pixel aspect.
The master and fix must have the same pixel aspect and display size.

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
| DNxHD 720p 100 | Supported with the tested Resolve labels. The pictures are 960 × 720. Hot/Splice keeps the master's sample entry and aperture labels exactly. |
| DNxHD 1080p 100, 1080i 100 and 1080i 145 TR | Refused in MOV pending matching export and repair tests. |

When a MOV labels its bit depth differently from its pictures, `describe` and
the preview tell you, and the new file keeps the label. Hot/Splice accepts this
only for the [exact names it has tested](VERIFICATION.md#dnx-mov), and only
when every stored picture carries the same depth. A fix from another writer usually has a
different label and is refused.

### What is refused

- Narrow DNxHD CIDs 1244, 1259 and 1260, CID 1258 with other MOV size labels, and unsupported DNx rasters and rates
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

MXF picture repair covers supported ProRes, DNx, XDCAM, D-10/IMX, AVC-Intra, UHD XAVC-I and JPEG 2000 in OP1a, plus DNx in OP-Atom. Supported long-GOP AVC OP1a files take PCM sound fixes. See [MXF masters](MXF.md) for tested modes and decoder requirements.

DCP, IMF and high-throughput JPEG 2000 are not supported. A DCP or IMF package lists checksums for its files, so replacing a picture file alone would leave the package inconsistent.

## CineForm MOV

Picture and PCM sound fixes work on CineForm MOVs from editing apps and from FFmpeg. The sound fix must be a WAVE file or a
MOV without CineForm picture.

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

Interlaced, 3D and protected CineForm, and CineForm in AVI or MXF, are refused. See [verification](VERIFICATION.md#cineform-mov) for details.

## H.264 and H.265

These work in MOV and MP4. H.265 is also called HEVC.

Most H.264 and H.265 pictures are stored as changes to the pictures around them, so a fix can't start or end on just any frame. It has to replace whole groups of pictures, from one clean keyframe to the frame before another, or to the end of the movie. Hot/Splice calls those places cut points. How far apart they are was decided when the master was exported.

`inspect` lists a master's cut points. If you ask for a range that doesn't line up with them, nothing is written and the message gives the closest range that does:

```text
This master can only be cut at certain keyframes, because the pictures between them depend on each other. You asked for frames 13 through 22. The closest range that works is frames 12 through 23. Export a fix that covers all of it.
```

| Property | Accepted |
| --- | --- |
| Container | MOV or MP4. The fix must use the same one as the master, and so does the new file. |
| Picture | Progressive, at a constant frame rate. H.264 in 8-bit 4:2:0, 10-bit 4:2:0, 10-bit 4:2:2 and 8-bit 4:4:4. H.265 in 8-, 10- and 12-bit 4:2:0, 10-bit 4:2:2 and 8-bit 4:4:4. |
| Cut points | Closed groups at indexed restart pictures. H.265 can also use qualifying open groups, with different start and end points when there are leading pictures. |
| Encoder settings | The settings that a decoder reads from the two file headers must be identical. For H.265, Hot/Splice ignores the encoder's notes about itself. See [which settings can differ](#which-encoder-settings-can-differ). |
| Sound and other tracks | Copied as they are. PCM sound fixes work in a MOV master. |

These are refused:

- Ranges that don't start and end at cut points, in the master or in the fix
- Open groups in H.264, or H.265 joins where kept pictures depend on any picture the repair would remove.
- Files that do not begin with an independently decodable picture, and files with missing or out-of-order pictures
- Interlaced pictures, variable frame rates and fragmented MP4
- A fix whose file header gives a decoder other settings than the master's. Another encoder nearly always does that.
- A fix whose keyframe table lists pictures that need earlier ones, or a master whose table does that outside the range you're replacing. A sound fix keeps every picture, so it needs a master with no wrong entries at all. Players that jump there would show the wrong picture.
- Files that declare another length than the pictures they store, except for [one known FFmpeg 8.1.2 fault](#one-frame-too-many-from-ffmpeg-812)
- Captions, timecode or dynamic HDR data stored inside the pictures, broadcast buffer timing (HRD), and any data in the pictures that Hot/Splice doesn't recognize
- A fix whose last picture also ends its video stream, unless it replaces the end of the master. Export it with one more GOP at the end, then leave that GOP out.
- More than one picture layer in H.265, such as spatial video or alpha
- MP4 files with Content Credentials, because new pictures would make the credentials wrong
- `--full-decode`, because Hot/Splice has no decoder for these formats. Use [`--picture-check`](VERIFICATION.md#check-the-pictures-with-another-decoder) instead.

If every picture in an H.264 master is a keyframe, you can cut at any frame. Two IDR keyframes in a row must carry different picture numbers, though, and a fix can start with the same number as the frame before it. If you see that refusal, export the fix one frame earlier and set its In point one frame later.

### H.265 cut points

Read the master's start and end lists with `hotsplice --json inspect master.mov`. Use `cut_points` for where the fix starts. If the report lists `range_end_points`, use that list for the first frame the master will keep after the fix. A separate export covering exactly the fix is easiest to place. Check it with `hotsplice check-donor` before saving.

At a proven open H.265 join, Hot/Splice can change the retained keyframe's type so the decoder restarts there. It keeps the compressed picture data and replaces the leading pictures that depended on the removed run.

Open H.265 joins require pictures without embedded display messages. For closed H.264 and H.265 groups, rotation, framing and other embedded display messages must match in decode and display order. When an earlier message could still apply, the history leading into the edit must also match.

If either file has an earlier display message, use the same start frame number in each file and match the earlier picture order and display settings. A shorter fix can start at a different frame number when the master and fix both explicitly repeat all earlier settings at the first keyframe and the master repeats them again at the first keyframe it keeps. This exception covers the tested H.264 rotation message and H.265 content light and alternate transfer messages. Other display messages still require matching history.

Hot/Splice can detect an isolated missing slice in the selected fix when the other pictures with the same coding settings repeat the same slice layout. It cannot tell whether a slice is damaged inside or whether a slice is missing in a file with changing slice layouts.

Apple can round the duration of the final stored sample in an otherwise constant-rate H.265 MOV. A repair keeps the master's original timing when this is the only variation and the rounded tail is less than one millisecond. The picture start times still have to match the frame grid.

### One frame too many from FFmpeg 8.1.2

FFmpeg 8.1.2 can write a media header (`mdhd`) that counts one frame more than the file holds. It depends on how the first B-frames are ordered, and it happens in MOV and MP4 with both H.264 and H.265. The frame table, the track header and the edit list are still right, and FFmpeg and Apple's player go by those.

Hot/Splice accepts such a master or fix only if all of this is true:

- The file names FFmpeg 8.1.2 as its writer (`Lavf62.12.102`).
- The media header is exactly one frame too long. If the timecode track is too long as well, it's by the same frame.
- The first pictures are stored in the order that causes the fault.
- The track header and the edit list have exactly the values that FFmpeg 8.1.2 works out for the pictures in the file.

A file that lost its last picture doesn't pass. Its track header still counts that picture. If another program corrected the track header and the edit list, the media header is then two frames too long.

The new file has the same number of pictures as the master, at the same times. What its headers say depends on the first pictures:

- If they're still stored in the order that causes the fault, the new file keeps the master's headers as they are, with the extra frame in the media header.
- If a fix changes that order, nothing would explain the extra frame any more. The new file then gives its true length in the picture and timecode media headers and in the picture's edit list. FFmpeg 8.1.2 writes the same lengths for pictures in that order. The edit list can grow by one tick of the movie clock, because FFmpeg had rounded it down.

Files without FFmpeg's name are refused, and so are files with this fault from other versions. Copying the file with FFmpeg 9.0.2 writes the right length without encoding anything again:

```sh
ffmpeg -i master.mov -map 0 -dn -c copy corrected.mov
```

### Which encoder settings can differ

For the best chance of a match, export the fix with the same application, version and settings as the master. Hot/Splice doesn't compare export settings, though. It compares what the encoder stored for the decoder, so some settings can change:

| Changed in the fix | FFmpeg with x264 | FFmpeg with x265 |
| --- | --- | --- |
| Quality (CRF 18 and 28) | Refused | Works |
| A bit rate instead of a quality | Refused | Works |
| Keyframe interval | Works | Works |
| Number of B-frames | Refused | Refused |

We tried these once each on small test files. Other encoders can behave differently. `check-donor` tells you before you write anything.

### Files from other applications

We repaired files from these applications and decoded the results with FFmpeg and with Apple's decoder. The exact versions and settings are below the table. Try other ones with a short export first.

| Files | How often they could be cut |
| --- | --- |
| DaVinci Resolve Studio 21.2.2 on a Mac, H.264 and H.265 in MOV and MP4 | About once a second, and at some scene changes |
| Premiere Pro (Beta) and Media Encoder (Beta) on a Mac, H.265 in MP4, 8-bit 1080p at 30 fps | Every 2 seconds |
| FFmpeg with x264 or x265 | Depends on the settings. Many files have a single group, or groups longer than 5 seconds. |

From DaVinci Resolve we exported 46 masters, each with a separate fix for one range. They covered H.264 and H.265 in MOV and MP4, HD and UHD, 23.976, 24 and 59.94 fps, and six of Resolve's own presets. Every fix that lined up with its master's cut points worked, and the finished files showed the right pictures in Resolve, FFmpeg and Apple's decoder. See [the settings](MATCH-YOUR-EXPORT.md#h264-and-h265-from-davinci-resolve).

From Adobe we tried 12 H.265 MP4s of the same edit, each graded differently: one from Premiere Pro (Beta) and 11 from Media Encoder (Beta) on a Mac, all 8-bit 1080p at 30 fps. Their cut points were exactly two seconds apart in every file. We took the same two seconds from one file and put them in another, for all 132 pairings, and FFmpeg and Apple's decoder showed the right pictures each time.

From Adobe applications we haven't tested H.264, MOV, 10-bit, other sizes or frame rates, release versions, or a short export of one range. We also haven't tested Resolve or Adobe exports made on Windows or Linux.

## Audio fixes

Use matching PCM in MOV or WAVE, including supported Broadcast WAVE, RF64 and BW64 files. Match the sample rate, bit depth and integer or float format. Hot/Splice can handle different byte orders. Use the [channel map](CLI.md#replace-pcm-audio) to choose which tracks or channels to change. Encoded audio such as AAC can be retained in supported picture jobs. Encoded audio replacement is unavailable.

PCM replacement works on ProRes, [DNx](#dnxhd-and-dnxhr-mov) and [CineForm](#cineform-mov) masters. ProRes, DNx and CineForm sound fixes passed independent checks on macOS, Windows and Linux.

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

External media references, multiple picture tracks, fragmented or encrypted files, unsupported rotation or edit lists, ambiguous timing, and media chunks outside or overlapping the sample area can all cause a refusal. For timecode edits, use a label that exists in the master's clock. Use a numeric position when that clock is absent or short. MP4 works for [H.264 and H.265](#h264-and-h265) only. MKV is refused.
