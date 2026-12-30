#!/bin/bash
# SPDX-License-Identifier: GPL-3.0-only
set -euo pipefail

fail() { echo "$*" >&2; exit 1; }
if [[ $# != 4 ]]; then
    fail "Usage: $0 macos|windows|linux VERSION|preview DISTFILES OUTPUT_DIRECTORY"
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
tar -xzf "$payload/licenses/source/hotsplice-source.tar.gz" -C "$source_dir" --strip-components=1
cd "$source_dir"
printf '%s\n' "$revision" > "$payload/licenses/source/revision.txt"
printf 'Hot/Splice %s (%s)\n' "$version" "$revision" > "$payload/hotsplice-package"
cp LICENSE NOTICE THIRD_PARTY_LICENSES.md "$payload/licenses/"
cp packaging/INSTALL.md "$payload/licenses/README.md"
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

build_cli() {
    local build=$1
    shift
    scripts/build-deps.sh "$target" "$distfiles" "$build/deps"
    cmake -S . -B "$build/cli" -DCMAKE_BUILD_TYPE=Release \
        -DMEDIA_PATCH_DEPS_DIR="$build/deps/prefix" "$@"
    cmake --build "$build/cli" --target patch_cli -j "${MEDIA_PATCH_BUILD_JOBS:-4}"
    cp "$build/deps/prefix/share/media-patch/"* "$payload/licenses/"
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
    lipo "$payload/hotsplice" -verify_arch arm64
    lipo "$payload/hotsplice" -verify_arch x86_64
    install -m755 packaging/macos/*.sh packaging/macos/terminal-path "$payload"
    image="$work/image"
    app="$image/Hot-Splice.app"
    mkdir -p "$app/Contents/MacOS"
    mv "$payload" "$app/Contents/Resources"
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
    ln -s /Applications "$image/Applications"
    cp LICENSE "$image/"
    cp NOTICE "$image/NOTICE.txt"
    awk '/^## (Windows|Linux)$/ { skip=1; next } /^## / { skip=0 } !skip' \
        packaging/INSTALL.md > "$image/README.txt"
    name="Hotsplice-$version-macos-universal"
    if ((mac_sign)); then
        codesign --options runtime --timestamp --sign "$HOT_SPLICE_MAC_APP_IDENTITY" "$app/Contents/Resources/hotsplice"
        for command in "$app/Contents/MacOS/"*.command; do
            codesign --options runtime --timestamp --sign "$HOT_SPLICE_MAC_APP_IDENTITY" "$command"
        done
        codesign --options runtime --timestamp --sign "$HOT_SPLICE_MAC_APP_IDENTITY" "$app"
        codesign --verify --deep --strict "$app"
    else
        name="$name-unsigned"
    fi
    artifact="$name.dmg"
    hdiutil create -srcfolder "$image" -volname "Hot-Splice" -format UDZO -ov "$work/$artifact"
    if ((mac_sign)); then
        codesign --timestamp --sign "$HOT_SPLICE_MAC_APP_IDENTITY" "$work/$artifact"
        codesign --verify --strict "$work/$artifact"
        xcrun notarytool submit "$work/$artifact" --keychain-profile "$HOT_SPLICE_NOTARY_PROFILE" --wait --timeout 20m
        xcrun stapler staple "$work/$artifact"
        xcrun stapler validate "$work/$artifact"
    fi
elif [[ $target == linux ]]; then
    cp packaging/agent "$payload/hotsplice-agent"
    build_cli "$work/linux" -DHOTSPLICE_STATIC_LINUX_CLI=OFF
    cp "$work/linux/cli/hotsplice" "$payload/"
    install -m755 packaging/linux/uninstall.sh "$payload/"
    name="Hotsplice-$version-linux-$architecture"
    mkdir "$work/$name"
    mv "$payload" "$work/$name/payload"
    install -m755 packaging/linux/install.sh "$work/$name/"
    cp packaging/INSTALL.md LICENSE "$work/$name/"
    cp NOTICE "$work/$name/NOTICE.txt"
    mv "$work/$name/INSTALL.md" "$work/$name/README.md"
    artifact="$name.tar.gz"
    tar -czf "$work/$artifact" -C "$work" "$name"
else
    command -v makensis >/dev/null || fail 'Install NSIS on the Windows cross-build host.'
    build_cli "$work/windows" -DCMAKE_SYSTEM_NAME=Windows \
        -DCMAKE_CXX_COMPILER=x86_64-w64-mingw32-g++ -DCMAKE_RC_COMPILER=x86_64-w64-mingw32-windres
    cp "$work/windows/cli/hotsplice.exe" packaging/windows/{Guided.cmd,hotsplice-agent.cmd,path.ps1} "$payload/"
    runtime=x86_64-w64-mingw32-g++
    for archive in libstdc++.a libgcc.a libmingwex.a libwinpthread.a; do
        library=$(realpath "$("$runtime" -print-file-name="$archive")")
        owner=$(dpkg-query -S "$library" | cut -d: -f1)
        [[ -n "$owner" ]] || fail "Missing toolchain notice for $archive."
        cp "/usr/share/doc/$owner/copyright" "$payload/licenses/$owner-copyright"
        dpkg-query -W -f='${binary:Package} ${Version} (source ${source:Package} ${source:Version})\n' "$owner" \
            >> "$payload/licenses/toolchain-packages.txt"
    done
    {
        cat NOTICE
        printf '\n'
        cat LICENSE
    } > "$work/installer-license.txt"
    artifact="Hotsplice-$version-windows-x86_64-unsigned.exe"
    makensis "-DDISPLAY_VERSION=$version" "-DNUMERIC_VERSION=$numeric_version" \
        "-DPAYLOAD=$payload" "-DPACKAGE_FILE=$work/$artifact" \
        "-DLICENSE_FILE=$work/installer-license.txt" packaging/windows/installer.nsi
fi

(
    cd "$work"
    if command -v sha256sum >/dev/null; then
        sha256sum "$artifact" > "$artifact.sha256"
    else
        shasum -a 256 "$artifact" > "$artifact.sha256"
    fi
)
delivery=$(mktemp -d "$out/.artifact-${target}.XXXXXXXX")
cp "$work/$artifact" "$work/$artifact.sha256" "$delivery/"
ln "$delivery/$artifact.sha256" "$out/$artifact.sha256" ||
    fail "Could not place $artifact.sha256 in $out. Check for an existing checksum."
if ! ln "$delivery/$artifact" "$out/$artifact"; then
    rm -- "$out/$artifact.sha256"
    fail "Could not place $artifact in $out. Check for an existing artifact."
fi
printf 'Built %s\n' "$out/$artifact"
