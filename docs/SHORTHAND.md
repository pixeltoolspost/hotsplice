# Editor shorthand

Run `hotsplice help shorthand` for quick examples. Use the forms here in the
CLI or guided mode. Hot/Splice shows the resolved range before a shorthand
write. In the guide, review the range and type `yes` to confirm. In the CLI,
add `--dry-run` to review without writing. A real CLI write emits the
resolved edit on stderr before staging, as a `resolved_edit` event with
`--json`. The echo includes full timecode wherever the linked clock covers
the position. Frame indices start at zero and track and channel numbers
start at one.

| Entry | Meaning |
| --- | --- |
| `72`, `72f` | Zero-based displayed picture frame 72. A bare number keeps its existing frame-index meaning. |
| `tc:1000300`, `tc:1.03.` | Both mean `01:00:03:00` on a non-drop clock. Below 100 fps, keypad digits fill from the right, each period enters two zeros, and missing leading digits are zeros. At 100 fps and above, enter exactly nine keypad digits (`HHMMSSFFF`) or a full timecode label, such as `00:00:10:000`. Short keypad entries and periods are refused. |
| `df:10002`, `'tc:100;02'` | Both mean `00:01:00;02` on a matching 29.97 DF clock. `df:` and `ndf:` require the corresponding linked mode. A quoted semicolon can also be entered in a full label, such as `'00:01:00;02'`. Skipped DF labels are refused. |
| `head`, `tail` | First and last displayed frame of the selected file, including any program material, leader or textless plates that are present. |
| `head+12`, `tail-12f`, `01:00:03:00-1:00` | Move from an explicit anchor by frames. In an offset, `1:00` is a count of one nominal second and zero frames, or 30 frames at 29.97. Offsets can cross a DF minute and still count real picture frames. A bare `+12` has no anchor. |
| `2s`, `head+2s`, `--duration 2s` | Two elapsed seconds. Accepted only when exactly on a frame boundary. At 23.976 or 29.97, use an explicit frame count for a two-second edit. |
| `35mm4p:12ft8f` | 12 feet and 8 frames of 35 mm four-perf footage, or 200 frames from the displayed head. This form requires exact 24 fps and a remainder of 0–15 frames. |
| `--in 72 --out 95`, `--in 72 --dur 24f` | Picture marks with an **inclusive** Out, or a positive duration. Also `--mark-in`, `--mark-out`, `--record-in`, `--record-out` and `--duration`. The saved plan still stores an exclusive end. |
| `--source-in 2`, `--donor-in 2` | Start the donor at its frame 2, skipping two frames of head handles. The record marks refer to the master. Source In uses the donor's own clock and defaults to frame zero. The selected length determines how much tail material is excluded. |
| `--track V1` | Select the MOV's sole supported picture track in a splice or a marked plan. |
| `-map-a A2.1-2=A1.1-2`, `--map A2=A1` | Route from donor on the right to master on the left. Numbered slots work without speaker metadata. Whole-track routing requires equal declared speaker order. |
| `--map A1-A4=A1-A4` | Match equally sized ascending ranges of whole audio tracks, one track at a time. Each pair must pass the ordinary whole-track checks. |
| `--map A2.L=A1.L,A2.R=A1.R` | Route speakers by their declared labels. Use the exact labels shown by `describe`, such as `L`, `R`, `C`, `LFE`, `Ls`, `Rs`, `Lrs` and `Rrs`. An absent or repeated label requires numbered slots. |
| `A2.LR=A1.LR`, `A2.stereo=A1.stereo` | `LR` selects the declared L/R pair in any layout. `stereo` requires a declared two-channel L/R track. |
| `A2.5.1=A1.5.1`, `A2.7.1=A1.7.1` | Match declared speakers across differing physical orders. `5.1` requires L, R, C, LFE, Ls, Rs. `7.1` also requires Lrs, Rrs. For other speaker sets, name the individual speakers or use numbered slots. |
| `tc`, `desc`, `check` | Short names for `timecode`, `describe` and `check-donor`. |
| `patch`, `overwrite`, `drop-in`, `punch-in` | The first three select picture splice. `punch-in` selects the PCM audio operation. Both operations replace a range in a fresh output movie. `--at` is also accepted for `-at`. |

