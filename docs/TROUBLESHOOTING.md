# Troubleshooting

Find the message you see. When a message says your fix, master or list was refused, no new movie was written and your files weren't changed.

Hot/Splice™ sometimes calls your fix the **donor** or the **patch**. Some messages end with a technical `Reason:`. You can ignore it, but include it if you report a bug.

[The fix doesn't match](#the-fix-doesnt-match) · [Levels](#the-levels-look-wrong) · [Position and timecode](#position-and-timecode) · [Sound](#sound) · [Files it can't open or read](#files-it-cant-open-or-read) · [Saving the new movie](#saving-the-new-movie) · [Plans](#plans) · [After a write](#after-a-write)

Other pages cover [install problems](INSTALL.md#if-something-goes-wrong), [fix lists](FIX-LISTS.md#if-the-list-is-refused), [MXF](MXF.md#what-is-refused), and [Claude](CLAUDE-SETUP.md#if-something-goes-wrong) and [other AI tools](AGENT-SETUP.md#if-something-goes-wrong).

## The fix doesn't match

| Message | What to do |
| --- | --- |
| `The fix doesn't match the master.` | Read the lines under it. They list what your master has, what your fix has and what to set. Change that in your export settings and export again. [Match your export](MATCH-YOUR-EXPORT.md) shows where the settings are. |
| `Your fix: no HDR mastering display setting` | The master has HDR10 values and the fix doesn't. See [fix an HDR10 master](HDR10.md). |
| `Your master: MXF OP1a.` with `Your fix: QuickTime MOV.` | Export the fix as the same kind of file as the master. |
| `The replacement is longer than the master.` | Export only the frames you want to replace. |

If the settings look the same and it's still refused, export the fix from the application and version that made the master, with the same preset. Two applications can write the same format in different ways.

## The levels look wrong

| Message | What to do |
| --- | --- |
| `The fix looks like it was exported at full data levels and the master at video levels.` | Export again with **Data Levels** set to **Video**. |
| `The fix looks like it was exported at video data levels and the master at full levels.` | Export again with **Data Levels** set to **Full**. |
| `The fix is much lighter or darker than the pictures it replaces.` | Check the color space, gamma and data levels in your export. |
| `The levels of this fix look wrong, as the warning says. Keep them anyway? Type yes to accept.` | Type `yes` only if you meant to change the levels, such as for a new grade. In a script, add `--accept-levels`. |

[Data levels](MATCH-YOUR-EXPORT.md#data-levels) explains the check, what it can miss and when it stops a good fix.

## Position and timecode

| Message | What to do |
| --- | --- |
| `Enter the first frame to replace with -at FRAME or -at TIMECODE.` | Add where the fix starts, such as `-at 01:00:04:00`. |
| `The patch runs past the end of the master.` | Check the start timecode. If it's right, the fix is too long. |
| `The linked timecode does not cover this label in the master.` | That timecode isn't in the master. Check the hour first. A master that starts at `01:00:00:00` has no `02:00:04:00`. |
| `Use 24 fps non-drop timecode with colons and a frame from 00 through 23.` | The frame number is too high for the frame rate, or you typed a semicolon for a master that isn't drop-frame. The message names your master's rate. |
| `This drop-frame label is skipped.` | Drop-frame timecode has no such number. Use the one the message suggests, or a frame number. |
| `The master has no matching picture timecode. Use a zero-based frame with -at.` | Use a frame number, such as `-at 96`. The first frame is 0. |
| `This range doesn't fit both files.` | The range is longer than your fix, or it ends before it starts. Remember that the end number is the frame after the last one you replace. |
| `Master timecode is present but is not linked to the picture.` | The master came that way and the new file keeps it. Place the fix by frame number. |
| `Master timecode does not match the picture clock.` | The master's timecode runs at a different rate from its picture. The new file keeps it. Place the fix by frame number, and ask whether the delivery needs the timecode corrected. |
| `Master timecode does not cover every displayed frame.` | The master's timecode stops before the picture does. Use a frame number after that point. |
| `The MXF holds two timecodes and they disagree.` | The timecode track and the stamps beside the pictures give different times, and Hot/Splice can't tell which is right. Find the frame by eye and place the fix by frame number, or export the file again. |
| `Hot/Splice can't read part of the MXF that may hold a second timecode.` | The timecode may be right, but Hot/Splice can't confirm it. Place the fix by frame number. |
| `The MXF timecode is ambiguous.` | The MXF has more than one timecode track, its timecode doesn't fit its frame rate, the stamps beside its pictures don't say which rate they were written for, or they could name more than one frame. That happens with a single frame above 30 fps. Place the fix by frame number. |
| `Hot/Splice can't check the MXF timecode at this frame rate.` | This happens above 60 fps. The timecode may be right. Place the fix by frame number. |

## Sound

| Message | What to do |
| --- | --- |
| `The audio sample formats differ. Export the donor at the master's sample rate and bit depth.` | Run `hotsplice describe master.mov` for the sample rate. A 16-bit WAV won't go into a 24-bit master. |
| `Master layout L/R. Donor layout C. Use -map-a to select the matching channel slots explicitly.` | You have a mono fix and a stereo master. Say which channel it goes to, such as `-map-a 1.1=1.1` for the left. |
| `An audio map names a track that is absent.` | Run `describe` and check the track numbers. The master is on the left of the `=`. |
| `The patch runs beyond the master's displayed audio.` | The fix would run past the end. Check the start, or export a shorter fix. |
| `Fades require integer PCM.` | Leave out `--fade`, or use integer PCM for both files. |
| `--fade doesn't work with this command.` | Fades are for sound only. Picture and sound fixes are separate runs. |
| `A DNx MOV is unqualified as a PCM donor. Export the patch as PCM audio.` | Export the sound as a WAV. The same goes for a CineForm MOV. |

## Files it can't open or read

| Message | What to do |
| --- | --- |
| `Couldn't open the donor. Check the file path and permissions.` | The name or folder is wrong. Run `ls` on Mac or Linux, or `dir` on Windows, to see what's in the folder you're in. |
| `Hot/Splice could not open master.mov. Check that it exists and that you can read it, then select it again.` | The same problem, with the file named. |
| `master.mov is in use by another program.` | On Windows, another program has the file open and won't let Hot/Splice read it. It may still be exporting. Close the file there, or wait until the export has finished. |
| `master.mov was moved or replaced while Hot/Splice was using it.` | The file, or a folder it's in, was moved, renamed or replaced during the repair. No new movie was saved. Put it back, or make a new plan from the new files. |
| `The output folder was moved or replaced while Hot/Splice was working` | No new movie was saved. Leave the output folder where it is until the repair has finished. |
| `This is a link, not the file itself.` | On Windows, choose the file that the link points to. |
| `Reason: unsupported QuickTime brand.` | The file isn't a kind of MOV or MP4 that Hot/Splice reads. MP4 works for [H.264 and H.265](FORMATS.md#h264-and-h265) only. |
| `expected supported ProRes video description` | The MOV holds a kind of video Hot/Splice doesn't work with, such as AV1. See [formats](FORMATS.md). |
| `This master can only be cut at certain keyframes` | Export a fix that covers the range in the message. |
| `The fix can only be cut at certain keyframes` | Export the fix again so it starts on the first frame you're replacing and ends on the last. |
| `The H.264 encoder settings in the file header differ.` (or H.265) | Export the fix with the preset and application version that made the master. |
| `A picture in the fix appears to be missing slices.` | Part of a picture in the selected fix may be missing. Export the fix again and check it before using it. |
| `Earlier display settings can carry into the cut.` | Match the start frame number and earlier settings in both files. For the [supported display messages](FORMATS.md#h265-cut-points), a shorter fix can work when the keyframes at both cuts explicitly set those values. |
| `Hot/Splice has no H.264 decoder` (or H.265) | Use [`--picture-check`](VERIFICATION.md#check-the-pictures-with-another-decoder) in place of `--full-decode`. |
| `The picture check can't run, so nothing was started.` | Read the reason after it. Install FFmpeg 6 or later, give the full path to it, or use `--picture-check apple` for MOV and MP4 on a Mac. D-10/IMX and UHD AVC picture repairs require FFmpeg. |
| `The picture check failed.` | No new movie was saved. The rest of the message names the picture or the decoder's error. Play that part of the master and the fix. If one of them is damaged, export it again. |
| `cinema package (DCP)` or `made for an IMF package` | Hot/Splice can't repair the package. Its file list includes checksums, so a changed picture file alone would not match. Keep the package together. |
| `High-throughput JPEG 2000 (HTJ2K) can't be repaired.` | This format is unsupported, whether it is in a package or a standalone file. |
| `This DNxHD type stores a narrower picture. Hot/Splice doesn't support it in a MOV.` | See the [DNxHD types that are refused](FORMATS.md#files-from-editing-apps). |
| A Resolve 720p 100 sample entry, pixel aspect, track size or aperture refusal | The MOV's size labels differ from the tested Resolve export. Match the master and export both files with the same Resolve settings. See the [720p 100 requirements](FORMATS.md#files-from-editing-apps). |
| `The track uses an external or unsupported media reference. Export a self-contained MOV.` | The movie points to media in other files. Export it again as a self-contained movie. |
| `This MXF is damaged, unfinished or inconsistent.` | Export the file again. See [MXF](MXF.md#what-is-refused). |
| `Choose a separate movie for the replacement.` | You gave the master twice. |
| `Unknown command or option` | Check the spelling. If a file name starts with a dash, put `./` in front of it. If it has a space in it, put quotes around it. |

## Saving the new movie

| Message | What to do |
| --- | --- |
| `The destination already exists. Choose a new output filename.` | Hot/Splice never replaces a file. Choose another name. |
| `Hot/Splice could not open the output folder.` | The folder doesn't exist or you can't write to it. Hot/Splice doesn't make folders. |
| `preflight destination free space: No space left on device` | The new movie is about as big as the master. Free some space or save to another drive. |
| `This exFAT destination cannot safely publish a new file. Choose an APFS destination` | On a Mac, save to an APFS drive. You can copy the finished movie to the exFAT drive afterward. |
| `This destination cannot publish a new file without risking overwrite.` | The drive can't give the finished file its name safely. On a Mac, use an APFS drive. On Linux, use ext4. |

If the disk filled up partway through, look for a leftover temporary file in the output folder before you try again. See [recovery](USER-GUIDE.md#recover-after-an-interruption).

On Linux, the drive also has to support hard links, and Hot/Splice needs access to `/proc/self/fd`.

## Plans

| Message | What to do |
| --- | --- |
| `This plan was edited, or the master or fix has changed since you made it. Make a new plan.` | A plan only works with the exact files it was made from. Make a new one. |
| `This isn't a plan that Hot/Splice can read. Make a new plan.` | The file is empty, damaged or not a plan. Run `plan` again and save it under a new name. |
| `A value in this file is missing or has the wrong type.` | If you saved a plan with `--json`, save only its `plan_text`. |

## After a write

| What happened | What to do |
| --- | --- |
| `The media matched. A file attribute differs from the master.` | The picture and sound passed. A file tag, such as one your system adds, changed afterward. Add `--json` to see which. |
| You got an error and the new file is there anyway | Don't use it yet. Run `verify` with the plan first. See [recovery](USER-GUIDE.md#recover-after-an-interruption). |
| It says `Verified`, but the cut looks wrong | Hot/Splice checks what it copied. It can't see that a fix starts on the wrong frame. Compare the first and last timecode in the preview with your timeline. |

## Still stuck?

Open a [GitHub issue](https://github.com/pixeltoolspost/hotsplice/issues/new/choose) or email [jason@pixeltoolspost.com](mailto:jason@pixeltoolspost.com). Copy the exact message and say which app made each file. GitHub issues are public, so leave out client footage, names and file paths.
