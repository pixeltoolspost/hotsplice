# Roadmap

What Hot/Splice does now, and what we want to add next. Plans can change, and nothing here has a date.

## Now

Hot/Splice has builds for Mac, Windows and Linux.

- **Picture fixes in ProRes.** Replace frames in a finished ProRes MOV.
- **Sound fixes in PCM.** Replace part of a mix, a stem or a single channel.
- **Several fixes in one run.** List up to 32 picture and sound fixes for a MOV master and get one new file.
- **DNxHD and DNxHR MOV.** New, including 4:4:4, in the [listed sizes, rates and types](docs/FORMATS.md#dnxhd-and-dnxhr-mov).
- **HDR10.** New. Picture fixes in ProRes and DNxHR keep the master's HDR values.
- **MXF.** New and in beta, for [ProRes and DNx masters](docs/MXF.md) in OP1a, and DNx in OP-Atom. One fix at a time.
- **CineForm MOV.** New and in beta, for matching files written by FFmpeg, from SD to 8K.
- **Guided drag and drop.** Drag your master and your fix into the terminal and answer a few questions.
- **MCP server.** Prepare and verify repairs with an MCP client and approve the exact edit in your own terminal.

See [supported files](docs/FORMATS.md), [current limits](docs/LIMITS.md) and the [changelog](CHANGELOG.md).

## Next

- **MP4 and MKV.** Fix an MP4 and get an MP4 back. For MKV, keep its chapters, tags and attachments.
- **H.264 and H.265 (HEVC).** These only cut cleanly at certain frames. Hot/Splice will show you the nearest ones.
- **Wider CineForm.** More frame sizes, frame rates and exports from other apps.
- **More MXF.** XDCAM, AVC-Intra and other broadcast types.
- **A signed Windows build.**
- **Built-in bug report.** For now, report bugs through [GitHub Issues](https://github.com/pixeltoolspost/hotsplice/issues/new/choose) or email [jason@pixeltoolspost.com](mailto:jason@pixeltoolspost.com).

## Later

- **More picture codecs.** XDCAM, uncompressed, AVC-Intra and JPEG 2000.
- **IMF and DCP.** For streaming and cinema packages. Encrypted DCPs too, using your own keys.
- **Encoded audio.** Replace compressed audio tracks as well as PCM.
