# Limits

- A splice replaces one run of frames and keeps the master's length and timing. Export the fix with matching picture settings. Use the separate [PCM audio command](CLI.md#replace-pcm-audio) for audio fixes. See the [roadmap](../ROADMAP.md) for encoded audio and additional formats.
- Hot/Splice writes a new file and needs space for the entire result. Use a destination directory you control. Other processes that can change directory entries can interfere with publication or cleanup. On macOS there is a small interval between checking the staging entry and renaming it. The tool checks the published identity afterward.
- Native file flags, including Finder Hidden, BSD immutable and append-only flags and Windows Hidden and Read-only attributes, can differ or prevent staging. Supported extended attributes are checked separately.
- A forced stop or power loss can leave staging behind or lose a recent directory update. A retry starts from the beginning.
- The parser caps aggregate MOV metadata at 256 MiB and a stored picture at 1 GiB. Plan files are limited to 64 KiB and batch lists to 1 MiB.
