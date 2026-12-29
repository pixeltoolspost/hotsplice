# Overview

You've rendered the master and there's a graphic missing from one shot. A full render means another wait, and every frame is new again. With Hot/Splice, you export only the corrected frames. The pictures you already approved are copied across unchanged.

Hot/Splice writes a new file. It checks that the fix matches the master's picture settings, maps the requested frames, copies the picture data and preserves supported master tracks and metadata. It verifies the new movie before giving it the requested name. The master and fix are opened read-only.

It works on QuickTime MOV masters in ProRes, DNxHD, DNxHR and CineForm (beta), and on [MXF masters](MXF.md) (beta). You can make one fix, or list up to 32 picture and sound fixes for a MOV master and get [one new file](COMMON-TASKS.md#put-several-fixes-in-one-new-master). An MXF master takes one fix at a time.

Use Hot/Splice after the edit is locked and the master is finished. You choose the fix and where it goes. The new movie has the same length and timing as the master. For an audio-only fix, you can replace [matching PCM in a mix or stem](EXAMPLES.md#replace-part-of-a-dialogue-stem) and keep the picture. The CLI and C library use the same engine.

Start with [supported formats](FORMATS.md) and [how to match your export](MATCH-YOUR-EXPORT.md), try the [quick start](QUICK-START.md) and learn how to [verify a fix](VERIFICATION.md).
