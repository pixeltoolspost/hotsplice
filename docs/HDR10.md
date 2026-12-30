# Fix an HDR10 master

An HDR10 file carries two sets of numbers with the picture. One describes the display it was mastered on. The other, MaxCLL and MaxFALL, gives the brightest pixel and the brightest average frame. They describe the whole program, which is what makes a small fix tricky. A two-second shot measured by itself gets its own numbers, and they won't match.

Hot/Splice™ keeps the master's numbers exactly as they are and asks your fix to carry the same ones. We'll go through how to find them, what to set, and the one job Hot/Splice leaves to you.

**What works:** picture fixes in ProRes and DNxHR MOV masters with Rec.2020 color, PQ and static HDR10 values.

**What we tested:** files written with FFmpeg. No HDR10 export from an editing or grading app has been tested yet. Try a short export of your own before a deadline depends on it.

## 1. See what the master has

```sh
hotsplice describe master.mov
```

Look for these two lines under `Master color`. This is one of our test masters:

```text
  Mastering display: red 0.68 0.32, green 0.265 0.69, blue 0.15 0.06, white 0.3127 0.329, 0.005 to 1000 cd/m²
  Content light: MaxCLL 1000 cd/m², MaxFALL 400 cd/m²
```

If both are listed after `Not present` instead, the master has HDR color without HDR10 values. Export the fix without them too. The PQ exports we tested from DaVinci Resolve 21.2.2 were like that.

## 2. Export the fix with the same values

Use the master's codec, size, rate and levels, as in [match your export](MATCH-YOUR-EXPORT.md). Tag it Rec.2020 and PQ. Then enter the master's HDR10 values. Don't measure the fix and use its own.

**In DaVinci Resolve,** Blackmagic's manual lists two checkboxes in the render settings, **Export HDR10 Metadata** and **Embed HDR10 Metadata**. They appear only when you render a **Single clip** and dynamic HDR metadata is turned on under **Project Settings > Color Management**. We haven't tested an export made with them.

## 3. Check the pair

```sh
hotsplice check-donor master.mov fix.mov
```

If the values are missing, it tells you what to enter:

```text
The fix doesn't match the master.
Your master: HDR mastering display setting (P3-D65, 1000 nits maximum, 0.005 nits minimum), HDR content light level setting (MaxCLL 1000 and MaxFALL 400).
Your fix: no HDR mastering display setting, no HDR content light level setting.
To fix it: Set the HDR mastering display setting to P3-D65, 1000 nits maximum, 0.005 nits minimum. Set the HDR content light level setting to MaxCLL 1000 and MaxFALL 400. Then export the fix again.
```

If they match, you get a reminder:

```text
The picture settings match. The patch fits from frame 0 through frame 216.
MaxCLL 1000 and MaxFALL 400 describe the old picture. Hot/Splice keeps them and doesn't measure the fix. If the fix could be brighter or replaces the brightest pictures, measure the new file and check them.
```

## 4. Make the fix

It's the same command as any other picture fix:

```sh
hotsplice -i master.mov -patch fix.mov -at 01:00:04:00 master-fixed.mov
```

Run `hotsplice describe master-fixed.mov`. The two HDR10 lines should be the same as in step 1.

## 5. Decide whether to measure again

Hot/Splice never measures light levels. After a fix, MaxCLL and MaxFALL are still the old master's numbers.

- A corrected title or a paint fix no brighter than the shot it replaces shouldn't raise either number.
- If the fix could be brighter than anything else in the program, or it replaces the brightest shot, the numbers may now be wrong. Measure the new file in your grading or QC tool before you deliver it.

For the exact limits, see [HDR10 in the formats page](FORMATS.md#hdr10).
