# Troubleshooting

| What happened | What to check |
| --- | --- |
| Your fix was refused (the tool calls it the donor) | Run `describe` on the master and `check-donor` with both files. Export the fix with the same picture profile, rate, raster and color tags. |
| The replacement is out of range | Check the visible counts and remember that the end is exclusive. If the fix includes handles, use a plan with a donor start and an exact master range. |
| A timecode label was refused | Check the master clock and drop-frame mode. A skipped drop-frame number is not a position. Use a numeric index for an uncovered frame. |
| A saved plan is stale or invalid | Generate a new plan from the current input files. Save the exact plan text as UTF-8 and keep it unedited. |
| The output filename is already taken | Choose a fresh output name. Check whether the existing file is a previous result before doing anything to it. |
| The new file won't save to an exFAT drive on a Mac | Write to an APFS volume with room for the new file. |
| The new file won't save on Linux | Check that the destination supports hard links and the process can access `/proc/self/fd`. |
| The disk filled up | Free space or use another destination. Allow room for a complete new movie. Inspect any leftover staging entries before retrying. |
| Verify says the media matched but an attribute differs | Check the JSON result for the file attribute difference. File tags can change after the movie is written. |
| Apply reported an error and the final filename exists | Run verify with the original plan before using the file. See [recovery after interruption](USER-GUIDE.md#recover-after-an-interruption). |

Use the [bug report template](../.github/ISSUE_TEMPLATE/bug_report.md) to open a GitHub issue, or email [jason@pixeltoolspost.com](mailto:jason@pixeltoolspost.com). Remove private paths and client details from anything you share.
