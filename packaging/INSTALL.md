# Install Hot/Splice

Hot/Splice is free, open source software under the GNU General Public License v3. It is provided as is, without warranty of any kind. Use it at your own risk. Keep your original master and check every new file before you deliver it.

## macOS

1. Open the universal DMG on macOS 13 or later. Drag **Hot/Splice** to **Applications**.
2. Open **Hot/Splice** from Applications. Follow Terminal’s prompts to drag in the finished master and its picture or audio fix.
3. To use the CLI from Terminal, click **Enable Terminal Commands** in the Hot/Splice window. Open a new Terminal window and run `hotsplice --help`. Setup supports the default macOS zsh and bash shells and runs as your current user.
4. To remove the Terminal commands, first choose **Hot/Splice → Remove Terminal Commands** in the app menu. Then move the app to Trash.

Windows and Linux builds are in beta.

## Optional agent setup

Run `hotsplice-agent setup` in the media workspace and review the proposed changes. Setup requires Python 3.11 or newer with `python3` available on macOS and Linux, or `py -3` on Windows. Run `hotsplice-agent uninstall` from that workspace before removing Hot/Splice if you want to remove the managed client configuration. Use the bundled agent setup guide. Use a sandboxed agent or an MCP-only client. Approve picture fixes yourself in a separate terminal.

## Verify and rebuild

Check the SHA-256 sidecar against the downloaded file. On macOS use `shasum -a 256 -c FILE.sha256`. On Linux use `sha256sum -c FILE.sha256`. On Windows compare the checksum against `Get-FileHash FILE -Algorithm SHA256`.

The installed `licenses/source` folder has the exact GPL Hot/Splice source, the pinned FFmpeg and json-c source archives, and the Hot/Splice Git revision. Follow the source README’s build instructions to rebuild the CLI with the bundled FFmpeg source or relink it with your modified compatible FFmpeg build. The dependency build records the library configuration in `licenses`. You may modify the library and reverse engineer the combined work to debug those changes under the applicable LGPL terms. Windows package documentation also identifies the MinGW-w64 and GNU toolchain packages used for its static runtime.
