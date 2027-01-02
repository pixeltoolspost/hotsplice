# Limits

## What it won't do

- **Change the length.** Every fix replaces the same number of frames or samples, and the new movie runs as long as the master.
- **Convert a fix.** The fix has to [match the master](MATCH-YOUR-EXPORT.md).
- **Open MKV.** Use a supported MOV, MP4 or MXF instead.
- **Cut H.264, H.265 or XDCAM at any frame.** A fix must start and end at proven cut points in [H.264 and H.265](FORMATS.md#h264-and-h265) and [XDCAM](MXF.md#xdcam). If there are no usable cut points within the master, replace the whole movie.
- **Decode H.264, H.265, XDCAM, AVC-Intra or JPEG 2000.** Hot/Splice checks the stored pictures and doesn't look at the image. You can have [another decoder on your computer compare them](VERIFICATION.md#check-the-pictures-with-another-decoder). Play both cuts yourself either way.
- **Find every damaged H.264 or H.265 picture.** The slice check can find an isolated missing slice in a fix with a consistent slice layout. Damage inside a slice and missing slices in pictures with changing layouts can still pass.
- **Repair DCP, IMF or HTJ2K.** A DCP or IMF package lists checksums for its files. Changing a file alone would leave the package inconsistent.
- **Replace compressed sound**, such as AAC. Sound fixes are [PCM only](CLI.md#replace-pcm-audio).
- **Fade a sound fix in a fix list.** A [fix list](FIX-LISTS.md) puts 2 to 32 fixes into one new master, and its sound fixes start and end with hard cuts.

DNxHD, DNxHR and CineForm work in [specific sizes and types](FORMATS.md#dnxhd-and-dnxhr-mov). For narrow DNxHD in MOV, both files must carry the tested Resolve 720p 100 labels.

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
