# Install Hot/Splice

These instructions are for the 0.11.0 command packages.

**Want to use it with Claude?** Follow [Set up Hot/Splice with Claude](CLAUDE-SETUP.md) instead. It includes the install, and you can skip the terminal steps on this page.

## The quick way

Paste one line. It downloads Hot/Splice, checks the download, installs it for your account and lets you type `hotsplice`. It doesn't need an administrator password.

**Mac:** press Command-Space, type `terminal` and press Return. Copy this line, paste it into the window and press Return.

```sh
curl -fsSL https://raw.githubusercontent.com/pixeltoolspost/hotsplice/v0.11.0/setup.sh | sh
```

**Windows:** open **Start**, type `powershell` and press Enter. Copy this line, paste it into the window and press Enter.

```powershell
irm https://raw.githubusercontent.com/pixeltoolspost/hotsplice/v0.11.0/setup.ps1 | iex
```

**Linux:** open a terminal and use the Mac line.

**You should see** `Hot/Splice 0.11.0 is ready.` Open a new window, type `hotsplice` and press Return. Next, [make your first fix](FIRST-FIX.md) with practice files.

Your Mac may warn you about pasting into Terminal. Click **Paste Anyway** only if the line starts with `curl -fsSL https://raw.githubusercontent.com/pixeltoolspost/hotsplice/`.

If you have Claude Code or Codex, setup offers to connect it to a new `Hot-Splice` folder in **Movies** on a Mac, or **Videos** on Windows and Linux. Read the list of settings, then type the code it shows, or press Return to skip.

You can read the script before you run it: [Mac and Linux](../setup.sh) or [Windows](../setup.ps1).

## Upgrade to 0.11.0

