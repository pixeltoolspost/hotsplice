# Contributing

We are not accepting code contributions yet. Bug reports and feature ideas are very welcome: please [open an issue](https://github.com/pixeltoolspost/hotsplice/issues/new/choose).

The notes below help if you build or test Hot/Splice yourself.

Build the CLI and run the [practice workflow](docs/QUICK-START.md). The `tests/` directory contains fixture generators and acceptance scripts. For behavior changes, include a small synthetic or shareable fixture, the targeted checks you ran, and the OS and source commit tested. Keep client files, private paths and credentials out of issues and patches.

Some behavior is fixed. Inputs are opened read-only, the result goes to a new path, and the file is verified before it gets its final name. A change has to keep all of that. Update the documentation when a supported workflow changes.

## MXF

See [MXF masters](docs/MXF.md) for what is supported. `-DHOTSPLICE_MXF_WRITE=ON` is the default. With `OFF`, the build can describe an MXF but not repair it.

Hot/Splice accepts closed, frame-wrapped OP1a files with one DNxHD, DNxHR or ProRes picture track, linear PCM sound, retained data tracks and any number of partitions. It also accepts clip-wrapped DNx OP-Atom picture files. If their sound is in separate OP-Atom files, every sound file must be beside the master, match it and stay unchanged. The fix needs identical picture descriptors, so export it with the same writer and settings. Sound repair works on OP1a only. Growing, encrypted and multi-clip files and OP-Atom ProRes are refused. MXF supports additional thin-raster DNxHD types and some adaptive colour transform variants beyond the [QuickTime limits](docs/FORMATS.md#dnxhd-and-dnxhr-mov).

The output is written once from start to end, never by patching a copy. `src/mxf_verify.cpp` checks it without the reader or writer code, so keep `mxf.hpp` out of that file. `tests/mxf_write.py` covers one layout in depth. `tests/mxf_wide.py` covers the other layouts and command routes, and needs `raw2bmx` and `mxf2raw` from BBC bmx. Each file lists its groups at the end.

Run `python3 tests/mxf_d10.py BUILD NEW_WORK_DIRECTORY generated BMX_BIN` for the six D-10 picture modes, AES3 audio and damaged-output controls. The `real` group takes a local sample directory after `BMX_BIN`. It compares decoded pictures and samples with FFmpeg and reopens MXF outputs with bmx.

Run `python3 tests/mxf_broadcast.py BUILD NEW_WORK_DIRECTORY avc BMX_BIN` for AS-11 and AVC-Intra fixtures. Use `mpeg` for XDCAM-based broadcast layouts and the index, BodyOffset and caption controls. The `real` group takes a local sample directory after `BMX_BIN`.

Run `python3 tests/mxf_opaque_audio.py BUILD NEW_WORK_DIRECTORY generated BMX_BIN` for sound-only AVC fixtures with reordered pictures and retained-byte verification controls. The `real` group takes a local sample directory after `BMX_BIN`.

Run `python3 tests/mxf_uhd_avc.py BUILD NEW_WORK_DIRECTORY generated BMX_BIN` for the UHD AVC-Intra rate and colour matrix, refusal controls, and independent FFmpeg checks of picture repairs. The `real` group takes a local Sony sample directory after `BMX_BIN`.

Not a programmer? A clear bug report, or a description of a job Hot/Splice couldn't do, helps as much as a patch. [Open an issue](https://github.com/pixeltoolspost/hotsplice/issues/new/choose).
