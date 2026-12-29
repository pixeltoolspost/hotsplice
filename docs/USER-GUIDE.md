# Fix a finished master

## Export the fix

Keep the approved master. In your editing or grading application, render the corrected range using the same codec profile, raster, pixel aspect, frame rate, field order, alpha and color settings. A picture-only export is enough. [DNx](FORMATS.md#dnxhd-and-dnxhr-mov) and [CineForm](FORMATS.md#cineform-mov-beta) masters have extra limits, and so does [MXF](MXF.md). If you include handles, count the extra frames before the fix. Use that count as the last number in the plan command. [Match your export](MATCH-YOUR-EXPORT.md) lists the settings to copy.

## Check the inputs and range

```sh
hotsplice describe master.mov
hotsplice check-donor master.mov fix.mov
hotsplice timecode master.mov 01:00:03:00
hotsplice plan master.mov fix.mov 72 96 0 > patch.json
```

Here the master starts at `01:00:00:00` and runs at 24 fps. The timecode resolves to frame 72, counting from the first displayed picture. The plan replaces frames 72 through 95 with frames 0 through 23 from the fix. If the fix has two extra frames at the start, use `2` as the last number. This example then needs a fix at least 26 frames long and uses its frames 2 through 25.

The [Shorthand reference](SHORTHAND.md) covers keypad timecode, source and record marks, handles and guided entry. Check the plan's range before applying it. The plan records the paths, checksums, file identities and mapping. Make a fresh plan if you move or replace either source file. Use a fresh plan filename, since the `>` replaces an existing file of the same name without asking.

## Write and check the new file

Use a destination folder you control with room for a complete new movie. The output name must be unused.

```sh
hotsplice apply patch.json corrected.mov && hotsplice verify --full-decode patch.json corrected.mov
```

Apply already verifies the file before the output gets its final name. The separate verify command repeats the checks, and full decode compares every picture. Keep the master, fix and plan together if you need to verify again. Watch the joins in the corrected copy and follow your delivery QC process.

## More than one fix

Put the picture ranges and PCM channel repairs for one MOV master in a [JSON fix list](CLI.md#several-fixes-to-one-master). Run `splice-many --dry-run` to see every donor, range and channel before writing. Save a plan when you want to check the finished movie later. Apply it to a fresh filename. Hot/Splice writes one verified movie and uses the original master and donors when you run `verify`. Keep those inputs with the plan. A list takes 2 to 32 fixes. An MXF master takes one fix at a time.

Use [Batch](CLI.md#batch) for separate jobs that each produce their own output.

## Recover after an interruption

If an error leaves a file at the final name, verify it against the saved plan before using it. Ctrl+C, closing the terminal, and a normal termination request normally cancel the operation and clean up unpublished files. A forced stop can leave a staging file or directory. Once the process has stopped and you have confirmed the staging entry is orphaned, you can remove it. A retry starts again with fresh staging.
