# Build desktop packages

Run from a clean Git checkout. The four arguments are target, version (or the literal `preview`), pinned source archive directory, and output directory. See the [source build guide](../docs/INSTALL.md#get-the-source-and-downloads) for the dependency archives. The package builder snapshots the committed source and builds that snapshot with fresh pinned dependencies. It emits the artifact and a SHA-256 sidecar. `preview` uses the reserved internal numeric metadata `0.0.0` when required by the platform.

The builder uses Python 3 to check the staged guides before compiling. Link to another file in the payload or use its full public URL.

Use a macOS SDK and CMake for the Mac build. The disk image contains arm64 and x86-64 slices and sets a macOS 13 deployment target. Set `HOT_SPLICE_MAC_APP_IDENTITY` to your Developer ID Application identity and `HOT_SPLICE_NOTARY_PROFILE` to your keychain notary profile. The build signs the app and disk image, submits the image, and validates its stapled ticket. Omit both for an unsigned developer image.

The ARM64 Linux archive builds on a native ARM64 Linux guest. The Linux builder needs CMake, C++20, make and normal archive tools. Build against the oldest glibc and libstdc++ baseline you mean to support. The desktop archive links to the host GNU runtime and statically links the packaged FFmpeg and json-c. The Windows cross-build also needs MinGW-w64 and NSIS on the Debian-family build host. The MinGW runtime package metadata and copyright files are copied from that host. Review those materials and any corresponding-source requirements for the specific toolchain before distributing the EXE.

Example with the explicit non-release input:

```sh
packaging/build.sh macos preview /path/to/distfiles /path/to/output
```

The GUI launcher starts the CLI with no arguments in an interactive console. Checkouts that predate guided mode display CLI usage. The optional agent command uses the MCP implementation committed in the same checkout. Builds without that implementation print an availability message. Test both before you distribute a package.

## Authenticode signing

The Windows builder emits an unsigned setup EXE. The separate Windows signing entry point uses Azure Artifact Signing. Supply configuration through the environment entries `AZURE_TENANT_ID`, `AZURE_CLIENT_ID`, `AZURE_CLIENT_SECRET`, `TRUSTED_SIGNING_ENDPOINT`, `TRUSTED_SIGNING_ACCOUNT`, and `TRUSTED_SIGNING_CERT_PROFILE`. The configured principal needs Artifact Signing Certificate Profile Signer access. Install the Windows SDK SignTool and matching Artifact Signing client Dlib.

```powershell
.\packaging\windows\sign.ps1 -Installer C:\path\to\Hotsplice-VERSION-windows-x86_64-unsigned.exe -SignTool C:\path\to\signtool.exe -Dlib C:\path\to\Azure.CodeSigning.Dlib.dll
```

The script emits a signed copy and a fresh checksum only after Windows verifies a timestamped Authenticode signature from the expected organization, Bowdacious Media LLC. Test and retain those exact bytes for distribution. [Microsoft Artifact Signing setup](https://learn.microsoft.com/en-us/azure/artifact-signing/how-to-signing-integrations)
