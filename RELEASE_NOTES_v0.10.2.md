<!-- Release title: Hot/Splice v0.10.2: Apple ProRes and safer saves. Remove this line when you paste. -->
## What's new

- Fixed some ProRes MOV files made with Apple's tools, such as avconvert, being refused with a track header error.
- Fixed repairs continuing when an input or output folder was moved or replaced during the repair, including MXF picture files with separate sound files.

## Install

**Mac or Linux:** paste this into Terminal and press Return.

```sh
curl -fsSL https://raw.githubusercontent.com/pixeltoolspost/hotsplice/v0.10.2/setup.sh | sh
```

**Windows:** paste this into PowerShell and press Enter.

```powershell
irm https://raw.githubusercontent.com/pixeltoolspost/hotsplice/v0.10.2/setup.ps1 | iex
```

Then open a new window, type `hotsplice` and drag in your master. To update, paste the same line. [Every step](https://github.com/pixeltoolspost/hotsplice/blob/v0.10.2/docs/INSTALL.md), including how to remove it.

## Download it yourself

| System | File | To start |
| --- | --- | --- |
| Mac, macOS 13 or later | [Universal DMG](https://github.com/pixeltoolspost/hotsplice/releases/download/v0.10.2/hotsplice-0.10.2-macos-universal.dmg) | Open it, drag Hot/Splice to Applications, then open it |
| Windows, 64-bit | [ZIP](https://github.com/pixeltoolspost/hotsplice/releases/download/v0.10.2/hotsplice-0.10.2-windows-x64.zip) | Extract the whole ZIP, then double-click `Guided.cmd` |
| Linux, Intel or AMD | [tar.gz](https://github.com/pixeltoolspost/hotsplice/releases/download/v0.10.2/hotsplice-0.10.2-linux-x86_64.tar.gz) | Extract it and run `./payload/hotsplice` in that folder |
| Linux, ARM64 | [tar.gz](https://github.com/pixeltoolspost/hotsplice/releases/download/v0.10.2/hotsplice-0.10.2-linux-arm64.tar.gz) | Extract it and run `./payload/hotsplice` in that folder |
| Claude Desktop extension | [hotsplice.mcpb](https://github.com/pixeltoolspost/hotsplice/releases/download/v0.10.2/hotsplice.mcpb) | Install Hot/Splice and Python 3.11 or later first, then open this file |

Check your download against [SHA256SUMS](https://github.com/pixeltoolspost/hotsplice/releases/download/v0.10.2/SHA256SUMS). Intel Macs are untested. The Linux builds need glibc 2.38 and libstdc++ from GCC 13.2 or newer, such as Ubuntu 24.04. The source files attached to this release are for the parts built into the downloads.

If you use the AI tools, run the agent setup again after you update. Make a new plan for any fix you hadn't applied, because plans only work with the copy of Hot/Splice that made them.

## Tested with

- **ProRes:** DaVinci Resolve, Premiere Pro, Compressor and FFmpeg
- **DNxHD and DNxHR:** DaVinci Resolve and FFmpeg
- **CineForm (picture only):** DaVinci Resolve, older Adobe apps, GoPro and FFmpeg

Runs on Mac (Apple silicon), Windows and Linux.

## Known limits

- A fix has to be the same length as what it replaces.
- An MXF master takes one fix at a time. Test one of yours first.
- Some MXF files with correct timecode are refused, because Hot/Splice can't confirm it. Use a frame number for these.
- CineForm takes picture fixes only. Interlaced and 3D CineForm are refused.

[See every limit](https://github.com/pixeltoolspost/hotsplice/blob/v0.10.2/docs/LIMITS.md).

## Before you deliver

Hot/Splice is provided as is, without warranty. Keep your original master and check every new file in your own editing and QC tools before delivery. Hot/Splice includes no license to codec patents. [Read the notice](https://github.com/pixeltoolspost/hotsplice/blob/v0.10.2/NOTICE).

**Updating from 0.10.0?** If you fixed an MXF by timecode, watch the start and end of that fix. [What to look for](https://github.com/pixeltoolspost/hotsplice/blob/v0.10.2/docs/MXF.md).

**Updating from 0.9.0?** If you set up the AI tools on Windows, update, then run the agent setup again in each workspace. [Security details](https://github.com/pixeltoolspost/hotsplice/blob/v0.10.2/SECURITY.md#fixed-in-0100).

## Docs

[Install](https://github.com/pixeltoolspost/hotsplice/blob/v0.10.2/docs/INSTALL.md) · [Your first fix](https://github.com/pixeltoolspost/hotsplice/blob/v0.10.2/docs/FIRST-FIX.md) · [Supported formats](https://github.com/pixeltoolspost/hotsplice/blob/v0.10.2/docs/FORMATS.md) · [Troubleshooting](https://github.com/pixeltoolspost/hotsplice/blob/v0.10.2/docs/TROUBLESHOOTING.md) · [All guides](https://github.com/pixeltoolspost/hotsplice/blob/v0.10.2/docs/README.md) · [Full changelog](https://github.com/pixeltoolspost/hotsplice/blob/v0.10.2/CHANGELOG.md)

Found a bug or have an idea? [Open an issue](https://github.com/pixeltoolspost/hotsplice/issues/new/choose) or email [jason@pixeltoolspost.com](mailto:jason@pixeltoolspost.com). Issues are public, so keep client footage, names and file paths out of reports.

<sub>Developed by Jason Bowdach. Published by PixelTools.</sub>
