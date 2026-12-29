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
rm caption.srt
