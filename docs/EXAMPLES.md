# What you can fix

The picture examples start with a finished MOV master in a [supported format](FORMATS.md). Export each fix with the master's picture settings and the same number of frames as the section you're replacing. A picture-only export is enough. Choose a new output name.

The same commands work on an [MXF master](MXF.md) (beta), one fix at a time.

Each repair below writes a new movie and leaves `master.mov` alone. For a picture fix, the compressed pictures outside the fix come from the master, along with its sound, timecode and other supported tracks. The numbers below are example positions counted from the first displayed picture, which is frame 0.

## Add a graphic you left off

You notice a missing graphic after export. Turn it on and render just that shot as `graphic.mov`. This shot begins at frame 72.

```sh
hotsplice -i master.mov -patch graphic.mov -at 72 graphic-fixed.mov
```

The pictures in the rest of the master stay the same, including any other graphics.

## Fix a title typo

A lower third has the wrong spelling. Correct the title in the timeline and export only the frames where it appears as `title.mov`. The title starts at frame 96.

```sh
hotsplice -i master.mov -patch title.mov -at 96 title-fixed.mov
```

The shots before and after the title keep their original pictures.

## Repair a one-frame render glitch

QC catches a bad frame at 122. Re-render just that frame as a one-frame MOV called `frame.mov`, using the master's codec and settings.

```sh
hotsplice -i master.mov -patch frame.mov -at 122 glitch-fixed.mov
```

Only frame 122 changes. Hot/Splice checks the fix and its neighbors.

## Replace a shot that rendered offline

Relink the clip in your finishing application, then re-export that clip's range as `relinked.mov`. The range starts at frame 144.

```sh
hotsplice -i master.mov -patch relinked.mov -at 144 offline-fixed.mov
```

The other shots and the timeline length stay the same.

## Cover a logo or blur a face

Make the change in your finishing application and export the affected shot as `blur.mov`. Here it starts at frame 24. For separate shots, put them in [one fix list](COMMON-TASKS.md#put-several-fixes-in-one-new-master).

```sh
hotsplice -i master.mov -patch blur.mov -at 24 clearance-fixed.mov
```

The pixels outside that shot come from the original master.

## Drop in a late VFX or paint fix

A boom makes it into the shot, or a temp effect makes it into the master. Render the finished shot as `vfx.mov` and replace the original at frame 48.

```sh
hotsplice -i master.mov -patch vfx.mov -at 48 vfx-fixed.mov
```

Shots you've already approved stay as they are.

## Make a title-card version for another client or language

Export the new picture-only title cards as `version-title.mov`. In this example they start at frame 0 and have the same timing as the originals.

```sh
hotsplice -i master.mov -patch version-title.mov -at 0 client-version.mov
```

The original version stays on disk, and the new version keeps its sound. This example changes the cards only. Any translated audio or separate captions need their own workflow.

## Update an end card or slate

Correct the date and export the same-length card as `card.mov`. Here it's an end card that begins at frame 216. For a slate at the start of a movie, use its own starting frame.

```sh
hotsplice -i master.mov -patch card.mov -at 216 date-fixed.mov
```

The film up to the end card stays intact.

After any fix, watch the joins and run your usual delivery checks. If your export includes extra frames on either end, [make a plan](USER-GUIDE.md#check-the-inputs-and-range) to select just the frames you want.

## Audio examples

### Replace part of a dialogue stem

QC catches a line that needs a new mix. Export the fixed section as a mono PCM WAVE named `dialogue.wav`, at the same sample rate and bit depth as the master. In this example the section starts one second into a 48 kHz master. The fix goes into channel 1 of the master's first audio track.

```sh
hotsplice -i master.mov -audio dialogue.wav -map-a 1.1=1.1 -at-sample 48000 dialogue-fixed.mov
```

The picture, timecode, other channels and the dialogue outside that range stay the same.

### Replace a section of the stereo mix

Export the corrected stereo section as `stereo-mix.wav`, with matching PCM settings. This example uses master timecode to put the fix at `01:00:03:00`. The master needs a linked clock that covers that point. The map sends both channels of the fix to both channels of the master's first audio track.

```sh
hotsplice -i master.mov -audio stereo-mix.wav -map-a 1.1-2=1.1-2 -at 01:00:03:00 mix-fixed.mov
```

The original picture and timecode stay intact. The audio on either side of the fix comes from the master. See [audio in the CLI reference](CLI.md#replace-pcm-audio) for channel maps and placement.
