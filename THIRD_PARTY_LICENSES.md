# Third-party licenses

The Hot/Splice source is licensed under [GPL-3.0-only](LICENSE). The combined executable also includes components under their own licenses.

| Component | Configuration and license |
|---|---|
| FFmpeg 9.0.2, libavformat, libavcodec and libavutil | **LGPL-3.0-or-later**. The pinned build enables version 3 and disables GPL, nonfree and automatic external libraries. It selects the native MOV and MXF demuxers and ProRes, DNxHD/DNxHR, CineForm and 24-bit PCM decoders. |
| json-c 0.19 | **MIT**. The pinned build supplies the JSON parser and writer. |
| libebur128 1.2.6 | **MIT**. The bundled source measures gated loudness and true peak. Its portable queue header carries the **BSD-3-Clause** notice. [Upstream source](https://github.com/jiixyj/libebur128/releases/tag/v1.2.6) |
| Linux glibc and GNU compiler runtimes | The static Linux target also incorporates parts of the system C library and compiler runtimes. Keep the distribution's notices and applicable source or relink materials. GNU runtime portions covered by the GCC Runtime Library Exception retain its terms. |
| Windows MinGW-w64 and GNU compiler runtimes | The static Windows target incorporates toolchain runtime objects and imports Windows system DLLs. Keep the toolchain component notices for a redistributed build. |

The CineForm packet validator uses the reduced FFmpeg table-18 codebook
in [cfhd_vlc.hpp](https://github.com/pixeltoolspost/hotsplice/blob/main/src/codecs/cfhd_vlc.hpp) and the FFmpeg encoder quantization
tables in [cfhd_quantizers.hpp](https://github.com/pixeltoolspost/hotsplice/blob/main/src/codecs/cfhd_quantizers.hpp), both under LGPL-2.1-or-later. The
GoPro CineForm SDK is available under Apache-2.0 or MIT. Hot/Splice
incorporates no SDK code or binaries. GoPro and CineForm are trademarks
of GoPro, Inc. Their use identifies the codec and implies no affiliation.
[GoPro CineForm SDK](https://github.com/gopro/cineform-sdk)

## Compatibility and distribution

Hot/Splice uses GPL version 3 only. The pinned dependency build and CMake gate select FFmpeg with LGPL version 3 enabled, and GPL and nonfree options disabled. [FFmpeg build guidance](https://ffmpeg.org/general.html)

Static distribution is subject to the LGPL combined-work terms. Anyone who distributes a build must include the applicable notices and licenses, corresponding library source and a way for recipients to relink the application with a modified library. The build prefix saves the FFmpeg and json-c notices and exact FFmpeg configure arguments. `scripts/build-deps.sh` checks the source archives against pinned checksums before it builds them. If you distribute a build, also check the licenses of the toolchain runtimes linked into it. [FFmpeg distribution checklist](https://ffmpeg.org/legal.html) · [LGPL 3.0](https://www.gnu.org/licenses/lgpl-3.0.html)
