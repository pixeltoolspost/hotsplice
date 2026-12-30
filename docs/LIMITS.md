# Limits

## What it won't do

- **Change the length.** Every fix replaces the same number of frames or samples, and the new movie runs as long as the master.
- **Convert a fix.** The fix has to [match the master](MATCH-YOUR-EXPORT.md).
- **Open MP4, MKV, H.264 or HEVC.** They're next on the [roadmap](../ROADMAP.md).
- **Replace compressed sound**, such as AAC. Sound fixes are [PCM only](CLI.md#replace-pcm-audio).
- **Put a list of fixes into an MXF.** [MXF masters](MXF.md) take one fix at a time. A [fix list](FIX-LISTS.md) puts 2 to 32 fixes into a MOV master, and its sound fixes start and end with hard cuts.
- **Fix sound in a CineForm master.** Those take picture fixes only.

DNxHD, DNxHR and CineForm work in [specific sizes and types](FORMATS.md#dnxhd-and-dnxhr-mov).

## Disk and folders

- You need room for a complete new movie.
- Save to a folder you control. Another program that moves or renames files there can get in the way. On a Mac there's a very short gap between checking the finished file and giving it its name, so Hot/Splice checks it again afterward.
- A force quit or a power cut can leave a temporary file behind, or lose the newest change to the folder. The next try starts from the beginning. See [recovery](USER-GUIDE.md#recover-after-an-interruption).
- File flags may not carry over, and some can stop the write. That covers Hidden in Finder, Hidden and Read-only on Windows, and the BSD immutable and append-only flags. Supported extended attributes are [checked separately](VERIFICATION.md#file-attributes).

## Size limits

| Item | Limit |
| --- | --- |
| Metadata in a MOV | 256 MiB |
| One stored picture | 1 GiB |
| A plan or fix list | 64 KiB |
| A batch list | 1 MiB |
