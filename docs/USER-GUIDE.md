# Fix a finished master

This is the careful route. You save a plan, read it, and write the movie from it. Use it when your export has handles, or when you want to verify the finished file again later. For a quick fix, [common tasks](COMMON-TASKS.md) is shorter.

## Export the fix

Keep the approved master. In your editing or grading application, render just the corrected range with the master's settings: codec and type, frame size, pixel aspect, frame rate, field order, alpha and color. It can be picture-only. [Match your export](MATCH-YOUR-EXPORT.md) shows where to find them. [DNx](FORMATS.md#dnxhd-and-dnxhr-mov), [CineForm](FORMATS.md#cineform-mov-beta) and [MXF](MXF.md) masters have extra limits.

If you export with handles, count the extra frames before the fix. You'll need that number for the plan.

## Check the inputs and range

```sh
hotsplice describe master.mov
hotsplice check-donor master.mov fix.mov
hotsplice timecode master.mov 01:00:03:00
hotsplice plan master.mov fix.mov 72 96 0 > patch.json
```

Our example master runs at 24 fps and starts at `01:00:00:00`, so `01:00:03:00` is frame 72. The first picture is frame 0.

The three numbers in the plan are the first frame to replace, the frame after the last one, and the first frame of the fix to use. This plan replaces frames 72 through 95 with frames 0 through 23 of the fix.

**With handles:** if the export has two extra frames at the start, make the last number `2`. The plan then uses frames 2 through 25, so the export has to be at least 26 frames long.

Read the range in the plan before you use it. A plan only works with the exact files it was made from, so make a new one if you move or replace the master or the fix. Give each plan a new name too, because `>` replaces an existing file without asking. On Windows, use [this command](QUICK-START.md#review-a-picture-plan-by-hand) to save the plan.

If you'd rather type In and Out marks or keypad timecode, see [shorthand](SHORTHAND.md).

## Write and check the new file

Save to a folder you control, with room for a complete new movie. The output name has to be unused.

```sh
hotsplice apply patch.json corrected.mov && hotsplice verify --full-decode patch.json corrected.mov
```

`apply` checks the new movie before giving it its final name, so the second command is optional. It repeats the check and compares every picture. In PowerShell, run the two commands separately.

Keep the master, the fix and the plan together if you may need to verify again. Then watch both joins and run your usual QC.

## More than one fix

For 2 to 32 picture and sound fixes to one MOV master, write a [fix list](FIX-LISTS.md). To keep a plan of the whole list and verify against it later, use [`plan-many`](CLI.md#several-fixes-to-one-master). An MXF master takes one fix at a time.

[Batch](CLI.md#batch) is for separate jobs that each make their own movie.

## Recover after an interruption

If you get an error and a file with the final name is there anyway, verify it against the plan before you use it.

Ctrl+C and closing the terminal normally cancel the job and remove the unfinished file. A force quit or a power cut can leave a temporary file or folder in the output folder. Its name starts with `.media-patch-`, so it's hidden on Mac and Linux. In Finder, press Command-Shift-Period to show hidden files. Make sure Hot/Splice isn't running, then delete the leftover. Your next try starts from the beginning.
