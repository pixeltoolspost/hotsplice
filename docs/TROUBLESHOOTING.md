# Troubleshooting

| What happened | What to check |
| --- | --- |
| Your fix was refused (the tool calls it the donor) | Run `describe` on the master and `check-donor` with both files. Export the fix with the same picture profile, rate, raster and color tags. |
| The replacement is out of range | Check the visible counts and remember that the end is exclusive. If the fix includes handles, use a plan with a donor start and an exact master range. |
| A timecode label was refused | Check the master clock and drop-frame mode. A skipped drop-frame number is not a position. Use a numeric index for an uncovered frame. |
| "Master timecode does not match the picture clock" | The master came in with timecode that runs at a different rate from its picture. Hot/Splice keeps it as it is. Place the fix by frame number, and check whether your delivery needs the master's timecode corrected first. |
| "Master timecode is present but is not linked to the picture" | The master came in that way and the new file keeps it. Place the fix by frame number. |
| "Master timecode does not cover every displayed frame" | The master's timecode stops before the picture does. Use a frame number for any position past the end of it. |
| A message starts with "Fix 2:" | The second entry in your fix list has the problem. Correct it and preview the list again. No movie was written. |
| A DNx or CineForm file was refused | Compare it with the [supported layouts](FORMATS.md#dnxhd-and-dnxhr-mov). Some real exports are outside the supported list. |
| "The fix looks like it was exported at full data levels" or another levels warning | The fix has the right tags and the wrong picture levels. Export it again at the master's data levels. [Match your export](MATCH-YOUR-EXPORT.md) has the settings. If the change is intended, type `yes` when asked or add `--accept-levels`. An AI agent can't accept it for you. |
| An MP4, MKV, H.264 or HEVC file was refused | These aren't supported yet. They are next on the [roadmap](../ROADMAP.md). |
| An MXF was refused | Read the reason, then compare it with [what is refused](MXF.md#what-is-refused). |
| A saved plan is stale or invalid | Generate a new plan from the current input files. Save the exact plan text as UTF-8 and keep it unedited. |
| The output filename is already taken | Choose a fresh output name. Check whether the existing file is a previous result before doing anything to it. |
| The new file won't save to an exFAT drive on a Mac | Write to an APFS volume with room for the new file. |
| The new file won't save on Linux | Check that the destination supports hard links and the process can access `/proc/self/fd`. |
| The disk filled up | Free space or use another destination. Allow room for a complete new movie. Inspect any leftover staging entries before retrying. |
| Verify says the media matched but an attribute differs | Check the JSON result for the file attribute difference. File tags can change after the movie is written. |
| Apply reported an error and the final filename exists | Run verify with the original plan before using the file. See [recovery after interruption](USER-GUIDE.md#recover-after-an-interruption). |

Use the [bug report template](../.github/ISSUE_TEMPLATE/bug_report.md) to open a GitHub issue, or email [jason@pixeltoolspost.com](mailto:jason@pixeltoolspost.com). Remove private paths and client details from anything you share.
