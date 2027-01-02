# Build command packages

Run from a clean Git checkout with full history. The builder snapshots the committed source, checks the archive, builds pinned dependencies and emits artifacts with SHA-256 sidecars. Follow the [source build guide](../docs/INSTALL.md#get-the-source-and-downloads) to get the pinned dependency archives.

```sh
packaging/build.sh --command-only macos 0.11.0 /path/to/distfiles /path/to/output
packaging/build.sh --command-only windows 0.11.0 /path/to/distfiles /path/to/output
packaging/build.sh --command-only linux 0.11.0 /path/to/distfiles /path/to/output
```

- **macOS:** Use a macOS SDK, CMake and the source build tools. The DMG contains arm64 and x86-64 slices with a macOS 13 deployment target. Without signing configuration, it has an `-unsigned` suffix. For distribution, set both `HOT_SPLICE_MAC_APP_IDENTITY` to an existing Developer ID Application identity and `HOT_SPLICE_NOTARY_PROFILE` to an existing notary profile. The builder signs the app and disk image, waits for notarization and verifies the stapled ticket.
- **Windows:** Use x86-64 Linux with MinGW-w64, CMake and `zip`. Extract the unsigned ZIP, sign and timestamp `hotsplice.exe`, verify the Authenticode signature and rezip its enclosing folder as `hotsplice-0.11.0-windows-x64.zip`. Review the recorded MinGW toolchain packages, notices and corresponding-source obligations before distribution.
- **Linux:** Use native x86-64 and ARM64 Linux environments with CMake, C++20, make and archive tools. Build on the oldest supported GNU runtime. The command links to the host GNU runtime and statically links the bundled FFmpeg and json-c libraries.

Test the exact shipped files on their target systems. Generate `SHA256SUMS` from the final assets using their release filenames.
