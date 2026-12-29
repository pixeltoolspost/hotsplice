# Match your export to the master

Hot/Splice copies your fix into the new movie without converting it, so the fix needs the same format, color settings and picture levels as the master. When something differs, Hot/Splice writes nothing and shows three lines:

```text
The fix doesn't match the master.
Your master: ProRes 422 HQ.
Your fix: ProRes 422.
To fix it: Set the codec to ProRes 422 HQ. Then export the fix again.
```

Only the settings that differ are listed.

## Before you export

1. Run `hotsplice describe master.mov` to see what the master is.
2. If you still have the project that made the master, use its export preset. Change only the range and the file name.
3. Export the frames you want to replace, then run `hotsplice check-donor master.mov fix.mov`.

`check-donor` compares formats and tags. The [levels check](#data-levels) runs when you preview, plan or write the fix.

## What a match looks like

| Master | Export the fix as |
| --- | --- |
| ProRes 422 HQ MOV, 1920x1080, 23.976, Rec.709, video levels | QuickTime, ProRes 422 HQ, 1920x1080, 23.976, Rec.709 tags, video levels |
| ProRes 4444 MOV with alpha | QuickTime, ProRes 4444, alpha on |
| DNxHR HQX 10-bit MOV, 3840x2160, 59.94, Rec.2020 and PQ | QuickTime, DNxHR HQX 10-bit, 3840x2160, 59.94, Rec.2020 and PQ tags, the same HDR10 values |
| DNxHD 1080i 145 MOV, 29.97, top field first | QuickTime, DNxHD 1080i 145, 29.97, interlaced, top field first |
| ProRes 422 HQ in OP1a MXF | MXF OP1a, ProRes 422 HQ. A MOV with the same pictures is refused. |

23.976 and 24 are different rates. So are 29.97 and 30, and 59.94 and 60.

## DaVinci Resolve

We tested exports from DaVinci Resolve Studio 21.2.2 on a Mac. Setting names can differ in other versions. All of these are on the **Deliver** page, in the **Video** tab.

| To match | Set |
| --- | --- |
| File format | **Format**: QuickTime, MXF OP1A or MXF OP-Atom |
| Codec and profile | **Codec** and **Type** |
| Frame size and rate | **Resolution** and **Frame rate** |
| Alpha | **Export Alpha**, under the frame rate. Match the master's straight or premultiplied setting too. |
| Interlaced | **Field rendering** |
| Data levels | **Advanced Settings > Data Levels** |
| Color primaries and matrix | **Advanced Settings > Color Space Tag** |
| Transfer function | **Advanced Settings > Gamma Tag** |
| HDR10 values | The HDR10 metadata export option, with the same mastering values in the project |

**ProRes and DNxHR in SDR.** Leave Data Levels on Auto if the master was exported that way. Set Color Space Tag and Gamma Tag to what the master used. If both say Same as Project, check that the project's color settings haven't changed since the master was made.

**HDR.** For a PQ master, tag Rec.2020 and Rec.2100 ST2084. For HLG, tag Rec.2020 and Rec.2100 HLG. If the master has HDR10 values, the fix needs the same ones.

**MXF.** Use the same MXF type as the master. The [MXF guide](MXF.md) lists what's supported.

The [formats page](FORMATS.md#files-from-editing-apps) lists the DNx types that work and the ones that are refused.

## Premiere Pro, Media Composer and Final Cut Pro

We haven't tested exports from these applications. Use the preset that made the master, match the settings in the table above and run `check-donor`. It tells you what's different before you spend time on the edit.

## CineForm

Write the master and the fix with the same version of FFmpeg and the same quality setting. Exports from Premiere Pro, Resolve and GoPro are untested and may be refused.

## Data levels

Video levels put black at 64 and white at 940 on a 10-bit scale. Full levels use the whole range. If the fix uses one and the master uses the other, the fix looks too contrasty or too flat at the cut. Tags don't always show this, because a file can be tagged one way and rendered the other.

Before it writes, Hot/Splice decodes a sample of pictures from the fix and compares them with the pictures they replace and the ones on either side. If the levels look wrong, it stops:

```text
The fix looks like it was exported at full data levels and the master at video levels.
Your master: darkest parts 156, brightest 797, average 478.
Your fix: darkest parts 108, brightest 856, average 483. On this 10-bit scale, video black is 64 and white is 940.
To fix it: Export the fix at Video data levels. In DaVinci Resolve, open the Deliver page, then Video and Advanced Settings, and set Data Levels to Video. Then export the fix again.
```

To correct it in Resolve, set **Data Levels** to what the message says and export again. If it's already set that way, right-click the source clip, open **Clip Attributes** and check its data levels there. A clip read at the wrong levels gives the same result.

Hot/Splice never changes the levels for you. If the change is intended, such as a new grade, you can keep it:

- In a terminal or guided mode, answer `yes` when Hot/Splice asks.
- In a script, add `--accept-levels`.
- A batch or an AI agent can't accept it. Run that fix yourself.

### What the levels check can miss

The check compares pictures, so it's a safeguard and doesn't replace watching the cuts.

- It can stop a fix that's correct. A contrast increase of about 15% can look the same as full levels, and so can a big exposure change.
- It can miss a full or video level mistake in a flat gray picture, or in a shot that has nothing in common with the master around it. It tells you when the pictures are too different to compare.
- It samples up to 12 pictures from each fix, and fewer per fix in a long list. One wrong picture in a long fix can fall between them.
- It doesn't judge hue or saturation. Check color by eye.
- A very bright picture pushed two stops brighter can clip and pass.
