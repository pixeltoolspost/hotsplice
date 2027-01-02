#!/bin/bash
# SPDX-License-Identifier: GPL-3.0-only
# Build the pinned dependency set from the source archives in DISTFILES.
set -euo pipefail
if [[ $# -lt 3 || $# -gt 4 ]]; then
    echo "Usage: $0 macos|linux|windows DISTFILES BUILD_DIRECTORY [shared-test]" >&2
    exit 2
fi
target="$1"
distfiles=$(cd "$2" && pwd)
mkdir -p "$3"
work=$(cd "$3" && pwd)
prefix="$work/prefix"
jobs=${MEDIA_PATCH_BUILD_JOBS:-4}

case "$target" in
macos)
    export MACOSX_DEPLOYMENT_TARGET=${MACOSX_DEPLOYMENT_TARGET:-13.0}
    cross=(); cmake_cross=()
    if [[ -n "${HOT_SPLICE_MAC_ARCH:-}" ]]; then
        case "$HOT_SPLICE_MAC_ARCH" in
        arm64) ffmpeg_arch=aarch64 ;;
        x86_64) ffmpeg_arch=x86_64 ;;
        *) echo "Unsupported macOS architecture: $HOT_SPLICE_MAC_ARCH" >&2; exit 2 ;;
        esac
        cross=(--arch="$ffmpeg_arch" --cc=clang --extra-cflags="-arch $HOT_SPLICE_MAC_ARCH"
               --extra-ldflags="-arch $HOT_SPLICE_MAC_ARCH")
        cmake_cross=(-DCMAKE_OSX_ARCHITECTURES="$HOT_SPLICE_MAC_ARCH")
        if [[ "$HOT_SPLICE_MAC_ARCH" != "$(uname -m)" ]]; then
            cross+=(--enable-cross-compile)
        fi
        if [[ "$HOT_SPLICE_MAC_ARCH" == x86_64 ]] && ! command -v nasm >/dev/null; then
            cross+=(--disable-x86asm)
        fi
    fi
    ;;
linux)
    cross=(); cmake_cross=()
    if [[ "$(uname -m)" == x86_64 ]] && ! command -v nasm >/dev/null; then
        cross=(--disable-x86asm)
    fi
    ;;
windows)
    cross=(--target-os=mingw32 --arch=x86_64 --cross-prefix=x86_64-w64-mingw32- --disable-x86asm)
    cmake_cross=(-DCMAKE_SYSTEM_NAME=Windows -DCMAKE_C_COMPILER=x86_64-w64-mingw32-gcc
                 -DCMAKE_RC_COMPILER=x86_64-w64-mingw32-windres)
    ;;
*) echo "Unknown target: $target" >&2; exit 2 ;;
esac
case "${4:-}" in
"") link=(--enable-static --disable-shared); shared=OFF; link_kind=static ;;
shared-test)
    [[ "$target" == macos ]]
    link=(--disable-static --enable-shared); shared=ON; link_kind='shared-test'
    ;;
*) echo "Unknown dependency variant: $4" >&2; exit 2 ;;
esac
if command -v sha256sum >/dev/null; then
    digest=(sha256sum)
else
    digest=(shasum -a 256)
fi
(cd "$distfiles"; "${digest[@]}" -c - <<'HASHES'
8c3850283eb25fa026482078a04051e0be17347b09ef81a0849bec15a96e002e  ffmpeg-9.0.2.tar.xz
37ad0249902e301bd9052bf712e511fcc6acff4ecaad4b5900aad9ce564e26de  json-c-0.19.tar.gz
HASHES
)
cd "$work"
tar -xf "$distfiles/ffmpeg-9.0.2.tar.xz"
tar -xf "$distfiles/json-c-0.19.tar.gz"

# FFmpeg embeds its configure command in the library. Keep host-specific paths
# out of the distributable static build and stage the install under the build root.
ffmpeg_prefix=$prefix
ffmpeg_install=()
if [[ "$shared" == OFF ]]; then
    ffmpeg_prefix=/usr/local
    ffmpeg_install=(DESTDIR="$work/ffmpeg-install")
