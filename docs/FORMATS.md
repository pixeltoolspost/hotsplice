# Formats

Start with a finished ProRes QuickTime movie. The MOV must contain its own media and use a single picture track. Check your master and fix together with [`check-donor`](CLI.md#inspect-and-check-a-donor). The .mov extension alone can't tell you whether the two files will work.

| Part | Current coverage |
| --- | --- |
| Picture | One constant-rate ProRes track. The fixture coverage includes 422 Proxy, LT, 422 and HQ, plus 4444 and 4444 XQ with and without alpha. |
| Raster | Tested sizes include SD, HD, DCI, UHD, portrait and 8K. The coded frame area is capped at 8192 × 4320 pixels. |
| Scan | Progressive and supported field orders. Use a donor with the same scan and field order. |
| Timing | Exact rates from the MOV sample table, including tested integer and fractional rates. Frame zero follows any supported sample-aligned leading trim. |
| Sound | Picture-only masters and donors work. Supported 48 kHz, 24-bit little-endian stereo and 5.1 PCM tracks are retained, and can have their own duration. Supported AAC tracks are copied as stored packets. |
| Timecode | Optional. A matching linked clock enables non-drop placement or drop-frame placement at 29.97, 59.94 and 119.88 fps, within the range covered by that clock. |
| Other tracks | The timing tests cover retention of AAC and timed-text tracks. Additional tracks are accepted only when their structure and samples can be copied and verified. |

Run `hotsplice describe master.mov` before exporting your fix to check the master’s picture settings and tracks. The macOS timing suite covers picture-only files, separate track lengths, drop-frame boundaries, varied rasters and simple leading trims. Windows and Linux are in testing. See [tested platforms](INSTALL.md#tested-platforms).

## Match the donor

Match the master’s codec profile, raster, pixel aspect, time per frame, field order, color and relevant sample-description metadata. This includes HDR signaling and alpha where present. The fix supplies picture only. Supported sound, caption and timecode tracks come from the master.

## Audio fixes

Use matching PCM in MOV or WAVE, including supported Broadcast WAVE, RF64 and BW64 files. Match the sample rate, bit depth and integer or float format. Hot/Splice can handle different byte orders. Use the [channel map](CLI.md#replace-pcm-audio) to choose which tracks or channels to change. Encoded audio such as AAC can be retained in supported picture jobs. Encoded audio replacement is unavailable.

PCM replacement passed independent checks on macOS. Native Linux and Windows checks for audio fixes are pending.

## What can trigger a refusal

External media references, multiple picture tracks, fragmented or encrypted files, unsupported rotation or edit lists, ambiguous timing, and media chunks outside or overlapping the sample area can all cause a refusal. For timecode edits, use a label that exists in the master's clock. Use a numeric position when that clock is absent or short. MP4, MKV, MXF, H.264, HEVC and other formats on the [roadmap](../ROADMAP.md) are planned.
