# Install Hot/Splice

Hot/Splice is free and open source under the GNU GPL v3, provided as is, without warranty. Use at your own risk. Keep your original master and check every new file in your own editing and QC tools before delivery. The included notice also covers codecs, patents and trademarks.

## macOS

1. Open the universal DMG on macOS 13 or later. Drag **Hot/Splice** to **Applications**.
2. Open **Hot/Splice** from Applications. Follow Terminal’s prompts to drag in the finished master and its picture or audio fix.
3. To use the CLI from Terminal, click **Enable Terminal Commands** in the Hot/Splice window. Open a new Terminal window and run `hotsplice --help`. Setup supports the default macOS zsh and bash shells and runs as your current user.
4. To remove the Terminal commands, first choose **Hot/Splice → Remove Terminal Commands** in the app menu. Then move the app to Trash.

## Windows

1. Extract the whole ZIP and keep its files together in a permanent folder, such as `C:\Tools\Hotsplice`.
2. Double-click `Guided.cmd` for the guided workflow, or open PowerShell in that folder and run `.\hotsplice.exe --version`.
3. To run `hotsplice` in any folder, add the folder to **Path** under **Edit environment variables for your account**, then open a new window.
4. To remove Hot/Splice, delete the folder and its Path entry.

## Linux

1. Run `./payload/hotsplice --version` in the extracted folder. It needs glibc 2.38 or later.
2. To install it for your account, run `sh install.sh`. It adds `hotsplice` and `hotsplice-agent` to `~/.local/bin`. Set `HOT_SPLICE_PREFIX` to use a different folder.
3. To remove or replace it, run `~/.local/share/hotsplice/uninstall.sh`.

## Optional agent setup

Run `hotsplice-agent setup` in the media workspace and review the proposed changes. For Claude Desktop, run `hotsplice-agent setup --clients desktop`. Setup requires Python 3.11 or newer with `python3` available on macOS and Linux, or a Python Launcher installed in the usual Windows system or per-user location. Keep Python and Hot/Splice outside the media workspace. For other Windows Python locations, start the companion script with the absolute path to that Python executable. Run `hotsplice-agent uninstall` from that workspace before removing Hot/Splice if you want to remove the managed client configuration. Read the bundled guide, `AGENT-SETUP.md`, for each client. Use a sandboxed agent or an MCP-only client. Approve fixes yourself in a separate terminal.

## Verify and rebuild

Download `SHA256SUMS` from the same release page and keep it beside your download. On macOS run `shasum -a 256 --ignore-missing -c SHA256SUMS`. On Linux run `sha256sum --ignore-missing -c SHA256SUMS`. On Windows compare the line for your file against `Get-FileHash FILE -Algorithm SHA256`. A package you build yourself comes with its own `.sha256` file.

The installed `licenses/source` folder has the exact GPL Hot/Splice source, the pinned FFmpeg and json-c source archives, and the Hot/Splice Git revision. Follow the source README’s build instructions to rebuild the CLI with the bundled FFmpeg source or relink it with your modified compatible FFmpeg build. The dependency build records the library configuration in `licenses`. You may modify the library and reverse engineer the combined work to debug those changes under the applicable LGPL terms. Windows package documentation also identifies the MinGW-w64 and GNU toolchain packages used for its static runtime.
