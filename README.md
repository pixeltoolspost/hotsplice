<picture>
  <source media="(max-width: 600px)" srcset="docs/art/social-preview.png">
  <img src="docs/art/hero-banner.png" alt="Hot/Splice by PixelTools. Replace frames. Keep the original audio and timecode.">
</picture>

# Hot/Splice™ 0.11.0 by PixelTools

**For when you only need to change one d&$n thing.**

Hot/Splice is a digital insert edit for a finished master. Export only the frames or the sound you need to change, and Hot/Splice puts them into a new copy of the master. Everything you already approved is copied across without re-encoding, and your original file is left alone.

It supports ProRes, DNxHD, DNxHR and CineForm in MOV, H.264 and H.265 in MOV and MP4, and several MXF formats. See [supported files](docs/FORMATS.md) for the exact limits. It's free for Mac, Windows and Linux.

<sub>Developed by Jason Bowdach. Published by PixelTools.</sub>

[![Release](https://img.shields.io/github/v/release/pixeltoolspost/hotsplice?label=release)](https://github.com/pixeltoolspost/hotsplice/releases)
[![License: GPL-3.0-only](https://img.shields.io/badge/license-GPL--3.0--only-blue)](LICENSE)
![For macOS 13 or later](https://img.shields.io/badge/macOS-13%2B-lightgrey)

**[Install](#install)** · [Use it with Claude](#use-it-with-claude) · [Your first fix](#your-first-fix) · [Supported files](#supported-files) · [Tested with](#tested-with) · [Questions](#questions) · [All guides](docs/README.md) · [Report a bug](#support)

## How it works

You export just the corrected frames, with the same picture settings as the master. Hot/Splice writes a new file with those frames in place and the rest of the picture copied from the master.

![The master, fix and new movie aligned at the replacement timecode, 01:00:03:00. The new movie uses the master's picture before and after the corrected frames.](docs/art/how-it-works.png)

It can also replace part of a PCM mix or stem and leave the picture intact. (PCM is uncompressed audio, the kind in a WAV.)

You drag in your files and answer one question at a time, or ask Claude for the fix in plain words.

## Install

These links install Hot/Splice 0.11.0.

Paste one line. It downloads Hot/Splice, checks the download, installs it for your account and lets you type `hotsplice`. It doesn't need an administrator password.

**Mac:** press Command-Space, type `terminal` and press Return. Copy this line, paste it into the window and press Return.

```sh
curl -fsSL https://raw.githubusercontent.com/pixeltoolspost/hotsplice/v0.11.0/setup.sh | sh
```

**Windows:** open **Start**, type `powershell` and press Enter. Copy this line, paste it into the window and press Enter.

```powershell
irm https://raw.githubusercontent.com/pixeltoolspost/hotsplice/v0.11.0/setup.ps1 | iex
```

**Linux:** open a terminal and use the Mac line.

**You should see** `Hot/Splice 0.11.0 is ready.` Now open a new window, type `hotsplice` and press Return. Drag in your master when it asks, then your fix.

If you have Claude Code or Codex, setup offers to connect it. Type the code it shows, or press Return to skip.

<details>
<summary><strong>If something stops it</strong></summary>

- **Your Mac says "Possible malware, Paste blocked":** click **Paste Anyway** only if the line starts with `curl -fsSL https://raw.githubusercontent.com/pixeltoolspost/hotsplice/`.
- **`hotsplice` isn't found:** close the window and open a new one.
- **The download didn't finish, or it's damaged:** nothing was installed. Paste the line again.
- **Hot/Splice is in use:** quit it and your AI tool, then paste the line again.

More in the [install guide](docs/INSTALL.md#if-something-goes-wrong).

</details>

<details>
<summary><strong>Download it yourself instead</strong></summary>

| System | File | To start |
| --- | --- | --- |
| Mac, macOS 13 or later | [Universal DMG](https://github.com/pixeltoolspost/hotsplice/releases/download/v0.11.0/hotsplice-0.11.0-macos-universal.dmg) | Drag Hot/Splice to Applications, then open it |
| Windows 10 or later, 64-bit | [Windows ZIP](https://github.com/pixeltoolspost/hotsplice/releases/download/v0.11.0/hotsplice-0.11.0-windows-x64.zip) | Extract the whole ZIP, then double-click `Guided.cmd` |
| Linux, Intel or AMD | [x86_64 tar.gz](https://github.com/pixeltoolspost/hotsplice/releases/download/v0.11.0/hotsplice-0.11.0-linux-x86_64.tar.gz) | Extract it and run `./payload/hotsplice` in that folder |
| Linux, ARM64 | [ARM64 tar.gz](https://github.com/pixeltoolspost/hotsplice/releases/download/v0.11.0/hotsplice-0.11.0-linux-arm64.tar.gz) | Extract it and run `./payload/hotsplice` in that folder |

The [install guide](docs/INSTALL.md) has the steps. Check your download against the [SHA-256 checksums](https://github.com/pixeltoolspost/hotsplice/releases/download/v0.11.0/SHA256SUMS). You can also read the setup script first, for [Mac and Linux](setup.sh) or [Windows](setup.ps1).

</details>

<details>
<summary><strong>Fix or remove Hot/Splice</strong></summary>

**Upgrade to 0.11.0:** use the 0.11.0 command above to download and run the installer. Do not rerun an older installer or use its uninstaller. If you have 0.10.2, [save the entire old copy first](docs/INSTALL.md#upgrade-to-0110) so you keep any personal files saved inside it.

**Repair 0.11.0:** run the 0.11.0 command again. If setup stops because it finds changed files or a recovery folder, follow the [recovery steps](docs/INSTALL.md#repair-or-remove-0110).

**Uninstall:** paste this. It removes the setup-managed copy and its Terminal or PowerShell command after checking the installed files. It offers to disconnect the AI tools connected to its Hot-Splice folder. Settings and history may remain, including connections to other folders. Your movies stay where you left them.

Mac or Linux:

```sh
curl -fsSL https://raw.githubusercontent.com/pixeltoolspost/hotsplice/v0.11.0/setup.sh | sh -s -- --remove
```

Windows:

```powershell
& ([scriptblock]::Create((irm https://raw.githubusercontent.com/pixeltoolspost/hotsplice/v0.11.0/setup.ps1))) -Remove
```

If you added Hot/Splice to the Claude app, also remove it on Claude's **Extensions** page.

</details>

### System requirements

- **Mac:** macOS 13 or later. Tested on Apple silicon. Intel Macs are untested.
- **Windows:** 64-bit Windows 10 or later.
- **Linux:** glibc 2.38 or newer and libstdc++ from GCC 13.2 or later, such as Ubuntu 24.04.

**New in 0.11.0**

- Repair H.264 and H.265 picture at matching cut points in MOV and MP4.
- Repair supported XDCAM, D-10/IMX, AVC-Intra, UHD XAVC-I and JPEG 2000 MXF. D-10/IMX and UHD AVC picture fixes require FFmpeg.
- Replace PCM sound in supported long-GOP AVC MXF while preserving the picture bytes.
- Preserve AS-11 delivery metadata and optionally mark an existing UK DPP PSE result **Not tested**. Hot/Splice never runs a PSE test.
- Check every picture in fixes up to 100 frames when Hot/Splice can decode them, and verify restored archive copies against a saved plan and checksums.
- Replace PCM sound in CineForm MOV.

The [changelog](CHANGELOG.md) has every version. If you set up the AI tools on Windows with 0.9.0, [update to get a security fix](SECURITY.md#fixed-in-0100).

Hot/Splice is free and open source under the GNU GPL v3, provided as is, without warranty. Use at your own risk. Keep your original master and check every new file in your own editing and QC tools before delivery. [Read the full notice](NOTICE).

## Use it with Claude

Tell Claude what to fix in plain words, on a Mac or a Windows PC. It checks your files and prepares the edit. Nothing is written until you approve it.

You need the [Claude app](https://claude.com/download) (its Free plan works), Hot/Splice, and [Python 3.11 or later](https://www.python.org/downloads/), which is also free.

1. Install Hot/Splice and Python.
2. Download [hotsplice.mcpb](https://github.com/pixeltoolspost/hotsplice/releases/download/v0.11.0/hotsplice.mcpb), double-click it and click **Install**.
3. Choose the folder with your master and your fix. On Windows, also choose `hotsplice.exe`.
4. Start a new chat and ask.

Here are some things to ask, with your own file names:

> Use Hot/Splice to tell me how to export a fix that matches master.mov.

> Use Hot/Splice to fix the title at 01:00:10:00 in master.mov with title.mov. Save it as master_v2.mov.

> Use Hot/Splice to verify the new movie and list the joins I should watch.

To approve a fix, paste the command Claude gives you into Terminal or PowerShell, check the edit, and type the code it shows.

Your movies stay on your computer. Claude gets the file names, technical details such as codec and timecode, and whatever you type. Check that your client allows that.

[Every step, with practice files](docs/CLAUDE-SETUP.md) · [Claude Code, Codex, Cursor and other AI tools](docs/AGENT-SETUP.md)

## When you need it

- The render took 12 hours. The glitch took one frame.
- QC found it. Of course QC found it.
- The lower third says "Jonh." It survived four rounds of approval.
- For when the client wants to change "just one shot" after it's locked and approved.
- For when you rendered out your feature film and forgot one clip was offline.

**One thing wrong. Don't render the whole thing again.**

## What you can fix

- Add the graphic you forgot to turn on, or correct a typo in a lower third.
- Re-render a bad frame from QC, or replace a shot that rendered offline.
- Drop in a late paint fix, or make a new client version with different title cards.
- Fix a line in a PCM dialogue stem, or replace part of the stereo mix.
- Work through a QC report in one go, with up to 32 fixes in one new master. Supported MOV and MXF OP1a files can mix picture and PCM fixes.

See the [picture and audio examples](docs/EXAMPLES.md).

## Your first fix

**New here?** [Follow the tutorial](docs/FIRST-FIX.md). It comes with a small practice master and shows what you should see at each step.

Say the lower third at `01:00:03:00` says "Jonh."

1. **Export only the fix.** Correct the title in your editing or grading application, then render just those frames. Match the master's codec and profile, frame size, frame rate and color settings. The fix must be the same length as the section it replaces, and it can be picture-only.
2. **Hand Hot/Splice both files.** Open a new Terminal or PowerShell window, type `hotsplice` and press Enter. Drag in the master and press Enter, then do the same with the fix. Press Enter again to choose a picture fix, and type the timecode where it starts. Press Enter to save next to the master as `master-fixed.mov`, or give it another name.
3. **Check it, then confirm.** Hot/Splice shows the edit it is about to make and where the new file will go. If both are right, type `yes` to write the movie. When it finishes, watch both joins and run your usual QC before you send it.

Your master is opened read-only the whole time.

- **No timecode track?** Give a frame number. The first frame is 0.
- **Fixing sound?** Drag in a WAV in step 2. If the sound is in a MOV, type `audio` when it asks what to change. To place sound, a bare number is a picture frame, and `sample 48000` is audio sample 48000.

## Supported files

| Master | Picture fixes | Sound fixes |
| --- | --- | --- |
| **ProRes** MOV | 422 Proxy, LT, 422 and HQ, plus 4444 and 4444 XQ with or without alpha. Progressive or interlaced. | PCM, from one channel to a full mix |
| **DNxHD** MOV | 1080p and 720p, plus 1080i with the top field first | PCM |
| **DNxHR** MOV | LB, SQ, HQ, HQX and 444, progressive, from SD to 8K | PCM |
| **CineForm** MOV | Progressive, up to 8K. [See the limits](docs/FORMATS.md#cineform-mov) | PCM |
| **H.264 and H.265** MOV and MP4 | Progressive, at qualified cut points. [See the limits](docs/FORMATS.md#h264-and-h265) | PCM in MOV |
| **MXF** | OP1a in ProRes, DNxHD, DNxHR, XDCAM, D-10/IMX, AVC-Intra, selected UHD XAVC-I and JPEG 2000, and DNx OP-Atom picture files, within [these limits](docs/MXF.md) | PCM in OP1a, including supported long-GOP AVC |

[HDR10 picture fixes](docs/HDR10.md) work in ProRes and DNxHR MOVs. The fix needs the same HDR values as the master.

- **Your master** must be self-contained, with one constant-rate picture track. To place a fix by timecode, it also needs a timecode track linked to its picture. Drop-frame is fine.
- **A picture fix** must match the master's codec, profile, frame size, frame rate and color settings. Some DNxHD types are still refused, so run `hotsplice check-donor` first.
- **A sound fix** must be PCM in a WAV or MOV with the master's sample rate and bit depth. With a DNx master, use a WAV.

[Formats](docs/FORMATS.md) has the full list of sizes, rates and types.

### Tested with

- **ProRes:** DaVinci Resolve, Premiere Pro, Compressor and FFmpeg
- **DNxHD and DNxHR:** DaVinci Resolve and FFmpeg
- **CineForm:** Generated CineForm MOV checks cover picture and PCM repairs. Earlier testing covered real exports from DaVinci Resolve, older Adobe apps and GoPro. Real app exports were not retested in the final 0.11.0 qualification.
- **H.265:** Generated partial repairs were tested. Some partial cases using Apple exports were not exercised.

Runs on Mac (Apple silicon), Windows and Linux.

### What doesn't work

- Interlaced or 3D CineForm, and CineForm in AVI or MXF.
- MXF outside the layouts and coding profiles in the [MXF guide](docs/MXF.md).
- IMF and DCP.
- Changing the length of the master. A fix replaces the same number of frames.
- Replacing compressed audio such as AAC.
- Several fixes at once in guided mode. Use a [fix list](docs/FIX-LISTS.md) for supported masters.

## What it checks

- **Before you confirm,** you see the exact frames and timecode, and a warning if the master's timecode looks wrong.
- **If the fix doesn't match,** Hot/Splice stops and tells you which export setting to change. For ProRes, DNx and CineForm, it also checks picture levels where it can measure them.
- **Before the new file gets its name,** Hot/Splice compares it with your master and your fix.

For H.264, H.265, XDCAM, AVC-Intra and JPEG 2000, the default check does not decode the pictures. [Verification](docs/VERIFICATION.md) explains what each check covers.

## Common tasks

Each one lists what you need, the guided answers, the one command, and how to check the result.

- **Picture:** [Fix a typo in a title](docs/COMMON-TASKS.md#fix-a-typo-in-a-title) · [Add a graphic you forgot](docs/COMMON-TASKS.md#add-a-graphic-you-forgot) · [Replace an offline or glitched shot](docs/COMMON-TASKS.md#replace-an-offline-or-glitched-shot)
- **Sound:** [Replace one line or one channel](docs/COMMON-TASKS.md#replace-one-line-or-one-channel) · [Replace a whole stem or mix](docs/COMMON-TASKS.md#replace-a-whole-stem-or-mix)
- **Both:** [Put several fixes in one new master](docs/COMMON-TASKS.md#put-several-fixes-in-one-new-master)
- **Every job:** [What to export](docs/COMMON-TASKS.md#what-to-export) · [Match your export](docs/MATCH-YOUR-EXPORT.md) · [Find the frame or timecode](docs/COMMON-TASKS.md#find-the-frame-or-timecode) · [Preview before writing](docs/COMMON-TASKS.md#preview-before-writing) · [Check the new file](docs/COMMON-TASKS.md#check-the-new-file) · [If it refuses the fix](docs/COMMON-TASKS.md#if-it-refuses-the-fix)

## Questions

**Does it change my master?**<br>
No. The master and the fix are opened read-only. Hot/Splice writes a new file, and it refuses a name that is already in use.

**Is the picture re-encoded?**<br>
Hot/Splice copies coded pictures from your master and fix without re-encoding. At some open H.265 joins it changes the restart picture’s slice headers. For supported XDCAM with timecode inside the pictures, it copies the master’s timecode bytes into the replacement pictures.

**Does my fix need sound?**<br>
No. The sound, timecode and other supported tracks come from the master.

**My export has handles. Now what?**<br>
[Make a plan](docs/USER-GUIDE.md#check-the-inputs-and-range). You tell Hot/Splice how many extra frames sit before the fix, and it uses only the ones you want.

**I have several fixes in one master.**<br>
Put them in one list. Hot/Splice checks them all, then writes one new master. Guided mode takes one fix at a time, so this is a command. [Fix lists](docs/FIX-LISTS.md) shows how to write one from a page of QC notes.

**Does it work with variable bitrate ProRes?**<br>
Yes. Export the fix with the same settings as the master.

**Does it work with DNx files from my editing app?**<br>
Most of them. Some DNxHD types are refused, and [Formats](docs/FORMATS.md#files-from-editing-apps) lists which.

**How much disk space do I need?**<br>
Room for a complete new copy of the movie. On a Mac, save to an APFS drive. An exFAT drive won't work as the destination.

**Do I have to use Terminal?**<br>
Yes, but not much. Guided mode asks one question at a time, and you can drag your files in. With [Claude](#use-it-with-claude), you only use it to approve each fix.

**Hot/Splice refused my fix, or says its levels look wrong.**<br>
The message shows what doesn't match and what to change in your export. If the levels are wrong, the fix was probably exported at different data levels from the master, such as full instead of video. [Match your export](docs/MATCH-YOUR-EXPORT.md) has the settings, and there's a page on [what to do if it refuses the fix](docs/COMMON-TASKS.md#if-it-refuses-the-fix).

## Command line

Run `hotsplice` with no arguments for the guided repair in [your first fix](#your-first-fix). To skip the guide, check that the files match, then give the timecode where the fix starts.

```sh
hotsplice check-donor master.mov fix.mov
hotsplice -i master.mov -patch fix.mov -at 01:00:03:00 corrected.mov
```

The second command writes and verifies `corrected.mov` as soon as you run it. It does not stop to ask. Add `--dry-run` to preview first. The commands call your fix the "patch" or "donor." Both mean the same file.

| To do this | Run |
| --- | --- |
| Read the master's settings | `hotsplice describe master.mov` |
| Get a frame number | `hotsplice timecode master.mov 01:00:03:00` |
| Replace PCM sound | `hotsplice -i master.mov -audio fix.wav -map-a 1.1=1.1 -at 01:00:03:00 new.mov` |
| Use an export with handles | `hotsplice plan master.mov fix.mov 72 96 0 > plan.json`<br>`hotsplice apply plan.json new.mov` |
| Recheck a finished file | `hotsplice verify --full-decode plan.json new.mov` |
| Make up to 32 fixes (MOV) | `hotsplice splice-many master.mov fixes.json new.mov` |

To try it without your own footage, use the [practice files](docs/FIRST-FIX.md). The [CLI reference](docs/CLI.md) has every command and option, and [Shorthand](docs/SHORTHAND.md) covers keypad timecode and In and Out marks. Scripts can read results with `--json`, and the [C library](docs/LIBRARY.md) uses the same engine.

## AI agents and MCP

Hot/Splice works with Claude Code, Codex, Cursor and other MCP clients. The [AI tool guide](docs/AGENT-SETUP.md) has the setup, the tools and how to lock an agent down. An agent can prepare a fix, but you approve it yourself in your own terminal.

Use a sandboxed agent or an MCP-only client. An agent with free use of your terminal could run Hot/Splice without asking you.

## Free and Pro

Free does the fix. Pro, a paid version coming later, saves time when there's a pile of them: fix lists from EDL, markers and QC lists, a post-savvy AI agent, and HDR10 light-level measuring. Every format, safety check and HDR-preserving repair stays free.

## Support

Found a bug or have an idea? [Open an issue](https://github.com/pixeltoolspost/hotsplice/issues/new/choose) or email [jason@pixeltoolspost.com](mailto:jason@pixeltoolspost.com). GitHub issues are public. Share only non-confidential details, and keep client footage, names and file paths out of reports.

## Contributing

You don't have to write code to help. [Tell us](https://github.com/pixeltoolspost/hotsplice/issues/new/choose) about a master Hot/Splice refused, or a job it couldn't do. We aren't accepting code contributions, but [Contributing](CONTRIBUTING.md) helps if you build or test it yourself.

## Reference

[All guides, by what you want to do](docs/README.md)

- **Start:** [Install](docs/INSTALL.md) · [First fix](docs/FIRST-FIX.md) · [Common tasks](docs/COMMON-TASKS.md) · [Fix lists](docs/FIX-LISTS.md) · [User guide](docs/USER-GUIDE.md) · [Examples](docs/EXAMPLES.md) · [Overview](docs/OVERVIEW.md) · [Quick start](docs/QUICK-START.md)
- **Files:** [Formats](docs/FORMATS.md) · [Match your export](docs/MATCH-YOUR-EXPORT.md) · [MXF](docs/MXF.md) · [HDR10](docs/HDR10.md) · [Limits](docs/LIMITS.md) · [Verification](docs/VERIFICATION.md) · [Troubleshooting](docs/TROUBLESHOOTING.md)
- **Commands and agents:** [Set up with Claude](docs/CLAUDE-SETUP.md) · [CLI](docs/CLI.md) · [Shorthand](docs/SHORTHAND.md) · [Agent setup](docs/AGENT-SETUP.md) · [Library](docs/LIBRARY.md)
- **Project:** [Changelog](CHANGELOG.md) · [Contributing](CONTRIBUTING.md)

### License and credits

The code is licensed under [GPL-3.0-only](LICENSE). See the [project notice](NOTICE) and [dependency licenses](THIRD_PARTY_LICENSES.md). The PixelTools names and logos and the artwork in `docs/art` are outside the GPL grant. The incorporated *Spring* stills retain their CC BY 4.0 license. See [artwork credits](docs/art/SOURCES.md).

*Spring* stills on this page by Blender Studio © Blender Foundation | [cloud.blender.org/spring](https://cloud.blender.org/spring) · [CC BY 4.0](https://creativecommons.org/licenses/by/4.0/). PixelTools cropped, resized and composited the stills to illustrate frame replacement.

## Open source, provided as is

The hotsplice command is free and open source under the GNU General Public License, version 3 only (GPL-3.0-only). This notice is about the command. The Hot/Splice desktop app for Mac and Windows is free to use but not open source, and comes with its own terms.

The command is provided "as is", without warranty of any kind, express or implied. You use it at your own risk. To the extent the law allows, PixelTools (Bowdacious Media LLC) and anyone else who shares it under the license are not liable for any loss or damage from using it or from being unable to use it.

Sections 15 to 17 of the license have the full terms. This notice adds no conditions to the license. If the two differ, the license applies.

### Before you deliver

Keep your original master. Open every new file in your own editing and QC tools before delivery, and watch and listen to both joins.

Hot/Splice's checks show what was copied from your master and your fix. They can't tell you that the fix is right or that the file meets a delivery spec.

### AI agents

If an AI agent prepares a fix, review it and approve it yourself. An agent's approval or a message in a chat doesn't replace yours.

### Codecs and patents

PixelTools does not grant or imply a license to anyone else's patents, including patents on codecs and file formats. You may need a license from the patent owner, depending on where you are and how you use the files. This takes nothing away from the rights the GPL gives you.

### Trademarks

Apple, Mac, macOS, ProRes, QuickTime and Touch ID are trademarks of Apple Inc. Avid, DNxHD, DNxHR and Media Composer are trademarks of Avid Technology, Inc. GoPro and CineForm are trademarks of GoPro, Inc. FFmpeg is a trademark of Fabrice Bellard. XDCAM is a trademark of Sony. AVC-Intra is a trademark of Panasonic. DaVinci Resolve is a trademark of Blackmagic Design. Adobe and Premiere are trademarks of Adobe. Windows, Windows Hello and PowerShell are trademarks of Microsoft. Linux is the registered trademark of Linus Torvalds in the U.S. and other countries. Ubuntu is a trademark of Canonical Ltd. GitHub is a trademark of GitHub, Inc. Claude is a trademark of Anthropic. Codex is a trademark of OpenAI. Other names belong to their owners.

These names only show which formats, systems and tools the text is about. PixelTools is not affiliated with, endorsed by, sponsored by or certified by these companies.

## Who makes it

Jason Bowdach develops and maintains Hot/Splice. See the [version history](CHANGELOG.md) and the [No Film School article](https://nofilmschool.com/pixeltools-hot-splice).

PixelTools: [Website](https://pixeltoolspost.com) · [Instagram](https://www.instagram.com/pixeltoolspost/) · [YouTube](https://www.youtube.com/channel/UCIcGQTUPjZ8lFNZ8HBWgrTA) · [Threads](https://www.threads.com/@pixeltoolspost) · [Facebook](https://www.facebook.com/PixelToolsPost/) · [Vimeo](https://vimeo.com/pixeltoolspost)<br>
Jason: [Website](https://jasonbowdach.com) · [GitHub](https://github.com/jbowdach) · [Instagram](https://www.instagram.com/jbowdacious) · [Threads](https://www.threads.com/@jbowdacious) · [LinkedIn](https://www.linkedin.com/in/jasonbowdach/) · [Facebook](https://www.facebook.com/jbowdach)

<p align="center"><a href="https://buymeacoffee.com/pixeltools"><img src="https://cdn.buymeacoffee.com/buttons/v2/default-yellow.png" alt="Buy me a coffee" width="130"></a></p>