```sh
hotsplice tc master.mov tc:1.03.
hotsplice plan master.mov fix.mov --in tc:1.03. --duration 12f --source-in 2 > fix.json
hotsplice overwrite -i master.mov -patch fix.mov --in 72 --out 95 --dry-run fixed.mov
hotsplice punch-in -i master.mov -audio dialogue.wav --map A2.LR=A1.LR --at head+24f --dry-run fixed-audio.mov
```

In guided mode, enter a single position such as `head+12` or a picture range
such as `in 72 out 95` or `in 72 dur 24f source-in 2`. For a MOV fix, the
operation prompt also accepts `V1`, `patch`, `overwrite`, `drop-in` and
`punch-in`. For PCM, the map prompt accepts the same routes as the CLI. A
position entered as `sample 48000` still selects an audio sample.

## Assistant editors and conform

- For a **QC note**, identify the approved master and copy the note's record
  TC. Confirm DF or NDF from that master. Use the source TC only with the
  matching donor file. Resolve both before building the plan. The MCP
  tools accept full timecode labels and numeric half-open ranges. To use
  typed shorthand, resolve it with the read-only CLI first, then pass the
  exact frame numbers to the existing approval workflow.
- **Program start**, **SOP**, **EOP**, **slate**, **bars and tone**, **2-pop**,
  **leader** and **textless at tail** describe material or delivery marks.
  Use the exact label from the delivery notes, such as `10:00:00:00` or
  `01:00:00:00`. A slate correction can use `timecode --slate-offset`
  with a signed frame count such as `+12f`. Hot/Splice has no universal program-start
  label, and a media head or tail may include additional material.
- **Offline**, **online**, **reel** and **tape** help identify the source
  of an edit. Supply the exact online master and donor paths. A reel name,
  embedded metadata, a proxy filename or a timecode match alone cannot pick
  the intended file.
- **Stems**, **DX**, **MX**, **FX**, **M&E**, **LtRt** and **LoRo** describe
  content or mixing conventions. Identify the track and slots explicitly.
  A declared L/R pair identifies speakers, and cannot identify a stem or
  tell LtRt from LoRo.
- Check delivery notes with `describe --expect-codec '422 HQ' --expect-rate 23.98 --expect-raster UHD`.
  The codec check recognizes `PXY` and `422 Proxy`, `422 LT`, `422`,
  `422 HQ`, `4444`, and `4444XQ` or `4444 XQ`. You can prefix those profiles with `ProRes `. You can also use `DNxHD` or
  `DNxHR` followed by `LB`, `SQ`, `HQ` or `HQX`, and `CineForm`.
  `23.98` and `23.976` both mean 24000/1001. The other accepted rate entries
  are `24`, `25`, `29.97`, `30`, `47.952`, `48`, `50`, `59.94`, `60`,
  `119.88` and `120`. Add `DF` at 29.97, 59.94 or 119.88 to check the linked
  drop-frame clock. Add `NDF` to require a linked non-drop clock.
  Raster checks use exact stored sizes: `FHD` or `1920x1080`, `UHD` (3840×2160),
  `DCI 2K` (2048×1080), and `DCI 4K` (4096×2160). Use `describe` without
  assertions to inspect cropped rasters. These checks do not change the file.
- **Insert edit** can mean a ripple insert in an NLE. Use `splice` for a
  fixed-length picture replacement. A still frame number may refer to
  a sequence, a source clip or a VFX plate. Identify the file and the
  counting origin before using it.
- **QC lists, CMX3600 EDLs and marker exports** are not accepted as splice
  lists. The native JSON batch format takes explicit paths and a canonical
  position for each job. Use individual reviewed plans for notes that need
  interpretation.

References for keypad entry and inclusive marks
[Avid MediaCentral](https://mediacentral.avid.com/mccux/Content/MCUX_Users_Guide/Entering_Timecode_to_Cue_a_Frame.htm),
[Avid film settings](https://resources.avid.com/SupportFiles/attach/Media_Composer_Editing_Guide_8.3.pdf#page=186),
[DaVinci Resolve Reference Manual](https://documents.blackmagicdesign.com/UserManuals/DaVinci_Resolve_11_Reference_Manual.pdf#page=297),
[Adobe Premiere](https://helpx.adobe.com/uk/premiere/desktop/organize-media/apply-labeling/enter-timecode.html).
