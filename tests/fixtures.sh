#!/bin/bash
# SPDX-License-Identifier: GPL-3.0-only
set -euo pipefail
mkdir -p "$1"
cd "$1"
common=(-c:v prores_ks -profile:v 3 -pix_fmt yuv422p10le -color_primaries bt709
        -color_trc bt709 -colorspace bt709 -movflags +write_colr -c:a pcm_s24le
        -movie_timescale 24000 -use_editlist 0)
master_filter='null'
donor_filter='noise=alls=3:allf=t:all_seed=35'
if [[ "${2:-}" == --explicit-color ]]; then
  color='setparams=color_primaries=bt709:color_trc=bt709:colorspace=bt709'
  master_filter="$color"
  donor_filter+=",$color"
fi
ffmpeg -n -nostdin -v error -f lavfi -i 'testsrc2=s=1920x1080:r=24:d=10' \
  -f lavfi -i 'aevalsrc=0.3*sin(2*PI*443*t)|0.2*sin(2*PI*683*t):s=48000:d=10' \
  -vf "$master_filter" "${common[@]}" -timecode 01:00:00:00 master.mov
ffmpeg -n -nostdin -v error -f lavfi -i 'smptehdbars=s=1920x1080:r=24:d=1' \
  -f lavfi -i 'aevalsrc=0.1*sin(2*PI*911*t)|0.2*sin(2*PI*123*t):s=48000:d=1' \
  -vf "$donor_filter" "${common[@]}" -timecode 02:00:00:00 donor.mov
if [[ "${2:-}" == --long ]]; then
  ffmpeg -n -nostdin -v error -stream_loop 59 -i master.mov -map 0:v -map 0:a -c copy \
    -movflags +write_colr -timecode 01:00:00:00 -movie_timescale 24000 -use_editlist 0 long.mov
fi
