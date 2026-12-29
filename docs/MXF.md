# MXF masters

MXF support is in beta. Hot/Splice replaces pictures or PCM sound in a finished MXF master and writes a new MXF.

## What works

| Part | Coverage |
| --- | --- |
| OP1a | Finished, self-contained files with one clip. Several partitions and extra data tracks are fine and are kept. |
| OP-Atom | DNxHD and DNxHR picture files. Sound in separate OP-Atom files stays as it is. |
| DNxHD | 1080p, 1080i with the top field first, and 720p. Also the 1440 × 1080 and 960 × 720 thin rasters. |
| DNxHR | LB, SQ, HQ, HQX and 444. A 444 fix has to match the master's color model, RGB or YCbCr. |
| ProRes | 422 Proxy, LT, 422, HQ, 4444 and 4444 XQ, in OP1a. |
| Sound | PCM repairs in OP1a at 16, 24 or 32 bits. |
| Timecode | Drop-frame and non-drop. You can place a fix by timecode or by frame number. |

Tests use files from DaVinci Resolve 21.2.2, FFmpeg and BBC bmx, plus one sample each from Premiere Pro and Compressor. No Media Composer file has been tested. No repaired MXF has been imported into an editing system yet, so test one of yours first.

## Make a repair

Export the fix from the same app with the same MXF settings as the master, then check the pair:

```sh
hotsplice check-donor master.mxf fix.mxf
hotsplice -i master.mxf -patch fix.mxf -at 01:00:10:00 new-master.mxf
```

The new file keeps the master's sound, data tracks, metadata and identifiers. The [agent tools](AGENT-SETUP.md) accept the same picture repairs. Use the command line for sound.

## OP-Atom with separate sound

Some editing systems write one picture file and one file per sound track. Keep them all in one folder. Hot/Splice finds each sound file by its identifier, checks its length and format, and records its hash in the plan. It never changes the sound files.

The repaired picture has the same identifiers as the master picture. Use it in place of the old picture file, with the same sound files. Keep the old picture out of that folder, or the editing system may link to the wrong one.

## What is refused

| Message mentions | What to do |
| --- | --- |
| Damaged, unfinished or inconsistent | Export the file again. Growing files and recordings that were cut short are refused. |
| Several clips | Export the programme as one clip. |
| Self-contained OP1a and OP-Atom files | Other operational patterns, such as OP1b and OP2a, are not supported. |
| Not DNxHD, DNxHR or ProRes | XDCAM, AVC-Intra, IMX, JPEG 2000 and uncompressed pictures are not supported. |
| A sound file is missing | Put every sound file of the OP-Atom clip beside the picture file. |
| Two files hold the same linked sound | Remove the extra copy from the folder. |
| Picture descriptors differ | Export the fix with the same app and settings as the master. |
| A peak level envelope | Picture repairs work. A sound repair would leave the stored levels wrong. |
| Several fixes in one pass | Repair an MXF one fix at a time. |

ProRes in OP-Atom, encrypted files and sound repairs in OP-Atom are also refused.

## Before delivery

Open the new file in the system that will receive it and run your usual QC. Hot/Splice compares every kept byte and decodes the pictures around the fix, or every picture with `--full-decode`. That does not test how another app reads the file.
