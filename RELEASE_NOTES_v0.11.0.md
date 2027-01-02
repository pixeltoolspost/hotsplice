- Added H.264 and H.265 picture repairs at matching cut points in MOV and MP4.
- Added picture repairs for supported XDCAM, AVC-Intra and JPEG 2000 MXF, and multiple fixes per master.
- Added restored-copy verification with a saved plan and checksums.

### Broadcast MXF

- Added D-10/IMX picture and PCM repairs and UHD AVC-Intra and selected XAVC-I picture repairs.
- Added PCM repair in supported long-GOP AVC MXF with the original picture bytes.
- Preserved AS-11 metadata and added a choice to mark the existing UK DPP PSE result **Not tested**.

D-10/IMX and UHD AVC picture repairs require FFmpeg to check every output frame. Tests used generated files for the D-10 format and audio matrix, long-GOP AVC sound repairs, and AVC-Intra 300 and 480. Selected AS-11 and IMX samples and one UHD XAVC-I camera mode also went through repair and verification. Hot/Splice never runs a PSE test. Run one on the repaired programme and use your own delivery QC.

### Picture and sound

- Improved levels checks to examine every inserted picture in fixes of up to 100 frames where Hot/Splice can decode them, with an option for longer fixes.
- Fixed PQ and HLG labels in DNxHR MXF and added a warning when a ProRes MOV's color tags disagree with its picture headers.
- Fixed PCM repair timecodes at fractional rates and added PCM repair for CineForm MOV.

Thanks to Tashi Trieu for reporting these.

CineForm PCM repairs were tested with generated files. Tests for Dolby E carrier refusals used generated preambles, including split mono tracks. This release also accepts matching DNxHD 720p 100 MOV at 24 fps and more Apple MOV exports with a rounded final frame duration. Some partial H.265 joins in Apple exports were not exercised. Keep the original, play both joins and regenerate any sidecar checksum before delivery.

### Setup

**Heads up:** Download and run the 0.11.0 installer to upgrade. If you have 0.10.2, [save the entire old copy first](docs/INSTALL.md#upgrade-to-0110). Older installers and uninstallers can remove files you need to keep.

- Improved setup to preserve recovery copies and stop when installed files have changed.
