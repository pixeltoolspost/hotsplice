# MXF masters

> **Fixed in 0.10.1:** in 0.10.0, if an MXF's timecode track disagreed with the timecode stamps beside its pictures, or its timecode stopped before the picture did, a fix placed by timecode could land on the wrong frame and still pass the check. If you placed an MXF fix by timecode in 0.10.0, watch its start and end. Separately, a batch job that listed `at` twice used the last one. 0.10.1 refuses it.

Hot/Splice™ can replace pictures or PCM sound in a finished MXF master and write a new MXF. This page lists what we tested and what we haven't.

## What works

| Part | Coverage |
| --- | --- |
| OP1a | Finished, self-contained files with one clip. Several partitions and extra data tracks are fine and are kept. |
| OP-Atom | DNxHD and DNxHR picture files. Sound in separate OP-Atom files stays as it is. |
| DNxHD | 1080p, 1080i with the top field first, and 720p. Also the 1440 × 1080 and 960 × 720 thin rasters. |
| DNxHR | LB, SQ, HQ, HQX and 444. A 444 fix has to match the master's color model, RGB or YCbCr. |
| ProRes | 422 Proxy, LT, 422, HQ, 4444 and 4444 XQ, in OP1a. |
| Sound | PCM repairs in OP1a at 16, 24 or 32 bits. |
| Timecode | Drop-frame and non-drop. You can place a fix by timecode or by frame number. Use a frame number if Hot/Splice says the MXF's timecode disagrees, is ambiguous, or can't be read or checked. Above 30 fps, a file with only one frame, or a few frames from Resolve, can show that warning. The splice still works, because timecode comes from the master. |

Tests use files from DaVinci Resolve 21.2.2, FFmpeg and BBC bmx, Media Composer 24.2 (OP-Atom) and Adobe Media Encoder 9, plus one sample each from Premiere Pro and Compressor. Repaired Resolve OP1a files were imported back into Resolve 21.2.2 and read the same as their masters. No other editing system has been tested that way, so test one of yours first.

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

An MXF master takes one fix at a time. For a second fix, use the new file as the master and give the next one another name.

The new file keeps the master's sound, data tracks, metadata and identifiers. [Claude and other AI tools](AGENT-SETUP.md) can prepare the same picture repairs. Use the command line for sound.

## OP-Atom with separate sound

Some editing systems write one picture file and one file per sound track. Keep them all in one folder. Hot/Splice finds each sound file by its identifier, checks its length and format, and records its hash in the plan. It never changes the sound files.

The repaired picture has the same identifiers as the master picture. Use it in place of the old picture file, with the same sound files. Keep the old picture out of that folder, or the editing system may link to the wrong one.

## What is refused

| Message mentions | What to do |
| --- | --- |
| Damaged, unfinished or inconsistent | Export the file again. Growing files and recordings that were cut short are refused. |
| Several clips | Export the program as one clip. |
| Self-contained OP1a and OP-Atom files | Other operational patterns, such as OP1b and OP2a, are not supported. |
| Not DNxHD, DNxHR or ProRes | XDCAM, AVC-Intra, IMX, JPEG 2000 and uncompressed pictures are not supported. |
| A sound file is missing | Put every sound file of the OP-Atom clip beside the picture file. |
| Two files hold the same linked sound | Remove the extra copy from the folder. |
| Picture descriptors differ | Export the fix with the same app and settings as the master. |
| A peak level envelope | Picture repairs work. A sound repair would leave the stored levels wrong. |
| Several fixes in one pass | Repair an MXF one fix at a time. |

ProRes in OP-Atom, encrypted files and sound repairs in OP-Atom are also refused.

## Before delivery

Open the new file in the system that will receive it and run your usual QC. Hot/Splice compares every byte it kept and decodes the pictures around the fix, or every picture with `--full-decode`. It can't tell you how another app will read the file.
