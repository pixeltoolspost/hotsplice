# What works now

> Unapproved draft for Hot/Splice 0.11.0.

- **Picture fixes in MOV.** Replace frames in ProRes, CineForm, DNxHD and DNxHR, including the tested Resolve DNxHD 720p 100 labels. [Supported formats](docs/FORMATS.md)
- **H.264 and H.265 in MOV and MP4.** Replace picture groups at proven cut points. Hot/Splice checks the coded pictures by default. [Cut points and display settings](docs/FORMATS.md#h264-and-h265)
- **Picture fixes in MXF.** Repair supported ProRes, DNx, XDCAM, AVC-Intra and JPEG 2000 OP1a masters, or DNx OP-Atom picture files. [MXF masters](docs/MXF.md)
- **Sound fixes in PCM.** Replace part of a mix, a stem or a single channel in supported MOV and OP1a masters. [Sound fixes](docs/CLI.md#replace-pcm-audio)
- **Several fixes in one run.** Place up to 32 fixes in a supported MOV, MP4 or MXF master and write one new file. [Fix lists](docs/FIX-LISTS.md)
- **HDR10.** Picture fixes in supported ProRes and DNxHR masters keep the master's HDR values. [HDR10](docs/HDR10.md)
- **Guided repair and MCP.** Drag a master and fix into the guided terminal workflow, or prepare and verify a repair through an MCP client with terminal approval. [Quick start](docs/QUICK-START.md) · [MCP setup](docs/AGENT-SETUP.md)

The CLI runs on Mac, Windows and Linux. [Current limits](docs/LIMITS.md) · [Verification](docs/VERIFICATION.md) · [Changelog](CHANGELOG.md)
