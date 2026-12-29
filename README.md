<picture>
  <source media="(max-width: 600px)" srcset="docs/art/social-preview.png">
  <img src="docs/art/hero-banner.png" alt="Hot/Splice by PixelTools. Replace frames. Keep the original audio and timecode.">
</picture>

*Spring* stills by Blender Studio © Blender Foundation | [cloud.blender.org/spring](https://cloud.blender.org/spring) · [CC BY 4.0](https://creativecommons.org/licenses/by/4.0/). PixelTools cropped, resized and composited the stills to illustrate frame replacement.

# Hot/Splice™ 0.10.0 by PixelTools

**For when you only need to change one d&$n thing.**

Hot/Splice is a digital insert edit for a finished master. Export only the frames or the sound you need to change, and Hot/Splice puts them into a new copy of the master. Everything you already approved is copied across without re-encoding, and your original file is left alone.

It works on QuickTime MOV masters in ProRes, DNxHD, DNxHR and CineForm (beta, picture only), and on MXF masters (beta).

[![Release](https://img.shields.io/github/v/release/pixeltoolspost/hotsplice?include_prereleases&label=release)](https://github.com/pixeltoolspost/hotsplice/releases)
[![License: GPL-3.0-only](https://img.shields.io/badge/license-GPL--3.0--only-blue)](LICENSE)
![For macOS 13 or later](https://img.shields.io/badge/macOS-13%2B-lightgrey)

[Download](#download) · [Your first fix](#your-first-fix) · [Common tasks](#common-tasks) · [Supported files](#supported-files) · [Command line](#command-line) · [AI agents and MCP](#ai-agents-and-mcp) · [Questions](#questions) · [Report a bug](#support)

## Why I made it

Post production has become hard enough. I'm Jason Bowdach, and I designed Hot/Splice to make one very annoying part of it a bit easier. It's built to fit into your workflow and automation, with Claude and other agents.

## Download

| System | File | To start |
| --- | --- | --- |
| Mac, macOS 13 or later | [Universal DMG](https://github.com/pixeltoolspost/hotsplice/releases/download/v0.10.0/hotsplice-0.10.0-macos-universal.dmg) | Open it, drag Hot/Splice to Applications, then open it |
| Windows, 64-bit | [ZIP](https://github.com/pixeltoolspost/hotsplice/releases/download/v0.10.0/hotsplice-0.10.0-windows-x64.zip) | Extract the whole ZIP, then double-click `Guided.cmd` |
| Linux, Intel or AMD | [tar.gz](https://github.com/pixeltoolspost/hotsplice/releases/download/v0.10.0/hotsplice-0.10.0-linux-x86_64.tar.gz) | Extract it and run `./payload/hotsplice` in that folder |
| Linux, ARM64 | [tar.gz](https://github.com/pixeltoolspost/hotsplice/releases/download/v0.10.0/hotsplice-0.10.0-linux-arm64.tar.gz) | Extract it and run `./payload/hotsplice` in that folder |

[SHA-256 checksums](https://github.com/pixeltoolspost/hotsplice/releases/download/v0.10.0/SHA256SUMS).

### System requirements

- **Mac:** macOS 13 or later. Tested on Apple silicon. Intel Macs are untested.
- **Windows:** 64-bit Windows
- **Linux:** glibc 2.38 or newer, such as Ubuntu 24.04

New in 0.10.0: several fixes in one run, DNxHD and DNxHR masters, CineForm and MXF betas, HDR10 picture fixes, camera and color details in the preview, and warnings about timecode problems already in your master. If you set up the AI tools on Windows with 0.9.0, [update to get a security fix](SECURITY.md#fixed-in-0100). See the [changelog](CHANGELOG.md).

Hot/Splice is free and open source under the GNU GPL v3, provided as is, without warranty. Use at your own risk. Keep your original master and check every new file in your own editing and QC tools before delivery. [Read the full notice](NOTICE).

## How it works

The master is rendered. Then you spot the missing graphic. Export just the corrected frames with the same picture settings. Hot/Splice writes a new file, copies the untouched picture frames without re-encoding them, and keeps the original master intact.

![The master, fix and new movie aligned at the replacement timecode.](docs/art/how-it-works.png)

*Spring* stills by Blender Studio © Blender Foundation | [cloud.blender.org/spring](https://cloud.blender.org/spring) · [CC BY 4.0](https://creativecommons.org/licenses/by/4.0/). PixelTools cropped, resized and composited the stills to illustrate frame replacement.

The fix starts at `01:00:03:00`. The new movie uses the master’s picture before and after the corrected frames.

Hot/Splice can also replace part of a PCM mix or stem while keeping the picture intact. (PCM is uncompressed audio, the kind in a WAV.) It runs in Terminal and asks you for one thing at a time. Developers also get a command-line tool and a C library.

## Your first fix

Say the lower third at `01:00:03:00` says "Jonh."

1. **Export only the fix.** Correct the title in your editing or grading application, then render just those frames. Use the same codec and profile, frame size, frame rate and color settings as the master. The fix must be the same length as the section it replaces and can be picture-only.
2. **Hand Hot/Splice both files.** Run `hotsplice` in Terminal. Drag in the master and press Enter. Drag in the fix and press Enter. Press Enter again to choose a picture fix, then type the timecode where the fix starts. Last, press Enter to save next to the master as `master-fixed.mov`, or give it another name.
3. **Check it, then confirm.** Hot/Splice shows the edit it is about to make and the name of the new file. Review the proposed edit and output path before confirming. Type `yes` to write the movie. When it finishes, watch both joins and run your usual QC before you send it.

Your master is opened read-only the whole time. The result is always a new file with a name that isn't already taken.

For an audio fix, drag in a WAV in step 2. If the sound is in a MOV, type `audio` when it asks what to change. For audio placement, a bare number is a picture frame. Type `sample 48000` to place at audio sample 48000.

If the master has no timecode track, give a frame number. The first frame is 0.

## Common tasks

Each one lists what you need, the guided answers, the one command, and how to check the result.

**Picture:** [Fix a typo in a title](docs/COMMON-TASKS.md#fix-a-typo-in-a-title) · [Add a graphic you forgot](docs/COMMON-TASKS.md#add-a-graphic-you-forgot) · [Replace an offline or glitched shot](docs/COMMON-TASKS.md#replace-an-offline-or-glitched-shot)

**Sound:** [Replace one line or one channel](docs/COMMON-TASKS.md#replace-one-line-or-one-channel) · [Replace a whole stem or mix](docs/COMMON-TASKS.md#replace-a-whole-stem-or-mix)

**Both:** [Put several fixes in one new master](docs/COMMON-TASKS.md#put-several-fixes-in-one-new-master)

**Every job:** [What to export](docs/COMMON-TASKS.md#what-to-export) · [Match your export](docs/MATCH-YOUR-EXPORT.md) · [Find the frame or timecode](docs/COMMON-TASKS.md#find-the-frame-or-timecode) · [Preview before writing](docs/COMMON-TASKS.md#preview-before-writing) · [Check the new file](docs/COMMON-TASKS.md#check-the-new-file) · [If it refuses the fix](docs/COMMON-TASKS.md#if-it-refuses-the-fix)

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
- Fix a line in a PCM dialogue stem or replace part of the stereo mix. The picture stays intact.
- Work through a QC report in one go. List up to 32 picture and sound fixes for a MOV master and get one new file. MXF masters take one fix at a time.

See the [picture and audio examples](docs/EXAMPLES.md).

## Supported files

Use a self-contained QuickTime MOV with one constant-rate picture track, or an [MXF master](docs/MXF.md) (beta). The table covers MOV.

| Master | Picture fixes | Sound fixes |
| --- | --- | --- |
| **ProRes** | 422 Proxy, LT, 422, HQ, 4444 and 4444 XQ, with or without alpha. Progressive or interlaced. Tested from SD to 8K. | PCM, from one channel to a full mix |
| **DNxHD** (new) | 1080p and 720p, plus 1080i with the top field first | PCM |
| **DNxHR** (new) | LB, SQ, HQ, HQX and 444, progressive, from SD to 8K, including common cinema and vertical sizes | PCM |
| **CineForm** (new, beta) | FFmpeg files only, progressive, in the [listed sizes](docs/FORMATS.md#cineform-mov-beta) from SD to 8K and up to 120 fps. 10-bit 4:2:2, or 12-bit RGB with or without alpha. Write both files with the same version of FFmpeg. | Not yet |

HDR10 picture fixes work in ProRes and DNxHR. The fix needs the same HDR values as the master.

DNx support is tested with DaVinci Resolve exports and files made by FFmpeg. Some DNxHD types are still refused. Run `check-donor` first.

The fix has to match the master's codec, profile, frame size, frame rate and color settings. For a sound fix, use PCM in a WAV or MOV with the master's sample rate and bit depth. With a DNx master, use a WAV.

To place a fix by timecode, the master needs a timecode track linked to its picture. Otherwise use a frame number. See [formats](docs/FORMATS.md) for the full list and the [roadmap](ROADMAP.md) for what's planned.

### What works, and what doesn't yet

| Works now | Not yet |
| --- | --- |
| ProRes 422 Proxy, LT, 422 and HQ, plus 4444 and 4444 XQ, with or without alpha | H.264 and H.265 (next), XDCAM and other codecs |
| New: matching DNxHD MOVs in HD, and DNxHR MOVs from SD to 8K, including 4:4:4, in the [listed sizes and rates](docs/FORMATS.md#dnxhd-and-dnxhr-mov) | DNx frame sizes, rates and color settings outside that list |
| New: HDR10 picture fixes in ProRes and DNxHR | HDR in CineForm |
| New (beta): progressive CineForm MOVs written by FFmpeg, in the [listed sizes and rates](docs/FORMATS.md#cineform-mov-beta) from SD to 8K | CineForm from Premiere, Resolve or GoPro. It's untested and may be refused. |
| Self-contained QuickTime MOV masters, from SD up to 8K | MP4 and MKV (next), IMF and DCP |
| New (beta): OP1a MXF masters in ProRes, DNxHD and DNxHR, and DNx OP-Atom picture files, within the [tested limits](docs/MXF.md) | Other MXF types, and MXF in XDCAM, AVC-Intra or JPEG 2000 |
| Placing the fix by timecode, including drop-frame, or by frame number | Changing the length of the master. A fix replaces the same number of frames. |
| PCM audio fixes from a MOV or WAV, down to one channel | Replacing compressed audio such as AAC |
| Several fixes in one run for MOV masters, [from a list](docs/CLI.md#several-fixes-to-one-master) | Several fixes at once in an MXF master or in guided mode |
| Guided mode in Terminal, with a review step before anything is written, and ready-made builds for Mac, Windows and Linux | A signed Windows build |

The [roadmap](ROADMAP.md) lists what we plan to add. Plans can change.

## What it checks

Before the new file gets its final name, Hot/Splice compares every compressed picture with the master or the fix. It checks timing, the other tracks and supported metadata, then decodes the fix and the frame on either side. Add `--full-decode` to decode and compare every picture.

Before you confirm, the preview lists the camera, reel and color information it recognizes in the master. It also warns you if the master's timecode isn't linked to the picture, doesn't match the picture's clock or stops early. Hot/Splice keeps that timecode as it found it.

Matching settings don't prove the pictures match. A fix can carry the right color tags and still be exported at full data levels when the master is at video levels. Hot/Splice compares the pictures in the fix with the ones they replace. If the levels look wrong, it stops before writing and tells you what to change in the export. If you meant to change them, type `yes` when it asks, or add `--accept-levels`. See [Match your export](docs/MATCH-YOUR-EXPORT.md).

Watch the joins and run your usual QC before you send it.

## Free and Pro

Free does the fix. Pro, a paid version coming later, saves time when there's a pile of them: fix lists from EDL, markers and QC lists, a post-savvy AI agent, and HDR10 light-level measuring. Every format, safety check and HDR-preserving repair stays free.

## Questions

**Does it change my master?**
No. The master and the fix are opened read-only. Hot/Splice writes a new file, and it refuses a name that is already in use.

**Is the picture re-encoded?**
No. The frames you already approved are copied across as they are. The corrected frames come straight from your export.

**Does my fix need sound?**
No. A picture-only export is enough. The sound, timecode and other supported tracks come from the master.

**My export has handles. Now what?**
[Make a plan](docs/USER-GUIDE.md#check-the-inputs-and-range). You tell Hot/Splice how many extra frames sit before the fix and it uses only the ones you want.

**I have several fixes in one master.**
Put them in one list. Hot/Splice checks them all, then writes one new master. Guided mode takes one fix at a time, so this is a [command](docs/COMMON-TASKS.md#put-several-fixes-in-one-new-master).

**Does it work with DNx files from my editing app?**
Most DaVinci Resolve exports work. We tested every DNxHR type and most DNxHD types from Resolve 21.2.2 on a Mac. The [formats page](docs/FORMATS.md#files-from-editing-apps) lists the ones it refuses. Exports from Media Composer are untested. Run `hotsplice check-donor` on your master and fix to find out before you start.

**How much disk space do I need?**
Room for a complete new copy of the movie. On a Mac, save to an APFS drive. An exFAT drive won't work as the destination.

**Do I have to use Terminal?**
Yes. Guided mode asks one question at a time, and you can drag your files in.

**Hot/Splice refused my fix.**
Check that the fix matches the master's codec, profile, frame size, frame rate, color tags and data levels. The message shows what your master has, what your fix has and what to change. See [match your export](docs/MATCH-YOUR-EXPORT.md) and [what to do if it refuses the fix](docs/COMMON-TASKS.md#if-it-refuses-the-fix).

**Hot/Splice says the levels of my fix look wrong.**
The fix was probably exported at different data levels from the master, such as full instead of video. The message says what to change. [Match your export](docs/MATCH-YOUR-EXPORT.md) has the settings.

**Is it really free?**
Yes. Free and open source under [GPL-3.0-only](LICENSE).

## Command line

Run `hotsplice` with no arguments for the guided repair in [your first fix](#your-first-fix). To skip the guide, check the two files, then give Hot/Splice the timecode where the fix starts.

```sh
hotsplice check-donor master.mov fix.mov
hotsplice -i master.mov -patch fix.mov -at 01:00:03:00 corrected.mov
```

The commands call your fix the “patch” or “donor.” Both mean the same file. The first command checks that the files match. The second writes and verifies `corrected.mov`.

The second command writes the new file as soon as you run it. It does not stop to ask. Add `--dry-run` to preview first.

| To do this | Run |
| --- | --- |
| See what the master is before you export | `hotsplice describe master.mov` |
| Check that a fix matches the master | `hotsplice check-donor master.mov fix.mov` |
| Turn a timecode into a frame number | `hotsplice timecode master.mov 01:00:03:00` |
| Replace picture | `hotsplice -i master.mov -patch fix.mov -at 01:00:03:00 new.mov` |
| Replace PCM sound | `hotsplice -i master.mov -audio fix.wav -map-a 1.1=1.1 -at 01:00:03:00 new.mov` |
| Preview without writing | Add `--dry-run` to either command |
| Use exact frames from an export with handles | `hotsplice plan master.mov fix.mov 72 96 0 > plan.json`, then `hotsplice apply plan.json new.mov` |
| Check a finished file again | `hotsplice verify --full-decode plan.json new.mov` |
| Put up to 32 fixes in one MOV master | `hotsplice splice-many master.mov fixes.json new.mov` |

If your export has handles or you want to review the exact range first, [make a plan](docs/USER-GUIDE.md#check-the-inputs-and-range). To try it without your own footage, use the [quick start](docs/QUICK-START.md).

The [CLI reference](docs/CLI.md) has every command and option. [Shorthand](docs/SHORTHAND.md) covers keypad timecode and In and Out marks, and the [install guide](docs/INSTALL.md) covers setup on each system. Scripts can read results with `--json`, and a C library uses the same engine. See the [library guide](docs/LIBRARY.md).

## AI agents and MCP

**Use Hot/Splice with Claude.** Install Hot/Splice and Python 3.11 or later. Put your master and your fix in one folder, open a terminal there and run `hotsplice-agent setup`. Type the confirmation it shows, then ask Claude to fix your master. Nothing is written until you approve the plan yourself in your terminal. These steps need version 0.10.0, which is releasing today. New to Claude? [Follow the step-by-step guide](docs/AGENT-SETUP.md#new-to-claude-start-here).

This part is for people who let an AI agent run tools on their computer. If that isn't you, skip it.

Use a sandboxed agent or an MCP-only client. Typed confirmation does not prove human presence. Keep native writes out of the agent’s shell, including `apply`, direct picture splices (`-i ... -patch`), audio writes (`-audio`), `splice-many`, `batch` and the interactive guide. Protect the terminal confirmation command, approval state and client configuration. Hot/Splice uses typed terminal approval.

Follow the [agent setup guide](docs/AGENT-SETUP.md#first-approved-fix). Through MCP, an agent can prepare one picture fix, or a list of 2 to 32 picture and PCM fixes. For a single sound fix, use the command line yourself. Ask the client to prepare the repair, then run the returned approval command yourself in a separate terminal. Review the exact edit and destination and type the confirmation there. After that approval, ask the client to apply through MCP and verify the output.

The MCP tools are `inspect`, `describe`, `check_donor`, `timecode`, `plan`, `plan_many`, `apply`, `verify`, `job_status` and `cancel_job`. Picture fixes work on MOV and MXF masters. Lists are for MOV masters. If Hot/Splice warns that the levels of a fix look wrong, the agent stops there. Only a person at a terminal can accept that warning.

## Build it on your Mac

You only need this if you would rather build from source. You build Hot/Splice once from Terminal, then run it. You need Apple's command-line tools (`xcode-select --install`) and CMake (with [Homebrew](https://brew.sh), `brew install cmake`).

Pick a folder whose path has no spaces, then run these one at a time. If one fails, fix it before moving on.

```sh
git clone https://github.com/pixeltoolspost/hotsplice.git
cd hotsplice
mkdir -p out/distfiles
curl -fL https://ffmpeg.org/releases/ffmpeg-9.0.2.tar.xz -o out/distfiles/ffmpeg-9.0.2.tar.xz
curl -fL https://s3.amazonaws.com/json-c_releases/releases/json-c-0.19.tar.gz -o out/distfiles/json-c-0.19.tar.gz
export MACOSX_DEPLOYMENT_TARGET=13.0
bash scripts/build-deps.sh macos out/distfiles out/deps-macos
cmake -S . -B out/build-macos -DCMAKE_BUILD_TYPE=Release -DMEDIA_PATCH_DEPS_DIR="$PWD/out/deps-macos/prefix"
cmake --build out/build-macos -j 4
cmake --install out/build-macos --prefix "$PWD/out/install-macos"
export PATH="$PWD/out/install-macos/bin:$PATH"
hotsplice
```

The last command starts guided mode. The `PATH` line lasts for that Terminal window. In a new one, go back to the `hotsplice` folder and run that line again.

The [install guide](docs/INSTALL.md#macos) explains each step and has source build steps for [Linux](docs/INSTALL.md#linux) and [Windows x64](docs/INSTALL.md#windows-x64).

## Support

Found a bug or have an idea? [Open an issue](https://github.com/pixeltoolspost/hotsplice/issues/new/choose) or email [jason@pixeltoolspost.com](mailto:jason@pixeltoolspost.com). GitHub issues are public. Share only non-confidential details, and keep client footage, names and file paths out of reports.

## Contributing

You don't have to write code to help. Tell us about a master Hot/Splice refused, or a delivery format you need, and that shapes what gets built next. For code, read [Contributing](CONTRIBUTING.md) before you start.

## Reference

[Overview](docs/OVERVIEW.md) · [Quick start](docs/QUICK-START.md) · [Install](docs/INSTALL.md) · [Agent setup](docs/AGENT-SETUP.md) · [Common tasks](docs/COMMON-TASKS.md) · [User guide](docs/USER-GUIDE.md) · [Examples](docs/EXAMPLES.md) · [Formats](docs/FORMATS.md) · [Match your export](docs/MATCH-YOUR-EXPORT.md) · [MXF](docs/MXF.md) · [Changelog](CHANGELOG.md) · [Roadmap](ROADMAP.md) · [CLI](docs/CLI.md) · [Shorthand](docs/SHORTHAND.md) · [Library](docs/LIBRARY.md) · [Verification](docs/VERIFICATION.md) · [Troubleshooting](docs/TROUBLESHOOTING.md) · [Limits](docs/LIMITS.md) · [Contributing](CONTRIBUTING.md)

The code is licensed under [GPL-3.0-only](LICENSE). See the [project notice](NOTICE) and [dependency licenses](THIRD_PARTY_LICENSES.md). The PixelTools names and logos and the artwork in `docs/art` are outside the GPL grant. The incorporated *Spring* stills retain their CC BY 4.0 license. See [artwork credits](docs/art/SOURCES.md).

## Open source, provided as is

Hot/Splice is free and open source under the GNU General Public License, version 3 only (GPL-3.0-only).

It is provided "as is", without warranty of any kind, express or implied. You use it at your own risk. To the extent the law allows, PixelTools (Bowdacious Media LLC) and anyone else who shares it under the license are not liable for any loss or damage from using it or from being unable to use it.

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

Created and maintained by Jason Bowdach ([@jbowdach](https://github.com/jbowdach)). Made by PixelTools.

<p align="center"><a href="https://buymeacoffee.com/pixeltools"><img src="https://cdn.buymeacoffee.com/buttons/v2/default-yellow.png" alt="Buy me a coffee" width="130"></a></p>
