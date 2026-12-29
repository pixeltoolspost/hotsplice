# Roadmap

What the beta does, and what we want to add after it. Plans can change.

## Now

This beta is tested on macOS. Windows and Linux are in testing.

- **Picture fixes in ProRes.** Replace frames in a finished ProRes MOV.
- **Sound fixes in PCM.** Replace part of a mix, a stem or a single channel.
- **Guided drag and drop.** Drag your master and your fix into the terminal and answer a few questions.
- **MCP server.** Prepare and verify picture repairs with an MCP client and approve the exact edit in your own terminal.

See [supported files](docs/FORMATS.md), [current limits](docs/LIMITS.md) and the [changelog](CHANGELOG.md).

## Next

- **Ready-made builds.** For Windows, Mac and Linux, coming soon.
- **Built-in bug report.** For now, report bugs through [GitHub Issues](https://github.com/pixeltoolspost/hotsplice/issues/new/choose) or email [jason@pixeltoolspost.com](mailto:jason@pixeltoolspost.com).

### Planned formats, in order

1. **DNxHD and DNxHR.** Then uncompressed, CineForm, AVC-Intra and JPEG 2000.
2. **MP4.** Fix an MP4 and get an MP4 back.
3. **H.264, H.265 and XDCAM.** These only cut cleanly at certain frames. Hot/Splice will show you the nearest ones.
4. **MKV.** With its chapters, tags and attachments kept.
5. **MXF.** For broadcast masters.
6. **IMF, then DCP.** For streaming and cinema packages. Encrypted DCPs too, using your own keys.

## Later

- **Desktop preview.** Drop in the master and the fix, check the preview, and run it.
- **Encoded audio.** Replace compressed audio tracks as well as PCM.
