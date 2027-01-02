# Changelog

## v0.11.0 | More ways to repair a master (2026-12-31)

- Added H.264 and H.265 picture repairs at matching cut points in MOV and MP4.
- Added picture repairs for supported XDCAM, AVC-Intra and JPEG 2000 MXF, and multiple fixes per master.
- Added restored-copy verification with a saved plan and checksums.

### Broadcast MXF

- Added D-10/IMX picture and PCM repairs and UHD AVC-Intra and selected XAVC-I picture repairs.
- Added PCM repair in supported long-GOP AVC MXF with the original picture bytes.
- Preserved AS-11 metadata and added a choice to mark the existing UK DPP PSE result **Not tested**.

D-10/IMX and UHD AVC picture repairs require FFmpeg to check every output frame. Tests used generated files for the D-10 format and audio matrix, long-GOP AVC sound repairs, and AVC-Intra 300 and 480. Selected AS-11 and IMX samples and one UHD XAVC-I camera mode also went through repair and verification. Hot/Splice never runs a PSE test. Run one on the repaired programme and use your own delivery QC.

### Picture and sound

- Improved levels checks to examine every inserted picture in fixes of up to 100 frames where Hot/Splice can decode them, with an option for longer fixes.
- Fixed PQ and HLG labels in DNxHR MXF and added a warning when a ProRes MOV's color tags disagree with its picture headers.
- Fixed PCM repair timecodes at fractional rates and added PCM repair for CineForm MOV.

Thanks to Tashi Trieu for reporting these.

CineForm PCM repairs were tested with generated files. Tests for Dolby E carrier refusals used generated preambles, including split mono tracks. This release also accepts matching DNxHD 720p 100 MOV at 24 fps and more Apple MOV exports with a rounded final frame duration. Some partial H.265 joins in Apple exports were not exercised. Keep the original, play both joins and regenerate any sidecar checksum before delivery.

### Setup

