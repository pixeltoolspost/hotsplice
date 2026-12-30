# Match your export to the master

Hot/Splice™ copies your fix into the new movie without converting it, so the fix needs the same format, color settings and picture levels as the master. When something differs, Hot/Splice writes nothing and tells you what to change:

```text
The fix doesn't match the master.
Your master: ProRes 422.
Your fix: ProRes 422 LT.
To fix it: Set the codec to ProRes 422. Then export the fix again.
```

Only the settings that differ are listed.

## Before you export

1. Run `hotsplice describe master.mov` to see what the master is.
2. If you still have the project that made the master, use its export preset. Change only the range and the file name.
3. Export [only the frames you want to replace](#export-only-the-fix), then run `hotsplice check-donor master.mov fix.mov`.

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

## Export only the fix

The steps are the same in every application. Mark the first and last frame to replace, and export that range as one picture-only movie with the master's settings. Write down the timecode of the first frame. Hot/Splice will ask for it.

Export whole finished frames. Hot/Splice replaces the picture and doesn't lay a graphic over it.

## DaVinci Resolve

These steps use the names in Blackmagic's DaVinci Resolve 21.1 manual. We tested the settings in the table with exports from DaVinci Resolve Studio 21.2.2 on a Mac, unless it says otherwise. Names can differ in other versions.

1. In the timeline, go to the first frame you're replacing and press **I**. Go to the last one and press **O**.
2. Open the **Deliver** page. Check that the In and Out points are still there in its timeline.
3. In **Render Settings**, start from the preset that made the master, or choose **Custom Export**. Set **Render** to **Single clip**.
4. In the **Video** panel, match the master with the table below.
5. In the **Audio** panel, turn off audio export. The master's sound is kept.
6. Give the file a new name and choose a folder. Click **Add to Render Queue** and start the render.
7. Run `hotsplice check-donor master.mov fix.mov`.

| To match | Set |
| --- | --- |
| File format | **Format**: QuickTime, MXF OP1A or MXF OP-Atom |
| Codec and profile | **Codec** and **Type** |
| Frame size and rate | **Resolution** and **Frame rate** |
| Alpha | **Export Alpha**, under the frame rate. Match the master's straight or premultiplied setting too. |
| Interlaced | **Interlaced rendering**, then the same field order as the master. This name is from the manual. **Field rendering** is a different setting. |
| Data levels | **Advanced Settings > Data Levels** |
| Color primaries and matrix | **Advanced Settings > Color Space Tag** |
| Transfer function | **Advanced Settings > Gamma Tag** |
| HDR10 values | See [fix an HDR10 master](HDR10.md). Untested from Resolve. |

**ProRes and DNxHR in SDR.** Leave Data Levels on Auto if the master was exported that way. Set Color Space Tag and Gamma Tag to what the master used. If both say Same as Project, check that the project's color settings haven't changed since the master was made.

**HDR.** For a PQ master, tag Rec.2020 and Rec.2100 ST2084. For HLG, tag Rec.2020 and Rec.2100 HLG. If the master has HDR10 values, the fix needs [the same ones](HDR10.md).

**MXF.** Use the same MXF type as the master. The [MXF guide](MXF.md) lists what's supported.

**DNxHD.** Hot/Splice names these types by quality. In Resolve, DNxHD SQ is the 145/120/115 type, DNxHD HQ is 220/185/175 8-bit and DNxHD HQX is 220/185/175 10-bit.

The [formats page](FORMATS.md#files-from-editing-apps) lists the DNx types that work and the ones that are refused.

## Premiere Pro, Media Composer and Final Cut Pro

**We haven't tested fixes exported from these applications.** The names below come from their makers' help pages or from the guides linked here, and yours may differ. Make a short export first and run `check-donor` on it. It tells you what's different before you spend time on the real one.

**Premiere Pro.** Mark In and Out in the sequence. In the export settings, choose QuickTime for a MOV master and the preset that made the master, then limit the range to your In and Out points. [Adobe's export guide](https://helpx.adobe.com/premiere-pro/using/workflow-overview-exporting.html) also describes **Match Source** presets. They copy your sequence, which may not have the same settings as the master.

**Media Composer.** Mark IN and OUT in the sequence. In Media Composer 2020 the export is under **File > Output > Export to File**. The University of Texas has [a step-by-step guide](https://cloud.wikis.utexas.edu/wiki/x/Jgn_AQ) to that window. It makes an H.264 file, so follow it for the menus and use your master's settings instead. In the options, turn on **Use Marks** so that only the marked range is exported. **Same as Source** keeps the format of the media in your timeline, so use it only if that's the master's format. Neither DNx MOV nor MXF files from Media Composer have been tested.

**Final Cut Pro.** Select the range with the **I** and **O** keys. [Apple's guide](https://support.apple.com/guide/final-cut-pro/export-final-mastering-files-ver0192a47b8/mac) says a clip selection isn't enough. Choose **File > Share > Export File**, then pick the master's ProRes type as the video codec.

## CineForm

Export the master and the fix from the same app, with the same quality setting. With FFmpeg, use the same version for both. See [which apps were tested](FORMATS.md#cineform-mov).

## Data levels

Video levels put black at 64 and white at 940 on a 10-bit scale. Full levels use the whole range. If the fix uses one and the master uses the other, the fix looks too contrasty or too flat at the cut. Tags don't always show this, because a file can be tagged one way and rendered the other.

Before it writes, Hot/Splice decodes a sample of pictures from the fix and compares them with the pictures they replace and the ones on either side. If the levels look wrong, it stops:

```text
The fix looks like it was exported at full data levels and the master at video levels.
Your master: darkest parts 159, brightest 568, average 270.
Your fix: darkest parts 111, brightest 589, average 240. On this 10-bit scale, video black is 64 and white is 940.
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
