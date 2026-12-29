# Install Hot/Splice

## Download a ready-made build

Get the file for your computer from the [release page](https://github.com/pixeltoolspost/hotsplice/releases/tag/v0.10.0).

| System | What to do |
| --- | --- |
| Mac, macOS 13 or later | Open the DMG, drag **Hot/Splice** to **Applications**, then open it. |
| Windows, 64-bit | Extract the whole ZIP, then double-click `Guided.cmd`. |
| Linux, Intel, AMD or ARM64 | Extract the archive and run `./payload/hotsplice` in that folder. It needs glibc 2.38 or newer, such as Ubuntu 24.04. |

To update, replace the old copy with the new one. If you use the AI tools, run [setup](AGENT-SETUP.md#first-approved-fix) again after updating. On Windows, [do this if you have 0.9.0](../SECURITY.md#fixed-in-0100).

The rest of this guide builds Hot/Splice from source. You build it once, then run it from a terminal. Start with [macOS](#macos), [Linux](#linux) or [Windows](#windows-x64).

Hot/Splice is free and open source under the GNU GPL v3, provided as is, without warranty. Use at your own risk. Keep your original master and check every new file in your own editing and QC tools before delivery. [Read the full notice](../NOTICE).

## macOS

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

## Linux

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

## Windows x64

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

## Get the source and downloads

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

## Tools you need

On the build computer, you need Git, Bash, Make, CMake 3.20 or later, C and C++20 compilers, `curl` and `tar` with xz support. Once built, Hot/Splice includes the FFmpeg and json-c code it needs. A separate FFmpeg command is only needed to make the practice clips or to run external checks.

### Mac tools

Install Apple’s command-line tools if they’re missing. Finish the installer that opens.

```sh
xcode-select --install
```

If you use Homebrew and need CMake, install it with this command. An Intel Mac build also needs NASM.

```sh
brew install cmake
```

### Linux tools

On Debian or Ubuntu, this is the starting package list. Your compiler needs to support static linking against the C and C++ libraries.

```sh
sudo apt install build-essential cmake curl git xz-utils
```

### Windows build on a Mac

With Homebrew, install CMake and the tools that build Windows executables. These put the `x86_64-w64-mingw32-` compiler tools on your PATH.

```sh
brew install cmake mingw-w64
```

## Use it in another terminal

On Mac or Linux, the PATH step lasts for that terminal window. In a new one, open the source folder and repeat the PATH step, or run the executable from its `out/install-*/bin` folder. The install folder also holds the [C SDK](LIBRARY.md), license notices, help for `man` and shell completions.

## Tested platforms

| System | Tested on |
| --- | --- |
| Mac | Apple silicon, macOS 26.7.1. The build targets macOS 13 or later. Older versions and Intel Macs are untested. |
| Windows x64 | Windows build 26300 |
| Linux x86-64 | Ubuntu 24.04 under WSL2 |
| Linux ARM64 | Debian 13 in a virtual machine |
