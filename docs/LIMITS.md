# Limits

- Every fix keeps the master's length and timing. Export it with matching settings. A single command makes one picture or [PCM audio](CLI.md#replace-pcm-audio) fix. A [fix list](CLI.md#several-fixes-to-one-master) takes 2 to 32 for a MOV master, with hard cuts for audio.
- DNxHD, DNxHR and CineForm support covers [specific layouts](FORMATS.md#dnxhd-and-dnxhr-mov). CineForm masters accept picture fixes only. [MXF masters](MXF.md) take one fix at a time. See the [roadmap](../ROADMAP.md) for encoded audio and additional formats.
- Hot/Splice writes a new file and needs space for the entire result. Use a destination directory you control. Other processes that can change directory entries can interfere with publication or cleanup. On macOS there is a small interval between checking the staging entry and renaming it. The tool checks the published identity afterward.
- Native file flags, including Finder Hidden, BSD immutable and append-only flags and Windows Hidden and Read-only attributes, can differ or prevent staging. Supported extended attributes are checked separately.
- A forced stop or power loss can leave staging behind or lose a recent directory update. A retry starts from the beginning.
- The parser caps aggregate MOV metadata at 256 MiB and a stored picture at 1 GiB. Plan files and fix lists are limited to 64 KiB and batch lists to 1 MiB.
- MP4, MKV, H.264 and HEVC are not supported. They are next on the [roadmap](../ROADMAP.md).
