# Overview

You've rendered the master and there's a graphic missing from one shot. A full render means another wait, and then every frame is new and needs checking again. With Hot/Splice™, you export only the corrected frames. The pictures you already approved are copied across unchanged.

First it checks that the fix matches the master's picture settings. Then it writes a new file with your frames in place, along with the master's sound, timecode and other supported tracks and metadata. It checks that file before giving it the name you chose. It never changes the master or the fix.

![A row of eight frames. One is marked Media Offline. The corrected frame drops into its place and the other seven frames stay the same.](art/replace-one-frame.gif)

It works on QuickTime MOV masters in ProRes, DNxHD, DNxHR and CineForm (picture only), and on [MXF masters](MXF.md). You can make one fix, or list up to 32 picture and sound fixes for a MOV master and get [one new file](COMMON-TASKS.md#put-several-fixes-in-one-new-master). An MXF master takes one fix at a time.

It's for the end of the job, when the edit is locked and the master is finished. You choose the fix and where it goes, and the new movie has the same length and timing as the master. If only the sound is wrong, you can replace [part of a PCM mix or stem](EXAMPLES.md#replace-part-of-a-dialogue-stem) and keep the picture.

It can't change the length of a program, and it can't tell you whether your fix is the right one. Watch both joins and run your usual QC.

To try it, [make your first fix](FIRST-FIX.md) with practice files. For your own master, check the [supported formats](FORMATS.md) and [match your export](MATCH-YOUR-EXPORT.md). Developers can use the [command line](CLI.md) or the [C library](LIBRARY.md).