Use the [0.11.0 command for your computer](#the-quick-way) to download and run the installer. Do not rerun an older installer or run its uninstaller. They may delete personal files saved inside the installation.

Hot/Splice 0.10.2 has no record of the files it installed. If you have that version, or setup says it can't identify the old copy, follow these steps first.

1. Quit Hot/Splice and any AI tools connected to it.
2. Move the entire old app or installation folder to a safe separate location, such as a backup folder in Documents. Leave setup's staging and recovery folders alone. The usual locations are `/Applications/Hot-Splice.app` or `~/Applications/Hot-Splice.app` on Mac, `%LOCALAPPDATA%\Programs\Hotsplice` on Windows and `~/.local/share/hotsplice` on Linux. Use the existing location if you installed it elsewhere. Keep your settings, PATH entries and command links that point to the location where you will reinstall.
3. Run the 0.11.0 command. On Mac, if the old app was in your personal Applications folder, use the same folder by ending the Mac command with `HOTSPLICE_APPS="$HOME/Applications" sh` in place of `sh`. For a Windows ZIP you installed by hand in a custom folder, you can also [download and extract the 0.11.0 ZIP](#windows) into the now-vacant location.
4. Open a new terminal and run `hotsplice --version`. After it reports `Hot/Splice 0.11.0`, go through the saved copy and move your personal files to a folder outside the installation.

## Repair or remove 0.11.0

**Repair:** run the [0.11.0 command](#the-quick-way) again. If setup stops because it finds changed files or a recovery folder, move the copy it names somewhere safe before retrying. If setup reports a recovery location after an operation, check it for personal files and save them outside the installation. If a failed removal leaves Terminal commands missing, run the 0.11.0 command again to repair them.

**Uninstall:** paste this. It removes the setup-managed copy and its Terminal or PowerShell command after checking the installed files. It offers to disconnect the AI tools connected to its Hot-Splice folder. Settings and history may remain, including connections to other folders. Your movies stay where you left them.

Mac or Linux:

```sh
curl -fsSL https://raw.githubusercontent.com/pixeltoolspost/hotsplice/v0.11.0/setup.sh | sh -s -- --remove
```

Windows:

```powershell
& ([scriptblock]::Create((irm https://raw.githubusercontent.com/pixeltoolspost/hotsplice/v0.11.0/setup.ps1))) -Remove
```

If you added Hot/Splice to the Claude app, also remove it on Claude's **Extensions** page.

This covers the `Hot-Splice` folder that setup connects. If you connected an AI tool to other folders, [disconnect those first](AGENT-SETUP.md#uninstall).

## Install it by hand

Use these steps if you'd rather not paste a line, or if you want Hot/Splice in a different folder: [Mac](#mac), [Windows](#windows) or [Linux](#linux).

Hot/Splice is free and open source under the GNU GPL v3, provided as is, without warranty. Use at your own risk. Keep your original master and check every new file in your own editing and QC tools before delivery. [Read the full notice](../NOTICE).

## Download

Get the file for your computer from the [release page](https://github.com/pixeltoolspost/hotsplice/releases). Download `SHA256SUMS` into the same folder. You'll use it to check that the download arrived intact.

| Computer | File | Needs |
| --- | --- | --- |
| Mac | `hotsplice-0.11.0-macos-universal.dmg` | macOS 13 or later |
| Windows | `hotsplice-0.11.0-windows-x64.zip` | 64-bit Windows 10 or later |
| Linux, Intel or AMD | `hotsplice-0.11.0-linux-x86_64.tar.gz` | glibc 2.38 and libstdc++ from GCC 13.2 or later, such as Ubuntu 24.04 |
| Linux, ARM64 | `hotsplice-0.11.0-linux-arm64.tar.gz` | glibc 2.38 and libstdc++ from GCC 13.2 or later, such as Ubuntu 24.04 |

Hot/Splice™ doesn't need FFmpeg or any other program to make a fix. The optional AI tools need Python 3.11 or later.

## Mac

1. Open **Terminal** and check the download.

   ```sh
   cd ~/Downloads && shasum -a 256 --ignore-missing -c SHA256SUMS
   ```

   You should see `hotsplice-0.11.0-macos-universal.dmg: OK`. If it says `FAILED`, delete the file and download it again.

2. Open the DMG and drag **Hot/Splice** to **Applications**. Eject the DMG.
3. Open **Hot/Splice** from Applications. The app is signed and notarized. Click **Open** if macOS asks about a file from the internet. To make a fix, click **Open Guided Repair** and drag in the master and the fix when it asks.
4. To type commands yourself, click **Enable Terminal Commands** in Hot/Splice. This adds `hotsplice` and `hotsplice-agent` to `~/.local/bin`, and adds that folder to your PATH in the settings file for zsh or bash.
5. Open a **new** Terminal window and check that it works.

   ```sh
   hotsplice --version
   ```

   The first line should be `Hot/Splice 0.11.0`. Next, [make your first fix](FIRST-FIX.md) with practice files.

If you use another shell, add `/Applications/Hot-Splice.app/Contents/Resources` to its PATH.

**Upgrade:** follow [Upgrade to 0.11.0](#upgrade-to-0110) to save your old copy and install the new release.

**Uninstall:** if you use the AI tools, [disconnect them first](AGENT-SETUP.md#uninstall). In Hot/Splice, choose **Hot/Splice > Remove Terminal Commands** from the menu bar, then move the app to the Trash.

## Windows

1. Open **PowerShell** and get the checksum of the download.

   ```powershell
   cd ~\Downloads
   Get-FileHash .\hotsplice-0.11.0-windows-x64.zip -Algorithm SHA256
   Select-String windows-x64 .\SHA256SUMS
   ```

   The two long codes should match. Capital letters don't matter. If they differ, delete the file and download it again.

2. Right-click the ZIP and choose **Extract All**. Open the extracted folder until you see `hotsplice.exe`. It can be one folder further in, inside another folder named `hotsplice-0.11.0-windows-x64`. Move the folder that holds `hotsplice.exe` somewhere permanent and name it, such as `C:\Tools\Hotsplice`. Keep all of its files together.
3. Double-click `Guided.cmd` in that folder to make a fix by dragging in files. `hotsplice.exe` is signed, but Windows can still show **Windows protected your PC** for a new download. If the checksum matched, click **More info**, then **Run anyway**.
4. To type `hotsplice` in any folder, add the folder to your PATH:
   - Open **Start**, type **environment variables** and choose **Edit environment variables for your account**.
   - Under **User variables**, select **Path** and click **Edit**.
   - Click **New**, enter the folder that contains `hotsplice.exe`, such as `C:\Tools\Hotsplice`, and click **OK** in both windows.
5. Open a **new** PowerShell window and check that it works.

   ```powershell
   hotsplice --version
   ```

   The first line should be `Hot/Splice 0.11.0`. Without the PATH step, open PowerShell in the Hot/Splice folder and type `.\hotsplice.exe` wherever the guides say `hotsplice`. Next, [make your first fix](FIRST-FIX.md) with practice files.

**Upgrade:** follow [Upgrade to 0.11.0](#upgrade-to-0110) to save your old copy and install the new release.

**Uninstall:** if you use the AI tools, [disconnect them first](AGENT-SETUP.md#uninstall). Delete the folder, then remove its entry from **Path** in the window from step 4.

## Linux

1. Open a terminal and check the download.

   ```sh
   cd ~/Downloads && sha256sum --ignore-missing -c SHA256SUMS
   ```

   You should see `OK` after the file name. If it says `FAILED`, delete the file and download it again.

2. Extract it and open the new folder. On ARM64, replace `linux-x86_64` with `linux-arm64` in both lines.

   ```sh
   tar -xzf hotsplice-0.11.0-linux-x86_64.tar.gz
   cd hotsplice-0.11.0-linux-x86_64
   ```

3. Check that it runs on your system.

   ```sh
   ./payload/hotsplice --version
   ```

   You should see `Hot/Splice 0.11.0`. You can keep using it from this folder, or carry on to install it.

4. Install it for your account. This doesn't need `sudo`.

   ```sh
   sh install.sh
   ```

   The files go in `~/.local/share/hotsplice`, with `hotsplice` and `hotsplice-agent` in `~/.local/bin`. To use a different place, run `HOT_SPLICE_PREFIX=/your/folder sh install.sh`.

5. If the installer says to add the folder to your PATH, run this. Use `~/.zshrc` if your shell is zsh.

   ```sh
   echo 'export PATH="$HOME/.local/bin:$PATH"' >> ~/.bashrc
   ```

6. Open a **new** terminal and check that it works.

   ```sh
   hotsplice --version
   ```

   Next, [make your first fix](FIRST-FIX.md) with practice files.

**Upgrade:** follow [Upgrade to 0.11.0](#upgrade-to-0110) to save your old copy and install the new release.

**Uninstall:** if you use the AI tools, [disconnect them first](AGENT-SETUP.md#uninstall). For a copy installed with the 0.11.0 manual installer, run this. Do not run an older uninstaller.

```sh
~/.local/share/hotsplice/uninstall.sh
```

## If something goes wrong

| What you see | What to do |
| --- | --- |
| `command not found: hotsplice`, or Windows says `hotsplice` isn't recognized | Open a new terminal window. If that doesn't help, repeat the PATH step for your system. On Windows, check that the folder in Path has `hotsplice.exe` directly inside it. |
| The checksum says `FAILED` or doesn't match | Delete the file and download it again. Don't open it. |
| `no file was verified` | The download and `SHA256SUMS` aren't in the same folder, or the file was renamed. Move them together and use the original name. |
| **Setup stopped. The download is damaged** or **The download didn't finish** | Nothing was installed. Check your connection and paste the line again. |
| **Setup stopped. Hot/Splice is in use** | Quit Hot/Splice and any AI tool connected to it, then paste the line again. |
| Mac: **Possible malware, Paste blocked** | Click **Paste Anyway** only if the line starts with `curl -fsSL https://raw.githubusercontent.com/pixeltoolspost/hotsplice/`. |
| Mac: **Drag Hot/Splice into Applications, open that copy, and try again** | You opened the app from the DMG. Drag it to Applications and open it from there. |
| Mac or Linux: **Move the existing …** | A different program or an older copy already uses that name. Move the file it names, then try again. |
| Linux: `version 'GLIBC_2.38'` or `'GLIBCXX_3.4.32' not found` | Your system is older than the build supports. Use a newer release, such as Ubuntu 24.04, or [build from source](#build-from-source). |
| Linux: **Hot/Splice already exists** | Follow [Upgrade to 0.11.0](#upgrade-to-0110) before trying again. |
| Windows: `Guided.cmd` closes or can't find `hotsplice.exe` | Extract the whole ZIP first. Running it from inside the ZIP doesn't work. |

For errors about a movie, see [Troubleshooting](TROUBLESHOOTING.md).

## What's in the download

Each package has the `hotsplice` command, the AI tools and their `hotsplice-agent` command, and a `licenses` folder. That folder holds the notices, the agent setup guide and the complete source. The man page and shell completions come with a [source build](#build-from-source).

## Build from source

You build it once, then run it from a terminal. Start with [macOS](#macos), [Linux](#linux-build) or [Windows](#windows-x64).

### macOS

1. Press **Command–Space**, type **Terminal**, and press **Return**. Check the [Mac tools](#mac-tools), then [get the source and downloads](#get-the-source-and-downloads).
2. Set the oldest macOS version this build targets.

   ```sh
   export MACOSX_DEPLOYMENT_TARGET=13.0
   ```

3. Build the libraries Hot/Splice uses.

   ```sh
   bash scripts/build-deps.sh macos out/distfiles out/deps-macos
   ```

4. Set up the build.

   ```sh
   cmake -S . -B out/build-macos -DCMAKE_BUILD_TYPE=Release -DMEDIA_PATCH_DEPS_DIR="$PWD/out/deps-macos/prefix"
   ```

5. Build Hot/Splice.

   ```sh
   cmake --build out/build-macos -j 4
   ```

6. Put the result in the install folder inside your source checkout.

   ```sh
   cmake --install out/build-macos --prefix "$PWD/out/install-macos"
   ```

7. Let this terminal find the command.

   ```sh
   export PATH="$PWD/out/install-macos/bin:$PATH"
   ```

8. Check the install.

   ```sh
   hotsplice --help
   ```

   You should see the Hot/Splice name and a usage list. Try the [quick start](QUICK-START.md) next.

### Linux build

1. Open **Terminal** from your apps menu. Check the [Linux tools](#linux-tools), then [get the source and downloads](#get-the-source-and-downloads).
2. Build the libraries Hot/Splice uses.

   ```sh
   bash scripts/build-deps.sh linux out/distfiles out/deps-linux
   ```

3. Set up the build.

   ```sh
   cmake -S . -B out/build-linux -DCMAKE_BUILD_TYPE=Release -DMEDIA_PATCH_DEPS_DIR="$PWD/out/deps-linux/prefix"
   ```

4. Build Hot/Splice.

   ```sh
   cmake --build out/build-linux -j 4
   ```

5. Put the result in the install folder inside your source checkout.

   ```sh
   cmake --install out/build-linux --prefix "$PWD/out/install-linux"
   ```

6. Let this terminal find the command.

   ```sh
   export PATH="$PWD/out/install-linux/bin:$PATH"
   ```

7. Check the install.

   ```sh
   hotsplice --help
   ```

   You should see the Hot/Splice name and a usage list. Try the [quick start](QUICK-START.md) next.

### Windows x64

The Windows executable is built on a Mac, then copied to a Windows 10 or later x64 computer.

1. On the Mac, press **Command–Space**, type **Terminal**, and press **Return**. Check the [Windows build tools](#windows-build-on-a-mac), then [get the source and downloads](#get-the-source-and-downloads) on the Mac.
2. Build the libraries for Windows.

   ```sh
   bash scripts/build-deps.sh windows out/distfiles out/deps-windows
   ```

3. Set up the Windows build.

   ```sh
   cmake -S . -B out/build-windows -DCMAKE_BUILD_TYPE=Release \
     -DCMAKE_SYSTEM_NAME=Windows -DCMAKE_CXX_COMPILER=x86_64-w64-mingw32-g++ \
     -DMEDIA_PATCH_DEPS_DIR="$PWD/out/deps-windows/prefix"
   ```

4. Build Hot/Splice.

   ```sh
   cmake --build out/build-windows -j 4
   ```

5. Collect the build in the install folder.

   ```sh
   cmake --install out/build-windows --prefix "$PWD/out/install-windows"
   ```

6. Copy `out/install-windows/bin/hotsplice.exe` to a folder on the PC. Open that folder in File Explorer, type **powershell** in the address bar, and press **Enter**.
7. Check the install on the PC.

   ```powershell
   .\hotsplice.exe --help
   ```

   You should see the Hot/Splice name and a usage list. In the [quick start](QUICK-START.md), type `.\hotsplice.exe` wherever it says `hotsplice`. Keep the executable in your working folder or put it on your PATH.

### Get the source and downloads

1. In your terminal, go to the folder where you want to keep the source. On a Mac, type `cd` followed by a space, drag that folder from Finder into Terminal, and press **Return**. On Linux, open the folder in your file manager and look for **Open in Terminal**. Choose a path without spaces.

   ```sh
   git clone https://github.com/pixeltoolspost/hotsplice.git
   ```

2. Open the new source folder. Run the rest of the build commands from here.

   ```sh
   cd hotsplice
   ```

3. Make a folder for the two downloads.

   ```sh
   mkdir -p out/distfiles
   ```

4. Download FFmpeg.

   ```sh
   curl -fL https://ffmpeg.org/releases/ffmpeg-9.0.2.tar.xz -o out/distfiles/ffmpeg-9.0.2.tar.xz
   ```

5. Download json-c. The library build step checks both downloads before using them.

   ```sh
   curl -fL https://s3.amazonaws.com/json-c_releases/releases/json-c-0.19.tar.gz -o out/distfiles/json-c-0.19.tar.gz
   ```

Return to your platform’s build steps. If a command fails, fix that step before moving on.

### Tools you need

On the build computer, you need Git, Bash, Make, CMake 3.20 or later, C and C++20 compilers, `curl` and `tar` with xz support. Once built, Hot/Splice includes the FFmpeg and json-c code it needs. A separate FFmpeg command is only needed to make the practice clips or to run external checks.

#### Mac tools

Install Apple’s command-line tools if they’re missing. Finish the installer that opens.

```sh
xcode-select --install
```

If you use Homebrew and need CMake, install it with this command. An Intel Mac build also needs NASM.

```sh
brew install cmake
```

#### Linux tools

On Debian or Ubuntu, this is the starting package list. Your compiler needs to support static linking against the C and C++ libraries.

```sh
sudo apt install build-essential cmake curl git xz-utils
```

#### Windows build on a Mac

With Homebrew, install CMake and the tools that build Windows executables. These put the `x86_64-w64-mingw32-` compiler tools on your PATH.

```sh
brew install cmake mingw-w64
```

### Use it in another terminal

On Mac or Linux, the PATH step lasts for that terminal window. In a new one, open the source folder and repeat the PATH step, or run the executable from its `out/install-*/bin` folder. The install folder also holds the [C SDK](LIBRARY.md), license notices, help for `man` and shell completions.

## Tested platforms

| System | Tested on |
| --- | --- |
| Mac | Apple silicon, macOS 26.7.1. The build targets macOS 13 or later. Older versions and Intel Macs are untested. |
| Windows x64 | Windows build 26300 |
| Linux x86-64 | Ubuntu 24.04 under WSL2 |
| Linux ARM64 | Ubuntu 24.04 in a virtual machine. Package launch, isolated install and removal only. |
