# Install Hot/Splice

Developed by Jason Bowdach. Published by PixelTools.

The `hotsplice` command displays this notice.

> Hot/Splice is free and open source under the GNU GPL v3, provided as is, without warranty. Use at your own risk. Keep your original master and check every new file in your own editing and QC tools before delivery.

The included notice also covers codecs, patents and trademarks.

## Upgrade to 0.11.0

Use the 0.11.0 command in the install guide at https://github.com/pixeltoolspost/hotsplice/blob/v0.11.0/docs/INSTALL.md to download and run the installer. Do not rerun an older installer or use its uninstaller. If you have 0.10.2, quit Hot/Splice and your AI tools and move the entire old app or folder to a safe place outside the staging and recovery folders. Keep your settings and matching command links. Run `hotsplice --version` after installing, then check the saved copy for personal files.

## macOS

1. Open the universal DMG on macOS 13 or later. Drag **Hot/Splice** to **Applications**.
2. Open **Hot/Splice** and choose **Open Guided Repair** to start a repair in Terminal.
3. Choose **Enable Terminal Commands** to add the commands for your account. Open a new Terminal and run `hotsplice --version`.
4. Before moving Hot/Splice to Trash, choose **Remove Terminal Commands** if you enabled them.

## Windows

1. Extract the ZIP to a folder you can keep. Leave its contents together.
2. Double-click `Guided.cmd`, or open PowerShell in that folder and run `.\hotsplice.exe --version`.
3. To run the commands from other folders, add the extracted folder to your user PATH.
4. To remove Hot/Splice, delete the extracted folder and remove it from your user PATH if you added it.

## Linux

1. Run `./payload/hotsplice --version` in the extracted folder. It needs glibc 2.38 or later.
2. To install it for your account, run `sh install.sh`. It adds `hotsplice` and `hotsplice-agent` to `~/.local/bin`. Set `HOT_SPLICE_PREFIX` to use a different folder.
3. To remove a copy installed with the 0.11.0 manual installer, run `~/.local/share/hotsplice/uninstall.sh`.

## Optional agent setup

Run `hotsplice-agent setup` in the media workspace and review the proposed changes. For Claude Desktop, run `hotsplice-agent setup --clients desktop`. Setup requires Python 3.11 or newer with `python3` available on macOS and Linux, or a Python Launcher installed in the usual Windows system or per-user location. Keep Python and Hot/Splice outside the media workspace. For other Windows Python locations, start the companion script with the absolute path to that Python executable. Run `hotsplice-agent uninstall` from that workspace before removing Hot/Splice if you want to remove the managed client configuration. Read the bundled guide, `AGENT-SETUP.md`, for each client. Use a sandboxed agent or an MCP-only client. Approve fixes yourself in a separate terminal.

## Verify and rebuild

Download `SHA256SUMS` from the same release page and keep it beside your download. On macOS run `shasum -a 256 --ignore-missing -c SHA256SUMS`. On Linux run `sha256sum --ignore-missing -c SHA256SUMS`. On Windows compare the line for your file against `Get-FileHash FILE -Algorithm SHA256`. A package you build yourself comes with its own `.sha256` file.

The installed `licenses/source` folder has the exact GPL Hot/Splice source, the pinned FFmpeg and json-c source archives, and the Hot/Splice Git revision. Follow the source README’s build instructions to rebuild the CLI with the bundled FFmpeg source or relink it with your modified compatible FFmpeg build. The dependency build records the library configuration in `licenses`. You may modify the library and reverse engineer the combined work to debug those changes under the applicable LGPL terms. Windows package documentation also identifies the MinGW-w64 and GNU toolchain packages used for its static runtime.
