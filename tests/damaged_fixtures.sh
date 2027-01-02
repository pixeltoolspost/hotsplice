#!/bin/bash
# SPDX-License-Identifier: GPL-3.0-only
# Make small valid movies that tests/damaged_inputs.cpp then damages.
set -euo pipefail
mkdir -p "$1"
cd "$1"
printf '1\n00:00:00,000 --> 00:00:00,200\nCaption\n' > caption.srt
movie() {
  local name=$1 pattern=$2 frames=$3 pixels=$4 profile=$5
  shift 5
  ffmpeg -n -nostdin -v error -f lavfi -i "$pattern=s=64x64:r=24" \
    -f lavfi -i "${audio:-aevalsrc=0.3*sin(2*PI*443*t)|0.2*sin(2*PI*683*t):s=48000}" -i caption.srt \
    -map 0:v -map 1:a -map 2:s -frames:v "$frames" -t "0.25" -c:v prores_ks -profile:v "$profile" -pix_fmt "$pixels" \
    -vf "${picture_filter:-setparams=color_primaries=bt709:color_trc=bt709:colorspace=bt709}" \
    -color_primaries bt709 -color_trc bt709 -colorspace bt709 -c:a pcm_s24le -c:s mov_text \
    -timecode 01:00:00:00 -movie_timescale 24000 -use_editlist 0 "$@" "$name"
}
movie hq-master.mov testsrc2 6 yuv422p10le 3 -movflags +write_colr
movie hq-donor.mov smptehdbars 2 yuv422p10le 3 -movflags +write_colr
movie alpha-master.mov testsrc2 6 yuva444p10le 4 -movflags +write_colr+faststart
movie alpha-donor.mov smptehdbars 2 yuva444p10le 4 -movflags +write_colr
audio=anullsrc=r=48000:cl=5.1 movie surround-master.mov testsrc2 6 yuv422p10le 3 -movflags +write_colr
audio=anullsrc=r=48000:cl=5.1 movie surround-donor.mov smptehdbars 2 yuv422p10le 3 -movflags +write_colr
audio=anullsrc=r=96000:cl=stereo movie lpcm-master.mov testsrc2 6 yuv422p10le 3 -movflags +write_colr
audio=anullsrc=r=96000:cl=stereo movie lpcm-donor.mov smptehdbars 2 yuv422p10le 3 -movflags +write_colr
picture_filter=setfield=tff,setparams=color_primaries=bt709:color_trc=bt709:colorspace=bt709 \
  movie interlaced-master.mov testsrc2 6 yuv422p10le 3 -movflags +write_colr -flags +ildct+ilme -field_order tt
picture_filter=setfield=tff,setparams=color_primaries=bt709:color_trc=bt709:colorspace=bt709 \
  movie interlaced-donor.mov smptehdbars 2 yuv422p10le 3 -movflags +write_colr -flags +ildct+ilme -field_order tt
for wrapper in wav bwf rf64; do
  opts=(-rf64 never)
  case "$wrapper" in
    bwf) opts=(-write_bext 1) ;;
    rf64) opts=(-rf64 always) ;;
  esac
  ffmpeg -n -nostdin -v error -f lavfi -i 'aevalsrc=-0.125|0.25:s=48000' -t 0.002 \
    -c:a pcm_s24le "${opts[@]}" "$wrapper-donor.wav"
done
# DNx seeds cover both families, paired fields, RGB and the extended row index.
# The shaped track-count cases use the same caption track as the ProRes seeds.
dnx_movie() {
  local name=$1 pattern=$2 frames=$3
  shift 3
  ffmpeg -n -nostdin -v error -filter_threads 2 -f lavfi -i "$pattern=s=${raster:-1920x1080}:r=${rate:-24}" -i caption.srt \
    -map 0:v -map 1:s -vf "${dnx_filter:-setsar=1}" -frames:v "$frames" -c:v dnxhd \
    -pix_fmt "${pixels:-yuv422p}" -threads:v 2 -c:s mov_text -movie_timescale "${rate:-24}" \
    -use_editlist 0 -write_tmcd 0 "$@" "$name"
}
dnx_movie dnxhd-master.mov testsrc2 6 -b:v 36M
dnx_movie dnxhd-donor.mov smptehdbars 2 -b:v 36M
dnx_movie dnxhr-master.mov testsrc2 6 -profile:v dnxhr_lb
dnx_movie dnxhr-donor.mov smptehdbars 2 -profile:v dnxhr_lb
raster=3840x2160 dnx_movie dnxhr-uhd-master.mov testsrc2 6 -profile:v dnxhr_lb
raster=3840x2160 dnx_movie dnxhr-uhd-donor.mov smptehdbars 2 -profile:v dnxhr_lb
rate=25 dnx_filter=setsar=1,setfield=tff dnx_movie dnxhd-fields-master.mov testsrc2 6 -b:v 120M -flags +ildct
rate=25 dnx_filter=setsar=1,setfield=tff dnx_movie dnxhd-fields-donor.mov smptehdbars 2 -b:v 120M -flags +ildct
pixels=gbrp10le dnx_movie dnxhr-rgb-master.mov testsrc2 6 -profile:v dnxhr_444
pixels=gbrp10le dnx_movie dnxhr-rgb-donor.mov smptehdbars 2 -profile:v dnxhr_444
raster=720x486 dnx_movie dnxhr-sd-master.mov testsrc2 6 -profile:v dnxhr_lb
raster=720x486 dnx_movie dnxhr-sd-donor.mov smptehdbars 2 -profile:v dnxhr_lb
raster=8192x4320 dnx_movie dnxhr-8k-master.mov testsrc2 6 -profile:v dnxhr_lb
raster=8192x4320 dnx_movie dnxhr-8k-donor.mov smptehdbars 2 -profile:v dnxhr_lb
for role in master donor; do
  pattern=testsrc2 frames=6
  if [[ $role == donor ]]; then pattern=smptehdbars frames=2; fi
  pixels=yuv422p10le dnx_movie "dnxhr-12bit-$role.mov" "$pattern" "$frames" -profile:v dnxhr_hqx
  dnx_movie "dnxhr-resolve-$role.mov" "$pattern" "$frames" -profile:v dnxhr_hq
  pixels=yuv444p10le raster=720x576 dnx_filter=setsar=64/45 \
    dnx_movie "dnxhr-adaptive-$role.mov" "$pattern" "$frames" -profile:v dnxhr_444
  dnx_filter=setsar=1,setparams=color_primaries=bt2020:color_trc=smpte2084:colorspace=bt2020nc \
    dnx_movie "dnxhr-wide-$role.mov" "$pattern" "$frames" -profile:v dnxhr_hq -movflags +write_colr
