# MXF masters

> **Fixed in 0.10.1:** in 0.10.0, if an MXF's timecode track disagreed with the timecode stamps beside its pictures, or its timecode stopped before the picture did, a fix placed by timecode could land on the wrong frame and still pass the check. If you placed an MXF fix by timecode in 0.10.0, watch its start and end. Separately, a batch job that listed `at` twice used the last one. 0.10.1 refuses it.

Inspection reports recognized picture descriptor transfer characteristics as `picture_transfer_characteristic` using H.273 codes. PQ (16) and HLG (18) set `has_hdr_signaling`. Rec.709 (1) is SDR. Without a recognized code, `has_hdr_signaling` is false, which does not mean the picture is SDR.

Hot/Splice™ can replace pictures or PCM sound in a finished MXF master and write a new MXF. This page lists what we tested and what we haven't.

## What works

| Part | Coverage |
| --- | --- |
| OP1a | Finished, self-contained files with one clip. Several partitions and extra data tracks are fine and are kept. |
| OP-Atom | DNxHD and DNxHR picture files. Sound in separate OP-Atom files stays as it is. |
| DNxHD | 1080p, 1080i with the top field first, and 720p. Also the 1440 × 1080 and 960 × 720 thin rasters. |
| DNxHR | LB, SQ, HQ, HQX and 444. A 444 fix has to match the master's color model, RGB or YCbCr. |
| ProRes | 422 Proxy, LT, 422, HQ, 4444 and 4444 XQ, in OP1a. |
| XDCAM | MPEG-2 in OP1a: 1080i with the top field first, 1080p and 720p, in 4:2:2 or 4:2:0. A fix replaces [whole groups of pictures](#xdcam). |
| D-10 / IMX | Fixed-size 30, 40 and 50 Mb/s frames in OP1a, at 625/50 or 525/59.94 with the top field first. See [D-10 picture and sound](#d-10-picture-and-sound). |
| AVC-Intra | Class 50, 100 and 200 in OP1a, 1080i with the top field first, 1080p and 720p. A fix can start and end [at any frame](#avc-intra). |
| UHD AVC-Intra and XAVC-I | [Picture repair with FFmpeg verification](#uhd-avc-intra-and-xavc-i) in selected progressive 10-bit 4:2:2 OP1a modes. |
| Other AVC picture | [Sound-only repairs](#sound-only-repair-with-unsupported-avc-picture) in qualified frame-wrapped OP1a files, including some AVC Long GOP and XAVC files. |
| JPEG 2000 | Whole progressive frames in OP1a, at 8, 10, 12 or 16 bits. A fix can start and end [at any frame](#jpeg-2000). |
| Sound | PCM repairs in OP1a at 16, 24 or 32 bits. |
| Timecode | Drop-frame and non-drop. You can place a fix by timecode or by frame number. Use a frame number if Hot/Splice says the MXF's timecode disagrees, is ambiguous, or can't be read or checked. Above 30 fps, a file with only one frame, or a few frames from Resolve, can show that warning. The splice still works, because timecode comes from the master. |

Tests use files from DaVinci Resolve 21.2.2, FFmpeg and BBC bmx, Media Composer 24.2 (OP-Atom) and Adobe Media Encoder 9, plus one sample each from Premiere Pro and Compressor. Repaired Resolve OP1a files were imported back into Resolve 21.2.2 and read the same as their masters. No other editing system has been tested that way, so test one of yours first.

The D-10/IMX bitrate, cadence and PCM matrix, long-GOP AVC sound repair, and AVC-Intra 300 and 480 modes were exercised with generated files. Selected AS-11 and IMX samples and one specific UHD XAVC-I camera mode also went through repair and verification. Broadcaster ingest and audio containing real Dolby E payloads were not tested.

QuickTime supports a smaller set of narrow DNxHD exports. See [DNxHD MOV files from editing apps](FORMATS.md#files-from-editing-apps).

## Make a repair

Export the fix from the same app with the same MXF settings as the master, then check the pair:

```sh
hotsplice describe master.mxf
hotsplice check-donor master.mxf fix.mxf
```

`describe` tells you which type of MXF you have. Export the fix as the same one. This is the start of the answer for one of our test files:

```text
DNxHR HQ in MXF OP1a
```

In DaVinci Resolve, the **Format** is **MXF OP1A** or **MXF OP-Atom**. If the fix is a MOV, `check-donor` says so:

```text
The fix doesn't match the master.
Your master: MXF OP1a.
Your fix: QuickTime MOV.
To fix it: Set the file format to MXF OP1a. Then export the fix again.
```

When you see `The picture settings match.`, make the new file. End its name in `.mxf`.

```sh
hotsplice -i master.mxf -patch fix.mxf -at 01:00:10:00 new-master.mxf
```

For a sound fix in an OP1a master, use a WAV:

```sh
hotsplice -i master.mxf -audio dialogue.wav -map-a 1.1=1.1 -at 01:00:03:00 sound-fixed.mxf
```

To make several fixes in one new file, write a [fix list](FIX-LISTS.md) and end both names in `.mxf`:

```sh
hotsplice splice-many master.mxf fixes.json all-fixed.mxf
```

An OP1a list can mix picture and sound fixes. Picture fixes come from MXF files. Sound can come from a WAV or an MXF. An OP-Atom list takes picture fixes only.

The new file keeps the master's sound, data tracks, metadata and identifiers. [Claude and other AI tools](AGENT-SETUP.md) can prepare the same picture repairs, and fix lists with sound. For a single sound fix, use the command line.

## Sound-only repair with unsupported AVC picture

Use the single-repair `-audio` command when a finished, self-contained MXF OP1a master has frame-wrapped AVC picture and supported PCM. The file must have one clip, a continuous timeline, complete partitions and an index that addresses every picture edit unit. Picture repairs and fix lists still require a supported picture codec. If the master has an ambiguous timecode, use `-at-sample` to place the fix directly in the PCM.

Preview the sample range and channel map with `--dry-run`, then run the command without that option. The new file has the same byte length as the master. Hot/Splice verifies that every byte outside the routed audio samples matches, including the picture, index and ANC. The preview and result say **Picture copied unchanged, not checked.** The picture payload is treated as opaque, and `--full-decode` is unavailable for this workflow. The ST 337 carrier check still applies and any PSE declaration is kept.

Tests used generated AVC Long GOP files labelled AS-11 X1, X3, X4 and X9, plus a Sony XAVC 4096×2160 sample at 25 fps. The Sony sample used AVC Intra picture. See [broadcast delivery metadata](#broadcast-delivery-metadata) for delivery checks after editing.

## D-10 picture and sound

Export the fix with the same picture settings as the master. Every supported D-10 picture stands alone. The file needs a constant-size edit-unit index, a footer and a random index pack (RIP). A picture can carry its own timecode or other user data. Hot/Splice refuses a picture fix when it cannot preserve that data safely.

D-10/IMX picture repairs and saved-plan verification require [an FFmpeg picture check](VERIFICATION.md#check-the-pictures-with-another-decoder). Use `--picture-check ffmpeg` or supply the full path to a working FFmpeg. Archive verification uses the same picture check. A missing decoder or a failed picture check prevents publication. Sound-only repairs leave the picture bytes intact and need no decoder.

D-10 sound uses eight physical AES3 slots. Hot/Splice supports files with the first four or all eight slots valid and 16- or 24-bit integer PCM at 48 kHz. Use a numbered channel map such as `-map-a 1.4=1.1` to put a mono fix into channel 4. At 525/59.94, placement by frame uses the stored five-frame audio cadence. Use a frame or sample number for that rate.

Repairs preserve the AES3 channel numbers, flags and untouched slots. Hot/Splice recomputes active parity on edited samples. It refuses an audio route when it finds an ST 337 preamble such as Dolby E on the selected carrier, or when the selected AES3 channel has invalid parity, invalid status or non-PCM signalling. Some AS-11 UK DPP SD files have no usable AES3 parity on any active channel. Hot/Splice refuses every sound repair on those files. Picture-only fixes preserve the master's sound bytes, including any existing sound errors.

## Broadcast delivery metadata

For MXFs labelled AS-11 UK DPP HD, UK DPP SD, X1, X2, X6, X7 or X8, `describe` reports the label it reads from the file. For example, it can show `Labelled AS-11 UK DPP HD, 2 parts, PSE: passed.` JSON includes the specification identifiers, the AS-11 shim name when present, and the start and exclusive end of each readable part. Loudness is carried over from the master. PSE is also carried over unless you select `--pse-not-tested`. The repair and saved-plan verification receipts report the declaration in the new file. Hot/Splice never runs a PSE test.

Hot/Splice keeps the master's AS-11 metadata, embedded header XML and segmentation. Check affected parts when a fix crosses a boundary or touches filler. Run PSE again after a picture fix and measure the finished mix after a sound fix where the master declares a loudness standard. When the master has ANC or VBI, the output carries those tracks from the master. Check embedded and separate captions if the dialogue changes.

An MXF with XML in a separate generic stream partition is refused. If `check-donor` reports an Active Format Descriptor (AFD) difference, export the fix with the master's AFD setting. Use the master's writer and picture settings even when the labels match.

## XDCAM

Most XDCAM pictures are stored as changes from the pictures around them. A fix has to replace whole groups of pictures, usually 12 to 15 frames each. If your range doesn't line up, Hot/Splice names the closest one that does.

1. Run `hotsplice --json inspect master.mxf`. For the start, take the last of the `cut_points` at or before your first frame.
2. For the end, take the first of the `range_end_points` after your last frame. If that list is missing, use the first of the `cut_points` after your last frame, or the total in `frames` if there is none.
3. Export from the start up to the frame before the end. Use the master's codec settings, bit rate and GOP length.
4. Run `hotsplice check-donor master.mxf fix.mxf`.

In many XDCAM files only the first group is closed, which means the later ones borrow from the group before them. A fix can start at any group in such a file, but it has to run to the end of the file or stop just before a closed group. Choose closed GOP in the master's export, if you can, to make later fixes shorter.

Hot/Splice has no decoder for XDCAM. It checks the stored pictures, their order and the index that players use to jump to a frame. For XDCAM HD, you can add `--picture-check ffmpeg` to have [your own FFmpeg compare every picture](VERIFICATION.md#check-the-pictures-with-another-decoder). D-10/IMX picture repairs require this check. Play both cuts. The levels check doesn't run either, so compare the brightness at both cuts.

The new pictures keep what their encoder wrote inside them, including the timecode at the start of each group. The one exception is described below. Players use the timecode track of the MXF, which comes from the master.

### Timecode inside every picture

Premiere Pro, Adobe Media Encoder and Sony Vegas also write a timecode into every XDCAM picture (SMPTE 328M). When the master has one, each new picture gets the bytes that the master shows at the same frame, so the count runs on through the repair. This changes five bytes in each new picture: the hours, minutes, seconds, frames and drop-frame mark, and the fixed bits between them. Every other byte is the fix's, and the picture's length stays the same. Hot/Splice doesn't calculate a timecode or correct the master's. If the master's pictures count another way than its timecode track, they still do afterward.

The preview and the result say so when this happens, and the check before the file is saved compares those five bytes with the master and the rest with the fix.

The fix needs this timecode too, whatever time it shows. An export from the application and settings that made the master should have it. Hot/Splice refuses the repair when:

- only the fix or only the master has the timecode, or some pictures in the range don't
- it isn't stored as those applications store it: one "time code 1" block right before the picture data, with no user bits or other flags
- the master's timecode doesn't count up frame by frame through the range and the frame on each side of it
- the master's timecode starts again at zero in every group, as in the Vegas file, and the fix has its groups at other frames

Tests use pictures encoded by FFmpeg and wrapped by FFmpeg and bmx, at 23.976, 25, 29.97 and 59.94 fps. We also repaired sample files that others have published:

- **Repaired:** Canon XF100, XF105 and XF300 camera files, a Sony XDCAM Transfer file and two Avid files, at 25 or 29.97 fps. No fix came from a second export. The fixes were other pictures from the same file or changed copies of them. The Avid files took only a fix as long as the whole master.
- **Repaired, with a timecode inside every picture:** three Premiere Pro files (two from 5.0, one from 13.0), one Adobe Media Encoder 12.1 file and one Sony Vegas 7.0 file, at 23.976, 25, 29.97 and 59.94 fps. The fixes were changed copies of the same file that showed another time. One of the Premiere Pro files took only a fix as long as the whole master. No fix came from a second export. Newer versions of these applications haven't been tested.
- **Refused:** the Sony disc camera file has data inside its pictures that Hot/Splice doesn't recognize. New pictures would lose or misplace it.
- **Not tested:** files from DaVinci Resolve.

Test one of yours before you rely on it.

These are refused:

- IMX, standard definition and XDCAM in a MOV
- Pictures stored as separate fields, and interlaced pictures with the bottom field first
- A file that stores pictures before or after the part it shows
- Captions, or data that Hot/Splice doesn't recognize, stored inside the new pictures or the ones they replace. [Timecode](#timecode-inside-every-picture) is accepted in one form.
- A fix with longer groups, more B-frames, or a bit rate or buffer size that differs from the master's
- A fix that needs more data at once than the master's settings let a decoder hold
- A fix whose last picture also ends its video stream, unless it replaces the end of the master. Export it with one more GOP at the end, then leave that GOP out.

## AVC-Intra

Every AVC-Intra picture stands alone, so a fix can start and end at any frame. Use the same encoder and class as the master. Hot/Splice compares the decoder settings (SPS and PPS) stored in the pictures and refuses a fix whose settings differ.

Some files repeat those settings in every picture, and others store them only in the first. If the picture you replace holds them, the new one has to hold them too. Otherwise a player that starts there would have nothing to decode with.

Hot/Splice has no decoder for AVC-Intra. It checks every stored picture and slice. Add `--picture-check ffmpeg` to have [your own FFmpeg compare every picture](VERIFICATION.md#check-the-pictures-with-another-decoder), and play both cuts. The levels check doesn't run.

Tests use pictures encoded by x264 and wrapped by FFmpeg and bmx, at 23.976, 25, 29.97, 50 and 59.94 fps. Cameras often store interlaced AVC-Intra as two separate fields. We had no such file, so the tests rebuild one from x264 pictures.

We also repaired sample files that others have published:

- **Repaired:** a Premiere Pro 8.2 file (AVC-Intra 50, 720p at 23.976 fps), a Premiere Pro 6.0 file (AVC-Intra 100, 1080p at 29.97 fps), and files from another MXF writer (AVC-Intra 50 and 100, 1080i). A Sony PXW-FS7 camera file also works. The camera calls its format XAVC, and its pictures follow the AVC-Intra 100 rules. The fixes were other pictures from the same file, not a second export.
- **Refused:** Panasonic P2 camera files. They are OP-Atom, and they have no list of their partitions (RIP) at the end.
- **Not tested:** files from DaVinci Resolve.

These are refused:

- Long-GOP H.264 and other unqualified AVC picture modes. For class 200, use bmx wrapping. FFmpeg uses a different label for those files.
- AVC-Intra in a MOV or in OP-Atom
- Interlaced pictures with the bottom field first
- Files with no decoder settings in the first picture
- A fix whose last picture also ends its video stream, unless it replaces the end of the master. Export it one frame longer, then leave that frame out.
- A timecode stored inside the new pictures, or inside the ones they replace

### UHD AVC-Intra and XAVC-I

Use frame-wrapped MXF OP1a with progressive 2160-line, 10-bit 4:2:2 High 4:2:2 Intra pictures. Hot/Splice checks the sizes of all stored pictures to identify the supported class 300 and 480 operating points. The supported rates are 23.976, 25, 29.97, 50 and 59.94 fps. The fix must match the master's class, decoder settings and MXF picture descriptor.

For these classes, use limited-range SDR, PQ or HLG with matching H.264 and MXF colour tags. Hot/Splice checks any mastering display values against the pictures. There is also a specific Sony XAVC-I 4096×2160, 25 fps, 250 Mb/s SDR mode with BT.709 transfer declared in MXF and unspecified primaries and matrix. This mode was tested using other frames from a separate copy of the same clip.

Include `--picture-check ffmpeg` when applying or verifying a UHD AVC picture repair. Hot/Splice publishes the file only after your FFmpeg matches every decoded output frame to the corresponding master or fix frame. The PCM-only workflow remains available for files with qualified wrapping and sound.

## JPEG 2000

Every JPEG 2000 picture stands alone, so a fix can start and end at any frame. The picture can be 4:2:0, 4:2:2 or 4:4:4 YCbCr, or RGB. Use the same encoder and settings as the master, including lossy or lossless. Hot/Splice compares the coding settings stored in the pictures and refuses a fix whose settings differ.

It has no decoder for JPEG 2000. It checks the headers of every picture and that each tile is present with its declared length. Damage inside a tile can still pass. Add `--picture-check ffmpeg` to have [your own FFmpeg compare every picture](VERIFICATION.md#check-the-pictures-with-another-decoder), and play both cuts. The levels check doesn't run.

Tests use pictures encoded by FFmpeg and wrapped by FFmpeg and bmx, from 1280 × 720 to 3840 × 2160 at 23.976, 24, 25 and 50 fps. **No JPEG 2000 file has been repaired as an editing system wrote it.** The one published file we could open, from an AmberFin system, needs new pictures of the same stored length, which JPEG 2000 rarely gives. We could repair its pictures after bmx wrapped them again. We had no file from DaVinci Resolve or Premiere Pro.

These are refused:

- Files made for IMF or a DCP. Their package lists a checksum for each file, so one new file would no longer match its package.
- High-throughput JPEG 2000 (HTJ2K), including files outside a package
- Interlaced pictures, and pictures with an alpha channel
- JP2 files inside an MXF. FFmpeg writes those unless you add `-format j2k`.
- JPEG 2000 in a MOV or in OP-Atom

Keep the complete package together. Hot/Splice does not rebuild package lists or their checksums.

## OP-Atom with separate sound

Some editing systems write one picture file and one file per sound track. Keep them all in one folder. Hot/Splice finds each sound file by its identifier, checks its length and format, and records its hash in the plan. It never changes the sound files.

The repaired picture has the same identifiers as the master picture. Use it in place of the old picture file, with the same sound files. Keep the old picture out of that folder, or the editing system may link to the wrong one.

## What is refused

| Message mentions | What to do |
| --- | --- |
| Damaged, unfinished or inconsistent | Export the file again. Growing files and recordings that were cut short are refused. |
| Several clips | Export the program as one clip. |
| Self-contained OP1a and OP-Atom files | Other operational patterns, such as OP1b and OP2a, are not supported. |
| Unsupported picture codec or profile | Check the supported profiles above, including qualifying D-10/IMX. Hot/Splice refuses uncompressed pictures. |
| A sound file is missing | Put every sound file of the OP-Atom clip beside the picture file. If the message lists files that Hot/Splice couldn't read, the missing sound may be in one of them. Close them in other programs, and check that you can open them. |
| Two files hold the same linked sound | Remove the extra copy from the folder. |
| Picture descriptors differ | Export the fix with the same app and settings as the master. |
| A peak level envelope | Picture repairs work. A sound repair would leave the stored levels wrong. |

ProRes in OP-Atom, encrypted files and sound repairs in OP-Atom are also refused.

## Before delivery

Open the new file in the system that will receive it and run your usual QC. Hot/Splice compares every byte it kept and decodes the pictures around the fix, or every picture with `--full-decode`. It doesn't decode XDCAM, AVC-Intra or JPEG 2000. It can't tell you how another app will read the file.
