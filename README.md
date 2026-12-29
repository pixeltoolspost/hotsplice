<picture>
  <source media="(max-width: 600px)" srcset="docs/art/social-preview.png">
  <img src="docs/art/hero-banner.png" alt="Hot/Splice by PixelTools. Replace frames. Keep the original audio and timecode.">
</picture>

*Spring* stills by Blender Studio © Blender Foundation | [cloud.blender.org/spring](https://cloud.blender.org/spring) · [CC BY 4.0](https://creativecommons.org/licenses/by/4.0/). PixelTools cropped, resized and composited the stills to illustrate frame replacement.

# Hot/Splice™ 0.9.0 beta

**For when you only need to change one d&$n thing.**

A digital insert edit for picture or sound in a finished ProRes master.
Export just the fix. Hot/Splice writes to a new file and leaves your original alone.

[![Release](https://img.shields.io/github/v/release/pixeltoolspost/hotsplice?include_prereleases&label=release)](https://github.com/pixeltoolspost/hotsplice/releases)
[![License: GPL-3.0-only](https://img.shields.io/badge/license-GPL--3.0--only-blue)](LICENSE)
![For macOS 13 or later](https://img.shields.io/badge/macOS-13%2B-lightgrey)
![Status: beta](https://img.shields.io/badge/status-beta-orange)

[Download](#download) · [Your first fix](#your-first-fix) · [Common tasks](#common-tasks) · [What you can fix](#what-you-can-fix) · [Supported files](#supported-files) · [Questions](#questions) · [Report a bug](#support)

## Download

| System | File | To start |
| --- | --- | --- |
| Mac, macOS 13 or later | [Universal DMG](https://github.com/pixeltoolspost/hotsplice/releases/download/v0.9.0/hotsplice-0.9.0-macos-universal.dmg) | Open it, drag Hot/Splice to Applications, then open it |
| Windows, 64-bit | [ZIP](https://github.com/pixeltoolspost/hotsplice/releases/download/v0.9.0/hotsplice-0.9.0-windows-x64-unsigned.zip) | Extract the whole ZIP, then double-click `Guided.cmd` |
| Linux, Intel or AMD | [tar.gz](https://github.com/pixeltoolspost/hotsplice/releases/download/v0.9.0/hotsplice-0.9.0-linux-x86_64.tar.gz) | Extract it and run `./payload/hotsplice` in that folder |
| Linux, ARM64 | [tar.gz](https://github.com/pixeltoolspost/hotsplice/releases/download/v0.9.0/hotsplice-0.9.0-linux-arm64.tar.gz) | Extract it and run `./payload/hotsplice` in that folder |

This is a beta. The Windows build isn't signed yet, so Windows may warn you before it runs. Intel Macs are untested. The Linux builds need glibc 2.38 or newer, such as Ubuntu 24.04. [SHA-256 checksums](https://github.com/pixeltoolspost/hotsplice/releases/download/v0.9.0/SHA256SUMS).

The master is rendered. Then you spot the missing graphic. Export just the corrected frames with the same picture settings. Hot/Splice writes a new file, copies the untouched picture frames without re-encoding them, and keeps the original master intact.

Hot/Splice is free and open source. It can also replace part of a PCM mix or stem while keeping the picture intact. (PCM is uncompressed audio, the kind in a WAV.) In this beta it runs in Terminal and asks you for one thing at a time. Developers also get a command-line tool and a C library.

![The master, fix and new movie aligned at the replacement timecode.](docs/art/how-it-works.png)

*Spring* stills by Blender Studio © Blender Foundation | [cloud.blender.org/spring](https://cloud.blender.org/spring) · [CC BY 4.0](https://creativecommons.org/licenses/by/4.0/). PixelTools cropped, resized and composited the stills to illustrate frame replacement.

The fix starts at `01:00:03:00`. The new movie uses the master’s picture before and after the corrected frames.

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

The beta was built and run on Apple silicon Macs. Intel Macs are untested. The [install guide](docs/INSTALL.md#macos) explains each step and has source build steps for [Linux](docs/INSTALL.md#linux) and [Windows x64](docs/INSTALL.md#windows-x64).

## Your first fix

Say the lower third at `01:00:03:00` says "Jonh."

1. **Export only the fix.** Correct the title in your editing or grading application, then render just those frames. Use the same ProRes profile, frame size, frame rate and color settings as the master. The fix must be the same length as the section it replaces and can be picture-only.
2. **Hand Hot/Splice both files.** Run `hotsplice` in Terminal. Drag in the master and press Enter. Drag in the fix and press Enter. Press Enter again to choose a picture fix, then type the timecode where the fix starts. Last, press Enter to save next to the master as `master-fixed.mov`, or give it another name.
3. **Check it, then confirm.** Hot/Splice shows the edit it is about to make and the name of the new file. Review the proposed edit and output path before confirming. Type `yes` to write the movie. When it finishes, watch both joins and run your usual QC before you send it.

Your master is opened read-only the whole time. The result is always a new file with a name that isn't already taken.

For an audio fix, drag in a WAV in step 2. If the sound is in a MOV, type `audio` when it asks what to change. For audio placement, a bare number is a picture frame. Type `sample 48000` to place at audio sample 48000.

If the master has no timecode track, give a frame number. The first frame is 0.

## Common tasks

Each one lists what you need, the guided answers, the one command, and how to check the result.

**Picture:** [Fix a typo in a title](docs/COMMON-TASKS.md#fix-a-typo-in-a-title) · [Add a graphic you forgot](docs/COMMON-TASKS.md#add-a-graphic-you-forgot) · [Replace an offline or glitched shot](docs/COMMON-TASKS.md#replace-an-offline-or-glitched-shot)

**Sound:** [Replace one line or one channel](docs/COMMON-TASKS.md#replace-one-line-or-one-channel) · [Replace a whole stem or mix](docs/COMMON-TASKS.md#replace-a-whole-stem-or-mix)

**Every job:** [What to export](docs/COMMON-TASKS.md#what-to-export) · [Find the frame or timecode](docs/COMMON-TASKS.md#find-the-frame-or-timecode) · [Preview before writing](docs/COMMON-TASKS.md#preview-before-writing) · [Check the new file](docs/COMMON-TASKS.md#check-the-new-file) · [If it refuses the fix](docs/COMMON-TASKS.md#if-it-refuses-the-fix)

## Why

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

See the [picture and audio examples](docs/EXAMPLES.md).

## What works, and what doesn't yet

| Works in this beta | Not yet |
| --- | --- |
| ProRes 422 Proxy, LT, 422 and HQ, plus 4444 and 4444 XQ, with or without alpha | DNxHD, DNxHR, H.264, H.265, XDCAM and other codecs |
| Self-contained QuickTime MOV masters, from SD up to 8K | MP4, MKV, MXF, IMF and DCP |
| Placing the fix by timecode, including drop-frame, or by frame number | Changing the length of the master. A fix replaces the same number of frames. |
| PCM audio fixes from a MOV or WAV, down to one channel | Replacing compressed audio such as AAC |
| Guided mode in Terminal, with a review step before anything is written | A desktop window with a preview |
| Ready-made builds for Mac, Windows and Linux | A signed Windows build |

The [roadmap](ROADMAP.md) has the order we plan to add these in. Plans can change.

## What it checks

Before the new file gets its final name, Hot/Splice compares every compressed picture with the master or the fix. It checks timing, the other tracks and supported metadata, then decodes the fix and the frame on either side. Add `--full-decode` to decode and compare every picture. Watch the joins and run your usual QC before you send it.

## Supported files

Use a self-contained QuickTime MOV with one constant-rate ProRes picture track. The supported profiles include ProRes 422 and 4444 families. Timecode placement needs a linked master timecode track. Use a frame index when the master has no usable picture clock. For audio fixes, use matching PCM in MOV or WAVE. Encoded audio fixes are unavailable. See [formats](docs/FORMATS.md) for details. The [roadmap](ROADMAP.md) lists the formats we plan to add next.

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
Do them one at a time. Use each checked result as the master for the next fix, with a new name each time. See [more than one fix](docs/USER-GUIDE.md#more-than-one-fix).

**How much disk space do I need?**
Room for a complete new copy of the movie. On a Mac, save to an APFS drive. An exFAT drive won't work as the destination.

**Do I have to use Terminal?**
For this beta, yes. Guided mode asks one question at a time. A desktop window with a preview is on the [roadmap](ROADMAP.md).

**Hot/Splice refused my fix.**
Check that the fix matches the master's profile, frame size, frame rate and color tags. See [what to do if it refuses the fix](docs/COMMON-TASKS.md#if-it-refuses-the-fix).

**Is it really free?**
Yes. Free and open source under [GPL-3.0-only](LICENSE).

## Commands, for the terminal crowd

Run `hotsplice` with no arguments in a terminal for a guided repair. Drop in the master and the fix when prompted. Review the proposed edit and output path before confirming.

To skip the guide, check the two files, then give Hot/Splice the timecode where the fix starts.

```sh
hotsplice check-donor master.mov fix.mov
hotsplice -i master.mov -patch fix.mov -at 01:00:03:00 corrected.mov
```

The commands call your fix the “patch” or “donor.” Both mean the same file. The first command checks that the files match. The second writes and verifies `corrected.mov`.

The second command writes the new file as soon as you run it. It does not stop to ask. Add `--dry-run` to preview first.

If your export has handles or you want to review the exact range first, [make a plan](docs/USER-GUIDE.md#check-the-inputs-and-range). To try it without your own footage, use the [quick start](docs/QUICK-START.md).

Scripts can read results with `--json`, and there is a C library that uses the same engine. See the [CLI reference](docs/CLI.md) and the [library guide](docs/LIBRARY.md).

## Use with an MCP client

This part is for people who let an AI agent run tools on their computer. If that isn't you, skip it.

Use a sandboxed agent or an MCP-only client. Typed confirmation does not prove human presence. Keep native writes out of the agent’s shell, including `apply`, direct picture splices (`-i ... -patch`), audio writes (`-audio`), `batch` and the interactive guide. Protect the terminal confirmation command, approval state and client configuration. The 0.9.0 beta uses typed terminal approval.

Follow the [agent setup guide](docs/AGENT-SETUP.md#first-approved-fix). MCP repairs are picture-only. Use the native CLI separately for PCM fixes. Ask the client to prepare a picture repair, then run the returned approval command yourself in a separate terminal. Review the exact edit and destination and type the confirmation there. After that approval, ask the client to apply through MCP and verify the output.

## Support

Found a bug or have an idea? [Open an issue](https://github.com/pixeltoolspost/hotsplice/issues/new/choose) or email [jason@pixeltoolspost.com](mailto:jason@pixeltoolspost.com). Share only non-confidential details. Keep client footage out of reports.

## Contributing

You don't have to write code to help. Tell us about a master Hot/Splice refused, or a delivery format you need, and that shapes what gets built next. For code, read [Contributing](CONTRIBUTING.md) before you start.

## Reference

[Overview](docs/OVERVIEW.md) · [Quick start](docs/QUICK-START.md) · [Common tasks](docs/COMMON-TASKS.md) · [User guide](docs/USER-GUIDE.md) · [Examples](docs/EXAMPLES.md) · [Formats](docs/FORMATS.md) · [Changelog](CHANGELOG.md) · [Roadmap](ROADMAP.md) · [CLI](docs/CLI.md) · [Library](docs/LIBRARY.md) · [Verification](docs/VERIFICATION.md) · [Troubleshooting](docs/TROUBLESHOOTING.md) · [Limits](docs/LIMITS.md) · [Contributing](CONTRIBUTING.md)

The code is licensed under [GPL-3.0-only](LICENSE). See the [project notice](NOTICE) and [dependency licenses](THIRD_PARTY_LICENSES.md). The PixelTools names and logos and the artwork in `docs/art` are outside the GPL grant. The incorporated *Spring* stills retain their CC BY 4.0 license. See [artwork credits](docs/art/SOURCES.md).

## Open source, provided as is

Hot/Splice is free, open source software under the GNU General Public License v3. It is provided “as is”, without warranty of any kind, express or implied. Use it at your own risk. Keep your original master and check every new file before you deliver it. To the extent the law allows, PixelTools (Bowdacious Media LLC) is not liable for any loss or damage from its use.

## Trademarks

Mac, macOS, ProRes and QuickTime are trademarks of Apple Inc. Windows is a trademark of Microsoft. Linux is the registered trademark of Linus Torvalds in the U.S. and other countries. Other names used in the docs are credited in the [notice](NOTICE).

PixelTools is not affiliated with, endorsed by or sponsored by these companies.

Created and maintained by Jason Bowdach ([@jbowdach](https://github.com/jbowdach)). Made by PixelTools.

<p align="center"><a href="https://buymeacoffee.com/pixeltools"><img src="https://cdn.buymeacoffee.com/buttons/v2/default-yellow.png" alt="Buy me a coffee" width="130"></a></p>