**Heads up:** Download and run the 0.11.0 installer to upgrade. If you have 0.10.2, [save the entire old copy first](docs/INSTALL.md#upgrade-to-0110). Older installers and uninstallers can remove files you need to keep.

- Improved setup to preserve recovery copies and stop when installed files have changed.

## v0.10.2 | Apple ProRes and safer saves (2026-12-31)

- Fixed some ProRes MOV files made with Apple's tools, such as avconvert, being refused with a track header error.
- Fixed repairs continuing when an input or output folder was moved or replaced during the repair, including MXF picture files with separate sound files.

## v0.10.1 | CineForm and MXF timecode (2026-12-30)

### CineForm MOV

- CineForm MOVs from DaVinci Resolve, older Adobe apps, and the GoPro CineForm codec now take picture fixes. Before, only files written by FFmpeg did. [Formats](docs/FORMATS.md#cineform-mov) lists the files each app was tested with. A current version of Premiere Pro hasn't been tested yet.
- CineForm now works at more frame sizes and at any constant frame rate, with no color tag or a standard `nclc` tag that matches in both files.
- Older QuickTime layouts from Resolve and Adobe apps are now read.

### MXF timecode

- Fixed MXF fixes placed by timecode landing on the wrong frame when the file's timecode track disagrees with the timecode stamps stored beside its pictures.
- Hot/Splice now uses an MXF's timecode only if every stamp beside the pictures matches the timecode track. If a stamp disagrees, the data around the stamps gives another frame rate, or Hot/Splice can't read all the data that may hold a stamp, you can't use timecode to place a fix, find a frame or choose where a fix starts.
- Above 30 fps, that data must say which frame rate the stamps were written for. If it doesn't, timecode is refused.
- Above 30 fps, DaVinci Resolve writes those stamps in its own way. Hot/Splice reads them, and refuses timecode when they could also mean another frame.
- MXF files with a single frame at 47.952, 48, 50, 59.94 or 60 fps now refuse timecode when their only stamp could name two different frames. Use a frame number. Nothing changes for files with two or more frames.
- An MXF with no stamps can still use its timecode track, if the track fits the frame rate and covers the frame, and Hot/Splice can read the data where stamps would be.
- Above 60 fps, timecode is refused in any MXF that has stamps, because Hot/Splice can't check them.
- These refusals can include files whose timecode is right. `describe` and frame numbers still work in them, with a warning. A plan saved for one of them in 0.10.0 may be refused as out of date. Make it again.
- Fixed MXF files from DaVinci Resolve up to 30 fps being refused as damaged when their timecode crosses midnight.
- MXF files up to 30 fps whose stamps disagree with the timecode track are no longer refused outright. You can fix them by frame number.
- Fixed MXF timecode being accepted after the end of the timecode track. Those labels are now refused.
- Fixed MXF files up to 30 fps being refused over timecode flags that don't change the frame.
- Hot/Splice doesn't compare other timecode an MXF may carry, such as timecode in ancillary data or a second timecode track in the file's source information.

### Other MXF fixes

- Fixed OP-Atom MXF files from Avid Media Composer being refused as damaged when Avid pads the end of the picture data.
- Fixed narrow DNxHD in MXF, such as 960 × 720, being refused when Adobe Media Encoder labels it with its display width.
- Fixed interlaced DNxHD in MXF being refused when each field is labeled with the height of the whole frame.
- MXF files in a codec Hot/Splice doesn't support, such as XDCAM, now say so instead of saying the file is damaged.

### Lists, AI tools and guides

- Batch lists, fix lists and saved plans that repeat a field are now refused before any fix runs. They must also be standard JSON, so single-quoted text is refused. AI requests that repeat a field are refused too.
- The AI tools' plain-text output now shows the master's timecode warning.
- Fixed links to the install and repair guides in the downloads.
- MXF and CineForm MOV support no longer carries a beta label in the app or the guides. Machine-readable fields that say `"picture_repair_support":"beta"` are unchanged, so scripts that read them keep working. The limits in [MXF masters](docs/MXF.md) and [Formats](docs/FORMATS.md#cineform-mov) still apply.

## v0.10.0 | Several fixes, one master (2026-12-29)

**Heads up:** Hot/Splice is provided as is, without warranty. Keep your original master and check every new file in your own editing and QC tools before delivery. Hot/Splice includes no license to codec patents. [Read the notice](https://github.com/pixeltoolspost/hotsplice/blob/main/NOTICE).

- Added up to 32 picture and PCM sound fixes in one run for MOV masters, written to one new file.
- Added editor shorthand, including keypad timecode, In and Out marks and durations, with a preview of the exact range.
- Added speaker names and whole-track ranges for routing audio, such as sending the left channel of a fix to the left channel of a stem.
- Added camera, reel and color information to `describe` and the preview.
- Added support for matching embedded ICC color profiles in ProRes picture fixes.
- Added a warning when the master's timecode isn't linked to the picture, doesn't match its clock or stops early. The new file keeps the timecode as it was.
- Added a second, separate check of every repaired MOV. It reads your files again and works out the result from the frames and samples you asked for.
- Added HDR10 picture fixes in ProRes and DNxHR. The new file keeps the master's HDR values, and a fix with different values is refused with the setting to change.
- Added a picture levels check. If a fix has the right color tags and was exported at the wrong data levels, Hot/Splice stops before writing and says what to change. It never changes the levels itself.
- When a picture fix doesn't match, the message now shows what your master has, what your fix has and what to change. See [match your export](docs/MATCH-YOUR-EXPORT.md).
- Fixed some DaVinci Resolve masters being refused with "unsupported track header" because their sound runs a tiny fraction of a frame past the picture. This affects 0.9.0.
- Error messages now give the reason without `--verbose`.
- The AI tools now pass on Hot/Splice's own reason for a refusal and check the destination before asking for your approval.
- The AI tools can't accept a picture levels warning. Only you can, in your own terminal.
- The AI tools now wait up to 10 seconds when their approval database is busy, and Ctrl+C cancels the planning job they started.
- You can run `hotsplice-agent setup` again in the same folder, for example after an update. If Claude Desktop is already connected to another folder, setup says which one.
- The AI tools keep working when a media drive is disconnected and connected again. Approvals given before that have to be given again.
- Using the AI tools no longer adds files to the Hot/Splice folder. On a Mac, those files made the app's signature check fail.
- `hotsplice-agent setup --print-deny-rules` now works when no AI tool is installed.
- Completed the manual page and shell completions.

### Mac

- Fixed some masters being refused because macOS had added its own `com.apple.provenance` attribute to the new file. This affects 0.9.0.

### Windows

- Fixed the AI tools running a program planted in the media folder when they looked for Hot/Splice or Python. This affects 0.9.0, so [update if you use them](SECURITY.md#fixed-in-0100).
- `hotsplice.exe` is now signed. Windows can still show a warning for a new download.
- The AI tools' approval screen and messages now show Windows folders normally, without doubled backslashes.
- The approval command from the AI tools now works in Command Prompt as well as PowerShell.
- A plan or fix list saved with `>` in Windows PowerShell can now be used as it is.
- Symbols such as ™ now show correctly in Command Prompt and in guided mode.

### DNx MOV

- Added picture and PCM sound fixes for matching DNxHD MOVs in HD and DNxHR MOVs from SD to 8K, in the [listed sizes, rates and types](docs/FORMATS.md#dnxhd-and-dnxhr-mov).
- Tested with every DNxHR type and most DNxHD types from DaVinci Resolve 21.2.2, and with files made by FFmpeg. DNxHD types that store a narrower picture are refused. Media Composer exports are untested.
- DNx 4:4:4 can hold RGB or YCbCr. Hot/Splice reads which one from the pictures and refuses a fix that doesn't match the master.

### MXF beta

- Added picture fixes for matching ProRes and DNx masters in OP1a MXF, and for DNx picture files in OP-Atom, within the [tested limits](docs/MXF.md).
- Added PCM sound fixes for OP1a MXF masters.
- Tested with exports from DaVinci Resolve 21.2.2 and files from FFmpeg and BBC bmx. Files from Media Composer are untested. An MXF master takes one fix at a time.

### CineForm MOV beta

- Added picture fixes for matching progressive CineForm MOVs written by the same version of FFmpeg, in the [listed sizes and rates](docs/FORMATS.md#cineform-mov) from SD to 8K and up to 120 fps. The picture can be 10-bit 4:2:2, or 12-bit RGB with or without alpha.
- CineForm exports from Premiere, Resolve and GoPro are untested and may be refused.
- Added progress and Ctrl+C while CineForm files are checked. Every stored frame is scanned, so long files take a while.

## v0.9.0 beta | Fix it without the full render (2026-12-28)

**Heads up:** This is a beta, with builds for Mac, Windows and Linux. Keep your original master and check every new file before you deliver it.

- Added frame replacement in ProRes masters while preserving the original file.
- Added PCM sound fixes, from a single line on one channel up to whole stems.
- Added guided mode for dragging in a master and a fix and reviewing the edit before writing.
- Added checks that compare repaired media with the intended source before giving the new file its final name.
- Added MCP support for picture-only repairs with typed approval in your own terminal. Use a sandboxed agent or an MCP-only client.

Found a bug or have an idea? [Open an issue](https://github.com/pixeltoolspost/hotsplice/issues/new/choose) or email [jason@pixeltoolspost.com](mailto:jason@pixeltoolspost.com). Share only non-confidential details. Keep client footage out of reports.
