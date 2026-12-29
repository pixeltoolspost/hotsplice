# Fix a finished master

## Export the fix

Keep the approved master. In your editing or grading application, render the corrected range using the same ProRes profile, raster, pixel aspect, frame rate, field order, alpha and color settings. A picture-only export is enough. If you include handles, count the extra frames before the fix. Use that count as the last number in the plan command.

## Check the inputs and range

```sh
hotsplice describe master.mov
hotsplice check-donor master.mov fix.mov
hotsplice timecode master.mov 01:00:03:00
hotsplice plan master.mov fix.mov 72 96 0 > patch.json
```

Here the master starts at `01:00:00:00` and runs at 24 fps. The timecode resolves to frame 72, counting from the first displayed picture. The plan replaces frames 72 through 95 with frames 0 through 23 from the fix. If the fix has two extra frames at the start, use `2` as the last number. This example then needs a fix at least 26 frames long and uses its frames 2 through 25.

Check the plan's range before applying it. The plan records the paths, checksums, file identities and mapping. Make a fresh plan if you move or replace either source file. Use a fresh plan filename, since the `>` replaces an existing file of the same name without asking.

## Write and check the new file

Use a destination folder you control with room for a complete new movie. The output name must be unused.

```sh
hotsplice apply patch.json corrected.mov && hotsplice verify --full-decode patch.json corrected.mov
```

Apply already verifies the file before the output gets its final name. The separate verify command repeats the checks, and full decode compares every picture. Keep the master, fix and plan together if you need to verify again. Watch the joins in the corrected copy and follow your delivery QC process.

## More than one fix

For several fixes to one master, use each verified result as the input to the next plan and choose a fresh output name each time. Keep the original and any intermediate sources needed for later verification. [Batch](CLI.md#batch) runs a list of direct splices in order and stops at the first failure.

## Recover after an interruption

If an error leaves a file at the final name, verify it against the saved plan before using it. Ctrl+C, closing the terminal, and a normal termination request normally cancel the operation and clean up unpublished files. A forced stop can leave a staging file or directory. Once the process has stopped and you have confirmed the staging entry is orphaned, you can remove it. A retry starts again with fresh staging.
