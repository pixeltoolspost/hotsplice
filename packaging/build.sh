#!/bin/bash
# SPDX-License-Identifier: GPL-3.0-only
set -euo pipefail

fail() { echo "$*" >&2; exit 1; }
command_only=0
if [[ ${1:-} == --command-only ]]; then
    command_only=1
    shift
fi
if [[ $# != 4 ]]; then
    fail "Usage: $0 [--command-only] macos|windows|linux VERSION|preview DISTFILES OUTPUT_DIRECTORY"
fi
target=$1
version=$2
distfiles=$(cd -- "$3" && pwd -P)
mkdir -p "$4"
out=$(cd -- "$4" && pwd -P)
root=$(cd -- "$(dirname -- "$0")/.." && pwd -P)
if [[ "$version" == preview ]]; then
    numeric_version=0.0.0
elif [[ "$version" =~ ^(0|[1-9][0-9]{0,3})\.(0|[1-9][0-9]{0,3})\.(0|[1-9][0-9]{0,3})$ && "$version" != 0.0.0 ]]; then
    numeric_version=$version
else
    fail 'Pass a major.minor.patch version, or preview.'
fi
architecture=$(uname -m)
case "$target:$(uname -s):$architecture" in
    macos:Darwin:*|windows:Linux:x86_64|linux:Linux:x86_64|linux:Linux:aarch64) ;;
    *) fail 'Use macOS for macOS packages, x86-64 Linux for Windows packages, and x86-64 or ARM64 Linux for Linux packages.' ;;
esac
[[ -z $(git -C "$root" status --porcelain --untracked-files=normal) ]] ||
    fail 'Commit the build inputs before packaging so the bundled source matches the binaries.'

# The desktop window, built by gui/scripts/window.mjs. Its folder says which commit and version it is.
window=${HOT_SPLICE_WINDOW:-}
package_version=$version
if ((command_only)); then
    [[ -z "$window" ]] || fail 'Unset HOT_SPLICE_WINDOW for command-only packages.'
elif [[ "$target" == linux ]]; then
    [[ -z "$window" ]] || fail 'There is no window for Linux.'
elif [[ -n "$window" ]]; then
    window=$(cd -- "$window" && pwd -P)
    read -r window_kind window_version window_revision < "$window/window.txt"
    [[ "$window_revision" == "$(git -C "$root" rev-parse HEAD)" ]] || fail 'Build the window again from this commit.'
    if [[ "$window_kind" == release ]]; then
        [[ "$window_version" == "$version" ]] || fail "The window is $window_version, not $version."
    else
        [[ "$version" == preview ]] || fail 'A test window only goes into a preview package.'
        numeric_version=$window_version
        package_version="preview-$window_version"
    fi
elif [[ "$version" != preview ]]; then
    fail 'Build the window first, then set HOT_SPLICE_WINDOW to its folder. See packaging/README.md.'
fi

mac_sign=0
if [[ "$target" == macos && -n ${HOT_SPLICE_MAC_APP_IDENTITY:-}${HOT_SPLICE_NOTARY_PROFILE:-} ]]; then
    [[ "${HOT_SPLICE_MAC_APP_IDENTITY:-}" == 'Developer ID Application: '* &&
       -n ${HOT_SPLICE_NOTARY_PROFILE:-} ]] ||
        fail 'Supply the existing Developer ID Application identity and notary profile together.'
    mac_sign=1
fi

work=$(mktemp -d "${TMPDIR:-/tmp}/hotsplice-build-${target}.XXXXXXXX")
delivery=
trap 'rm -rf -- "$work"; if [[ -n "$delivery" ]]; then rm -rf -- "$delivery"; fi' EXIT
trap 'exit 1' HUP INT TERM
source_dir="$work/source"
payload="$work/payload"
mkdir -p "$source_dir" "$payload/licenses/source"
revision=$(git -C "$root" rev-parse HEAD)
git -C "$root" archive --prefix=hotsplice/ "$revision" | gzip -n > "$payload/licenses/source/hotsplice-source.tar.gz"
# .gitattributes leaves the window out. It isn't open source.
"$root/packaging/check-public.sh" --archive "$payload/licenses/source/hotsplice-source.tar.gz"
tar -xzf "$payload/licenses/source/hotsplice-source.tar.gz" -C "$source_dir" --strip-components=1
cd "$source_dir"
printf '%s\n' "$revision" > "$payload/licenses/source/revision.txt"
printf 'Hot/Splice %s (%s)\n' "$version" "$revision" > "$payload/hotsplice-package"
cp LICENSE NOTICE THIRD_PARTY_LICENSES.md "$payload/licenses/"
install_guide=packaging/INSTALL.md
if [[ -n "$window" ]]; then
    install_guide="$root/gui/PACKAGE-INSTALL.md"
