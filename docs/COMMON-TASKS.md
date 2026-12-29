# Common tasks

Find the job you have, export the fix, and put it into a new copy of the master. Your original stays as it is.

**Picture:** [Fix a typo in a title](#fix-a-typo-in-a-title) · [Add a graphic you forgot](#add-a-graphic-you-forgot) · [Replace an offline or glitched shot](#replace-an-offline-or-glitched-shot)

**Sound:** [Replace one line or one channel](#replace-one-line-or-one-channel) · [Replace a whole stem or mix](#replace-a-whole-stem-or-mix)

**Both:** [Put several fixes in one new master](#put-several-fixes-in-one-new-master)

**Every job:** [What to export](#what-to-export) · [Find the frame or timecode](#find-the-frame-or-timecode) · [Preview before writing](#preview-before-writing) · [Check the new file](#check-the-new-file) · [If it refuses the fix](#if-it-refuses-the-fix)

## Two ways to do each job

**Guided mode.** Run `hotsplice` with nothing after it. It asks one question at a time, shows the edit, and writes only after you type `yes`. Each task below lists your answers in order, except for [several fixes](#put-several-fixes-in-one-new-master), which needs a command. To enter a file, drag it into the Terminal window and press Enter.

**One command.** Open Terminal in the folder that holds your files and run the command shown. It writes the new movie straight away. [Preview it first](#preview-before-writing) if you want to look before it writes.

The examples use a 24 fps master that starts at `01:00:00:00`. Swap in your own file names and timecodes. The last name in each command is the new movie, and it must be a name that isn't in use.

## Fix a typo in a title

**You need:** the master, and `title.mov`, an export of only the frames where the title shows. See [what to export](#what-to-export).

**Guided answers:**

1. Drag in the master.
2. Drag in `title.mov`.
3. Press Enter for a picture fix.
4. Type the timecode where the title starts, such as `01:00:04:00`.
5. Press Enter to accept the suggested name.
6. Read the edit it shows, then type `yes`.

**One command:**

```sh
hotsplice -i master.mov -patch title.mov -at 01:00:04:00 title-fixed.mov
```

**Check it:** read the title in the new movie, then step through the first and last frame of the fix. If the title fades, make sure your export covers the whole fade.

## Add a graphic you forgot

**You need:** the master, and `graphic.mov`, an export of the finished shot with the graphic turned on. Hot/Splice replaces whole frames. It does not lay a graphic over the old picture, so export the full picture and not the graphic alone.

**Guided answers:** the same six as [fixing a title](#fix-a-typo-in-a-title), with `graphic.mov` and the timecode where your export starts.

**One command:**

```sh
hotsplice -i master.mov -patch graphic.mov -at 01:00:03:00 graphic-fixed.mov
```

**Check it:** play across both joins. The shot under the graphic should match the frames on either side in color and position.

## Replace an offline or glitched shot

**You need:** the master, and `shot.mov`, a fresh export of the bad range. For an offline clip, relink it first. The fix can be one frame, one shot or a longer run of shots.

**Guided answers:** the same six as [fixing a title](#fix-a-typo-in-a-title), with `shot.mov` and the timecode of the first bad frame.

**One command:**

```sh
hotsplice -i master.mov -patch shot.mov -at 01:00:06:00 shot-fixed.mov
```

If your export has extra frames at the head or tail, use a plan. It lets you choose the exact frames. Here the fix replaces master frames 144 through 155 and skips the first six frames of the export.

```sh
hotsplice plan master.mov shot.mov 144 156 6 > shot-plan.json
hotsplice apply shot-plan.json shot-trimmed.mov
```

The three numbers are the first master frame, the frame after the last one, and the first frame to use from your export. The `>` replaces an existing `shot-plan.json` without asking.

**Check it:** play from a few frames before the shot to a few frames after it. Look for a repeated or missing frame at each join.

## Replace one line or one channel

**You need:** the master, and `dialogue.wav`, the corrected section as uncompressed PCM. Use the master's sample rate and bit depth. This example uses a mono file.

**Guided answers:**

1. Drag in the master.
2. Drag in `dialogue.wav`.
3. Type the timecode where the line starts, such as `01:00:03:00`.
4. Type which channel to change. `1.1=1.1` puts channel 1 of the fix on track 1, channel 1 of the master. For channel 3 of track 1, type `1.3=1.1`.
5. Press Enter to accept the suggested name.
6. Read the edit it shows, then type `yes`.

If the sound is in a MOV, type `audio` when it asks what the fix should change.

**One command:**

```sh
hotsplice -i master.mov -audio dialogue.wav -map-a 1.1=1.1 -at 01:00:03:00 dialogue-fixed.mov
```

The change starts and ends with a hard cut. Add `--fade 240` to blend 240 samples at each edge, which is 5 milliseconds at 48 kHz. Fades need integer PCM.

```sh
hotsplice -i master.mov -audio dialogue.wav -map-a 1.1=1.1 -at 01:00:03:00 --fade 240 dialogue-faded.mov
```

**Check it:** listen across both joins for a click or a jump in level. Then listen to the other channels.

## Replace a whole stem or mix

**You need:** the master, and `mix.wav`, the full-length replacement with the master's sample rate and bit depth. It has to start at the same point as the master's sound and must not run past the end.

**Guided answers:**

1. Drag in the master.
2. Drag in `mix.wav`.
3. Type `0` to start at the first frame.
4. Press Enter to match the channels automatically. If the master has more than one audio track, type the channels instead. `2.1-2=1.1-2` puts a stereo stem on track 2.
5. Press Enter to accept the suggested name.
6. Read the edit it shows, then type `yes`.

**One command:**

```sh
hotsplice -i master.mov -audio mix.wav -map-a 1.1-2=1.1-2 -at 0 mix-fixed.mov
```

If the replacement is shorter than the master's audio, the old sound stays after it ends.

**Check it:** check sync near the start, middle and end, and listen to the last few seconds.

## Put several fixes in one new master

**You need:** a MOV master, and an export for each fix. You can mix picture and sound, up to 32 fixes. Each fix is the same kind of export as in the tasks above. An MXF master takes one fix at a time.

**1. Write the list.** In a plain text editor, save this as `fixes.json` in the folder with your files. This one fixes a one-second title, a half-second shot and one second of dialogue.

```json
[
  {"kind": "picture", "donor": "title.mov", "first": "01:00:04:00", "end": "01:00:05:00", "donor_first": 0},
  {"kind": "picture", "donor": "shot.mov", "first": "01:00:06:00", "end": "01:00:06:12", "donor_first": 0},
  {"kind": "audio", "donor": "dialogue.wav", "at": "01:00:03:00", "donor_first": 0, "samples": 48000, "map": "1.1=1.1"}
]
```

`donor` is the file with the fix. `first` is the first frame to replace. `end` is the frame *after* the last one. If your export has extra frames at the head, put that number in `donor_first`. For sound, `samples` is the length, and 48000 is one second at 48 kHz. `map` names the channels, the same way as in [one line or one channel](#replace-one-line-or-one-channel).

**2. Preview it.** Nothing is written.

```sh
hotsplice splice-many --dry-run master.mov fixes.json all-fixed.mov
```

**3. Write it.** This starts right away.

```sh
hotsplice splice-many master.mov fixes.json all-fixed.mov
```

If one fix doesn't match, Hot/Splice tells you which one and writes nothing. Two picture fixes can't share a frame. Two sound fixes can't share the same channel at the same moment. Sound fixes in a list start and end with a hard cut.

**Check it:** go through your list and check both joins of every fix. To save a plan and verify the movie again later, see [several fixes to one master](CLI.md#several-fixes-to-one-master).

## What to export

Ask Hot/Splice what the master is, then match it in your editor's export settings.

```sh
hotsplice describe master.mov
```

For a picture fix, match these:

| Setting | What to use |
| --- | --- |
| Container | The same as the master, QuickTime MOV or MXF |
| Codec | The same codec and type as the master, such as ProRes 422 HQ or DNxHR HQ |
| Frame size | Same width, height and pixel aspect |
| Frame rate | Exactly the same. 23.976 and 24 are different. |
| Scan | Same progressive or interlaced field order |
| Color | Same color space, gamma and HDR tags |
| Alpha | On only if the master has it |
| Range | Only the frames to replace |
| Sound | Not needed. The master's sound is kept. |

For a sound fix, export uncompressed PCM as WAV or MOV. Match the sample rate, the bit depth, and integer or float.

DNx and CineForm masters have [extra limits](FORMATS.md#dnxhd-and-dnxhr-mov). For CineForm, write the master and the fix with the same version of FFmpeg.

For DaVinci Resolve settings and examples, see [match your export](MATCH-YOUR-EXPORT.md). Setting names differ between applications. The test that counts is whether Hot/Splice accepts the pair:

```sh
hotsplice check-donor master.mov title.mov
```

Hot/Splice calls your picture fix the "donor" or the "patch". When the settings match, it tells you the first and last frame where the fix can start.

## Find the frame or timecode

Park on the first frame you replaced in your editor and read the timeline timecode. If the timeline starts at the same timecode as the master, that is the number to use.

To confirm it is in the master, and to get its frame number:

```sh
hotsplice timecode master.mov 01:00:03:00
```

This master answers `Frame 72 at 01:00:03:00.` Frame numbers start at 0. If the master has no timecode, give the frame number instead, such as `-at 72`.

For drop-frame timecode, put quotes around it because of the semicolon: `'01:00:03;00'`.

## Preview before writing

Guided mode always shows a preview. For a command, add `--dry-run`. No movie is written.

```sh
hotsplice --dry-run -i master.mov -patch title.mov -at 01:00:04:00 preview-only.mov
```

It shows the notice and what it recognizes about the master's camera, reel and color. Then it lists the frames it would replace, where they start and end, and the name of the new file:

```text
Would replace master frames 96 through 119 from donor frame 0.
  Starts at 01:00:04:00. Last affected frame: 01:00:04:23.
Output preview-only.mov
Preview only.
```

If the preview includes a warning about the master's timecode, see [troubleshooting](TROUBLESHOOTING.md).

Check the first and last timecode against your editor. If both are right, run the command again without `--dry-run`.

## Check the new file

Hot/Splice compares the new movie with the master and the fix before it gets its final name. If you see `Fixed` and `Verified`, that check passed. You still need to look and listen:

1. Watch both joins at normal speed, then step through them one frame at a time.
2. Listen across the joins with the picture running.
3. Run your usual delivery QC.

To decode and compare every picture while writing, add `--full-decode`. It takes longer.

```sh
hotsplice -i master.mov -patch title.mov -at 01:00:04:00 --full-decode title-checked.mov
```

See [what Hot/Splice checks](VERIFICATION.md) for the details.

## If it refuses the fix

A refusal means no new movie was written. Your master and fix are unchanged. Run `check-donor` and read the reason it gives.

| What it's about | What to do |
| --- | --- |
| Frame rate, frame size, codec or color differs | Run `describe` on the master, then export the fix again with [matching settings](#what-to-export). |
| The levels look wrong | Export again at the [master's data levels](MATCH-YOUR-EXPORT.md#data-levels), or accept the change if you meant it. |
| The fix runs past the end of the master | Check the start timecode. If it is right, export a shorter fix. |
| The timecode was refused | Confirm it with [`timecode`](#find-the-frame-or-timecode), or use a frame number. |
| The audio format differs | Export the sound again with the master's sample rate and bit depth. |
| The levels of the fix look wrong | Export the fix at the master's data levels. See [match your export](MATCH-YOUR-EXPORT.md). If you meant to change them, add `--accept-levels`. |
| The file is an MP4, MKV, H.264 or HEVC | These aren't supported yet. See the [roadmap](../ROADMAP.md). |
| The new name is already in use | Choose another name. |
| The drive can't take the new file | On a Mac, save to an APFS drive with room for a full copy of the movie. |

More answers are in [troubleshooting](TROUBLESHOOTING.md). If you think the fix should have worked, [report it](https://github.com/pixeltoolspost/hotsplice/issues/new/choose) and include the exact message. GitHub issues are public, so leave out client footage, names and file paths.