fi
configure=(--prefix="$ffmpeg_prefix" --disable-gpl --enable-version3 --disable-nonfree
    --disable-autodetect --disable-network --disable-programs --disable-doc
    --disable-avdevice --disable-avfilter --disable-swresample --disable-swscale
    --disable-everything --enable-protocol=file --enable-demuxer=mov,mxf '--enable-decoder=prores,dnxhd,cfhd,pcm_s24le'
    "${link[@]}")
# Bash 3.2 treats an empty array as unset under nounset.
configure+=("${cross[@]+${cross[@]}}")
if [[ "$shared" == OFF ]]; then
    configure+=(--disable-debug)
fi
printf '%q ' ./configure "${configure[@]}" > "$work/ffmpeg-configure.txt"
printf '\n' >> "$work/ffmpeg-configure.txt"
(cd ffmpeg-9.0.2
 ./configure "${configure[@]}"
 make -j "$jobs"
 make install "${ffmpeg_install[@]+${ffmpeg_install[@]}}"
)
if [[ "$shared" == OFF ]]; then
    mkdir -p "$prefix"
    cp -R "$work/ffmpeg-install$ffmpeg_prefix/." "$prefix/"
fi
if [[ "$target" == windows ]]; then
    cmake -S json-c-0.19 -B json-c-build "${cmake_cross[@]}" \
      -DCMAKE_BUILD_TYPE=Release -DCMAKE_INSTALL_PREFIX="$prefix" -DCMAKE_INSTALL_LIBDIR=lib \
      -DBUILD_SHARED_LIBS="$shared" -DBUILD_TESTING=OFF -DDISABLE_WERROR=ON
else
    cmake -S json-c-0.19 -B json-c-build "${cmake_cross[@]+${cmake_cross[@]}}" \
      -DCMAKE_BUILD_TYPE=Release -DCMAKE_INSTALL_PREFIX="$prefix" -DCMAKE_INSTALL_LIBDIR=lib \
      -DBUILD_SHARED_LIBS="$shared" -DBUILD_TESTING=OFF -DDISABLE_WERROR=ON
fi
cmake --build json-c-build -j "$jobs"
cmake --install json-c-build
mkdir -p "$prefix/share/media-patch"
for option in GPL GPLV3 NONFREE; do
    grep -qx "#define CONFIG_$option 0" ffmpeg-9.0.2/config.h
done
grep -qx '#define CONFIG_LGPLV3 1' ffmpeg-9.0.2/config.h
grep -qx '#define CONFIG_DNXHD_DECODER 1' ffmpeg-9.0.2/config_components.h
grep -qx '#define CONFIG_CFHD_DECODER 1' ffmpeg-9.0.2/config_components.h
grep -qx '#define CONFIG_MXF_DEMUXER 1' ffmpeg-9.0.2/config_components.h
for option in DNXHD_PARSER DNXHD_ENCODER CFHD_ENCODER MOV_MUXER MXF_MUXER; do
    grep -qx "#define CONFIG_$option 0" ffmpeg-9.0.2/config_components.h
done
printf 'FFmpeg 9.0.2 LGPL-3.0-or-later; json-c 0.19 MIT; MOV and MXF with DNx and CineForm decoders; %s\n' "$link_kind" \
    > "$prefix/share/media-patch/deps.txt"
cp ffmpeg-9.0.2/COPYING.LGPLv3 "$prefix/share/media-patch/FFmpeg-COPYING.LGPLv3"
cp ffmpeg-9.0.2/COPYING.GPLv3 "$prefix/share/media-patch/FFmpeg-COPYING.GPLv3"
cp json-c-0.19/COPYING "$prefix/share/media-patch/json-c-COPYING"
cp "$work/ffmpeg-configure.txt" "$prefix/share/media-patch/ffmpeg-configure.txt"