fi
cp "$install_guide" "$payload/licenses/README.md"
cp third_party/libebur128/COPYING "$payload/licenses/libebur128-COPYING"
cp third_party/libebur128/QUEUE-LICENSE "$payload/licenses/libebur128-QUEUE-LICENSE"
cp "$distfiles"/ffmpeg-9.0.2.tar.xz "$distfiles"/json-c-0.19.tar.gz "$payload/licenses/source/"
distfiles="$payload/licenses/source"
if [[ -f agent/hotsplice_agent.py ]]; then
    mkdir "$payload/agent"
    cp agent/*.py agent/desktop_launch.sh "$payload/agent/"
    cp -R agent/formats agent/skills "$payload/agent/"
    cp docs/AGENT-SETUP.md docs/MANAGED-APPROVAL.md "$payload/licenses/"
    mkdir "$payload/licenses/art"
    cp docs/art/claude-approve-fix.png "$payload/licenses/art/"
    cp LICENSE "$payload/LICENSE"
fi
python3 packaging/check-doc-links.py "$payload"
if [[ -n "$window" ]]; then
    cp "$window/WINDOW-LICENSES.txt" "$payload/licenses/"
    cp -R "$window/rust-library" "$payload/licenses/"
    cp "$window/TERMS.txt" "$payload/licenses/APP-TERMS.txt"
fi

build_cli() {
    local build=$1
    shift
    scripts/build-deps.sh "$target" "$distfiles" "$build/deps"
    cmake -S . -B "$build/cli" -DCMAKE_BUILD_TYPE=Release \
        -DMEDIA_PATCH_DEPS_DIR="$build/deps/prefix" "$@"
    cmake --build "$build/cli" --target patch_cli -j "${MEDIA_PATCH_BUILD_JOBS:-4}"
    cp "$build/deps/prefix/share/media-patch/"* "$payload/licenses/"
}

check_binary_paths() {
    python3 - "$1" "$work" "$root" <<'PYTHON'
from pathlib import Path
import re
import sys

binary = Path(sys.argv[1])
data = binary.read_bytes()
for path in sys.argv[2:]:
    if path.encode() in data:
        sys.exit(f"{binary.name} contains a local build directory.")
if re.search(rb'(?:/tmp/hotsplice-build-|/(?:private/)?var/folders/|/Users/[^/]+/|/home/[^/]+/|[A-Za-z]:[\\/]Users[\\/])', data):
    sys.exit(f"{binary.name} contains an absolute local path.")
PYTHON
}

if [[ $target == macos ]]; then
    cp packaging/agent "$payload/hotsplice-agent"
    export MACOSX_DEPLOYMENT_TARGET=13.0
    for arch in arm64 x86_64; do
        # The Mach-O debug map otherwise records absolute paths to dependency object files.
        HOT_SPLICE_MAC_ARCH=$arch build_cli "$work/$arch" \
            -DCMAKE_OSX_ARCHITECTURES="$arch" -DCMAKE_OSX_DEPLOYMENT_TARGET="$MACOSX_DEPLOYMENT_TARGET" \
            -DCMAKE_EXE_LINKER_FLAGS=-Wl,-S
        mv "$payload/licenses/ffmpeg-configure.txt" "$payload/licenses/ffmpeg-configure-$arch.txt"
    done
    lipo -create "$work/arm64/cli/hotsplice" "$work/x86_64/cli/hotsplice" -output "$payload/hotsplice"
    check_binary_paths "$payload/hotsplice"
    lipo "$payload/hotsplice" -verify_arch arm64
    lipo "$payload/hotsplice" -verify_arch x86_64
    install -m755 packaging/macos/terminal-path "$payload"
    [[ -n "$window" ]] || install -m755 packaging/macos/*.sh "$payload"
    image="$work/image"
    app="$image/Hot-Splice.app"
    mkdir -p "$app/Contents/MacOS"
    mv "$payload" "$app/Contents/Resources"
    if [[ -n "$window" ]]; then
        # Settings adds and removes the Terminal commands, so the scripts that open Terminal aren't needed.
        cp "$window/Hot-Splice.app/Contents/Info.plist" "$app/Contents/"
        cp "$window/Hot-Splice.app/Contents/MacOS/Hot-Splice" "$app/Contents/MacOS/"
        cp "$window/Hot-Splice.app/Contents/Resources/icon.icns" "$app/Contents/Resources/"
    else
        xcrun clang -arch arm64 -arch x86_64 -mmacosx-version-min="$MACOSX_DEPLOYMENT_TARGET" \
            -Wall -Wextra -Wpedantic -Os -fobjc-arc -framework AppKit \
            packaging/macos/launcher.m -o "$app/Contents/MacOS/Hotsplice"
        for command in packaging/macos/*.sh; do
            command_name=$(basename "$command" .sh)
            xcrun clang -arch arm64 -arch x86_64 -mmacosx-version-min="$MACOSX_DEPLOYMENT_TARGET" \
                -Wall -Wextra -Wpedantic -Os "-DHOT_SPLICE_TERMINAL_COMMAND=\"$command_name\"" \
                packaging/macos/terminal-command.c -o "$app/Contents/MacOS/$command_name.command"
        done
        cat > "$app/Contents/Info.plist" <<PLIST
<?xml version="1.0" encoding="UTF-8"?>
<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">
<plist version="1.0"><dict>
<key>CFBundleIdentifier</key><string>com.pixeltoolspost.hotsplice</string>
<key>CFBundleName</key><string>Hot/Splice</string>
<key>CFBundleDisplayName</key><string>Hot/Splice</string>
<key>CFBundleExecutable</key><string>Hotsplice</string>
<key>CFBundlePackageType</key><string>APPL</string>
<key>CFBundleVersion</key><string>$numeric_version</string>
<key>CFBundleShortVersionString</key><string>$numeric_version</string>
<key>LSMinimumSystemVersion</key><string>13.0</string>
</dict></plist>
PLIST
    fi
    for executable in "$app/Contents/MacOS/"*; do
        if ((command_only)); then check_binary_paths "$executable"; fi
    done
    ln -s /Applications "$image/Applications"
    cp LICENSE "$image/"
    cp NOTICE "$image/NOTICE.txt"
    [[ -z "$window" ]] || cp "$window/TERMS.txt" "$image/APP-TERMS.txt"
    awk '/^## (Windows|Linux)$/ { skip=1; next } /^## / { skip=0 } !skip' \
        "$install_guide" > "$image/README.txt"
    name="Hotsplice-$package_version-macos-universal"
    if ((command_only)); then name="hotsplice-$version-macos-universal"; fi
    if ((mac_sign)); then
        codesign --options runtime --timestamp --sign "$HOT_SPLICE_MAC_APP_IDENTITY" "$app/Contents/Resources/hotsplice"
        for command in "$app/Contents/MacOS/"*.command; do
            [[ -e "$command" ]] || continue
            codesign --options runtime --timestamp --sign "$HOT_SPLICE_MAC_APP_IDENTITY" "$command"
        done
        codesign --options runtime --timestamp --sign "$HOT_SPLICE_MAC_APP_IDENTITY" "$app"
        codesign --verify --deep --strict "$app"
    else
        name="$name-unsigned"
    fi
    artifacts=("$name.dmg")
    hdiutil create -srcfolder "$image" -volname "Hot-Splice" -format UDZO -ov "$work/$name.dmg"
    if ((mac_sign)); then
        codesign --timestamp --sign "$HOT_SPLICE_MAC_APP_IDENTITY" "$work/$name.dmg"
        codesign --verify --strict "$work/$name.dmg"
        xcrun notarytool submit "$work/$name.dmg" --keychain-profile "$HOT_SPLICE_NOTARY_PROFILE" --wait --timeout 20m
        xcrun stapler staple "$work/$name.dmg"
        xcrun stapler validate "$work/$name.dmg"
    fi
    if [[ -n "$window" ]]; then
        # What the window downloads to update itself. Notarizing the disk image covered the app inside it.
        if ((mac_sign)); then xcrun stapler staple "$app"; fi
        COPYFILE_DISABLE=1 tar -czf "$work/$name.app.tar.gz" -C "$image" Hot-Splice.app
        artifacts+=("$name.app.tar.gz")
    fi
elif [[ $target == linux ]]; then
    cp packaging/agent "$payload/hotsplice-agent"
    build_cli "$work/linux" -DHOTSPLICE_STATIC_LINUX_CLI=OFF
    strip --strip-debug "$work/linux/cli/hotsplice"
    check_binary_paths "$work/linux/cli/hotsplice"
    cp "$work/linux/cli/hotsplice" "$payload/"
    install -m755 packaging/linux/uninstall.sh "$payload/"
    name="Hotsplice-$version-linux-$architecture"
    if ((command_only)); then
        release_arch=$architecture
        if [[ "$architecture" == aarch64 ]]; then release_arch=arm64; fi
        name="hotsplice-$version-linux-$release_arch"
        if command -v dpkg-query >/dev/null; then
            for package in libc6 libstdc++6 libgcc-s1; do
                cp -L "/usr/share/doc/$package/copyright" "$payload/licenses/$package-copyright"
                dpkg-query -W -f='${binary:Package} ${Version} (source ${source:Package} ${source:Version})\n' "$package" \
                    >> "$payload/licenses/runtime-packages.txt"
            done
        fi
    fi
    mkdir "$work/$name"
    mv "$payload" "$work/$name/payload"
    install -m755 packaging/linux/install.sh "$work/$name/"
    cp packaging/INSTALL.md LICENSE "$work/$name/"
    cp NOTICE "$work/$name/NOTICE.txt"
    mv "$work/$name/INSTALL.md" "$work/$name/README.md"
    artifacts=("$name.tar.gz")
    tar -czf "$work/$name.tar.gz" -C "$work" "$name"
else
    if ((command_only)); then
        command -v zip >/dev/null || fail 'Install zip on the Windows cross-build host.'
    else
        command -v makensis >/dev/null || fail 'Install NSIS on the Windows cross-build host.'
    fi
    build_cli "$work/windows" -DCMAKE_SYSTEM_NAME=Windows \
        -DCMAKE_CXX_COMPILER=x86_64-w64-mingw32-g++ -DCMAKE_RC_COMPILER=x86_64-w64-mingw32-windres
    x86_64-w64-mingw32-strip --strip-debug "$work/windows/cli/hotsplice.exe"
    check_binary_paths "$work/windows/cli/hotsplice.exe"
    cp "$work/windows/cli/hotsplice.exe" packaging/windows/{Guided.cmd,hotsplice-agent.cmd} "$payload/"
    if ((!command_only)); then cp packaging/windows/path.ps1 "$payload/"; fi
    runtime=x86_64-w64-mingw32-g++
    for archive in libstdc++.a libgcc.a libmingwex.a libwinpthread.a; do
        library=$(realpath "$("$runtime" -print-file-name="$archive")")
        owner=$(dpkg-query -S "$library" | cut -d: -f1)
        [[ -n "$owner" ]] || fail "Missing toolchain notice for $archive."
        cp "/usr/share/doc/$owner/copyright" "$payload/licenses/$owner-copyright"
        dpkg-query -W -f='${binary:Package} ${Version} (source ${source:Package} ${source:Version})\n' "$owner" \
            >> "$payload/licenses/toolchain-packages.txt"
    done
    if ((command_only)); then
        command_folder="hotsplice-$version-windows-x64"
        name="$command_folder-unsigned"
        mv "$payload" "$work/$command_folder"
        cp "$install_guide" "$work/$command_folder/README.md"
        artifacts=("$name.zip")
        (cd "$work" && zip -qr "$name.zip" "$command_folder")
    else
        setup="$work/setup"
        mkdir "$setup"
        {
            if [[ -n "$window" ]]; then
                cat "$window/TERMS.txt"
                printf '\n%s\n\n' 'THE HOTSPLICE COMMAND: NOTICE AND LICENSE'
            fi
            cat NOTICE
            printf '\n'
            cat LICENSE
        } > "$setup/license.txt"
        printf '%s %s\n' "$version" "$numeric_version" > "$setup/version.txt"
        if [[ -n "$window" ]]; then
            cp "$window/Hot-Splice.exe" packaging/windows/webview.ps1 "$payload/"
            cp "$window/identifier.txt" "$window/command.txt" "$window/icon.ico" "$setup/"
        fi
        mv "$payload" "$setup/payload"
        name="Hotsplice-$package_version-windows-x86_64-unsigned"
        packaging/windows/setup.sh "$setup" "$work/$name.exe"
        artifacts=("$name.exe")
        if [[ -n "$window" ]]; then
            # The same files before packing, so the programs can be signed first. See packaging/README.md.
            tar -czf "$work/$name.setup.tar.gz" -C "$work" setup
            artifacts+=("$name.setup.tar.gz")
        fi
    fi
fi

delivery=$(mktemp -d "$out/.artifact-${target}.XXXXXXXX")
for artifact in "${artifacts[@]}"; do
    (
        cd "$work"
        if command -v sha256sum >/dev/null; then
            sha256sum "$artifact" > "$artifact.sha256"
        else
            shasum -a 256 "$artifact" > "$artifact.sha256"
        fi
    )
    cp "$work/$artifact" "$work/$artifact.sha256" "$delivery/"
    ln "$delivery/$artifact.sha256" "$out/$artifact.sha256" ||
        fail "Could not place $artifact.sha256 in $out. Check for an existing checksum."
    if ! ln "$delivery/$artifact" "$out/$artifact"; then
        rm -- "$out/$artifact.sha256"
        fail "Could not place $artifact in $out. Check for an existing artifact."
    fi
    printf 'Built %s\n' "$out/$artifact"
done