done
# Generated 12-bit HQX, 8-bit HQ under the 12-bit label Resolve writes, and BT.2020 coding units.
python3 - dnxhr-{12bit,resolve,wide}-{master,donor}.mov <<'PY'
import struct
import sys

for name in sys.argv[1:]:
    with open(name, "rb") as stream:
        data = bytearray(stream.read())
    at = data.index(b"ADHR0001") + 16
    if "wide" in name:
        struct.pack_into(">H", data, at+6, 1)
        color = data.index(b"colrnclc") + 8
        struct.pack_into(">HHH", data, color, 9, 16, 9)
        unit = data.find(bytes.fromhex("000002800301"))
        count = 0
        while unit >= 0:
            data[unit+0x2c] |= 2
            count += 1
            unit = data.find(bytes.fromhex("000002800301"), unit+917504)
        assert count == (2 if "donor" in name else 6)
        with open(name, "wb") as stream:
            stream.write(data)
        continue
    struct.pack_into(">I", data, at, 3)
    if "12bit" in name:
        unit = data.find(bytes.fromhex("000002800301"))
        count = 0
        while unit >= 0:
            assert data[unit+0x21] == 0x58
            data[unit+0x21] = 0x78
            count += 1
            unit = data.find(bytes.fromhex("000002800301"), unit+917504)
        assert count == (2 if "donor" in name else 6)
    else:
        entry = data.index(b"AVdh") - 4
        label = b"Avid DNxHR HQ 12-bit"
        data[entry+50:entry+82] = bytes([len(label)]) + label.ljust(31, b"\0")
    with open(name, "wb") as stream:
        stream.write(data)
PY
# The CineForm seeds exercise all three native layouts in the same mutator.
cineform_movie() {
  local name=$1 pattern=$2 frames=$3 pixels=$4 quality=$5
  ffmpeg -n -nostdin -v error -f lavfi -i "$pattern=s=1280x720:r=24" -i caption.srt \
    -map 0:v -map 1:s -vf setsar=1 -frames:v "$frames" -c:v cfhd -quality "$quality" \
    -pix_fmt "$pixels" -threads:v 2 -c:s mov_text -movie_timescale 24 \
    -use_editlist 0 -write_tmcd 0 "$name"
}
cineform_movie cfyuv-master.mov testsrc2 6 yuv422p10le 0
cineform_movie cfyuv-donor.mov smptehdbars 2 yuv422p10le 0
cineform_movie cfrgb-master.mov testsrc 6 gbrp12le 5
cineform_movie cfrgb-donor.mov smptehdbars 2 gbrp12le 5
cineform_movie cfrgba-master.mov testsrc 6 gbrap12le 12
cineform_movie cfrgba-donor.mov smptehdbars 2 gbrap12le 12
# Closed groups of four with a B picture that others use, so the order, sync and dependency tables all matter.
closed_movie() {
  local name=$1 pattern=$2 frames=$3 groups=keyint=4:min-keyint=4:scenecut=0:open-gop=0:bframes=2
  shift 3
  local coding=(-c:v libx264 -threads 1 -x264-params "$groups")
  [[ $name == h265* ]] && coding=(-c:v libx265 -tag:v hvc1 -x265-params "$groups:pools=1:frame-threads=1:log-level=none")
  ffmpeg -n -nostdin -v error -f lavfi -i "$pattern=s=64x64:r=24" -f lavfi -i 'sine=f=443:r=48000' -map 0:v -map 1:a -shortest \
    -frames:v "$frames" "${coding[@]}" -pix_fmt yuv420p \
    -color_primaries bt709 -color_trc bt709 -colorspace bt709 -movflags +write_colr "$@" "$name"
}
for codec in h264 h265; do
  closed_movie $codec-mov-master.mov testsrc2 12 -c:a pcm_s24le -timecode 01:00:00:00
  closed_movie $codec-mov-donor.mov smptehdbars 4 -c:a pcm_s24le
  closed_movie $codec-mp4-master.mov testsrc2 12 -c:a aac -f mp4
  closed_movie $codec-mp4-donor.mov smptehdbars 4 -c:a aac -f mp4
done
rm caption.srt
