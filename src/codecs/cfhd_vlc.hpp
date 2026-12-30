// SPDX-License-Identifier: LGPL-2.1-or-later
// Copyright (c) 2015 Kieran Kunhya
// Table 18 from FFmpeg 9.0.2 libavcodec/cfhddata.c, reduced to
// run lengths, code lengths and the presence of a coefficient sign bit.
// Modified by PixelTools on 2026-12-29.
#pragma once

#include <cstdint>

namespace patch::cfhd {
struct RunCode {
    uint16_t run;
    uint8_t bits;
    bool signed_coefficient;
};

inline constexpr RunCode run_codes[]{
    {  1,  1, false}, {  1,  2, true }, {  1,  6, true }, {  1, 10, true },
    {  1, 12, true }, {  1, 15, true }, {  1, 17, true }, {  1, 19, true },
    {  1, 20, true }, {  1, 21, true }, {  1, 24, true }, {  1, 25, true },
    {  1, 25, true }, {  1, 23, true }, {  1, 25, true }, {  1, 25, true },
    {  1, 25, true }, {  1, 25, true }, {  1, 25, true }, {  1, 25, true },
    {  1, 25, true }, {  1, 25, true }, {  1, 25, true }, {  1, 25, true },
    {  1, 25, true }, {  1, 25, true }, {  1, 25, true }, {  1, 25, true },
    {  1, 25, true }, {  1, 25, true }, {  1, 25, true }, {  1, 25, true },
    {  1, 25, true }, {  1, 25, true }, {  1, 25, true }, {  1, 25, true },
    {  1, 25, true }, {  1, 25, true }, {  1, 25, true }, {  1, 25, true },
    {  1, 25, true }, {  1, 25, true }, {  1, 25, true }, {  1, 25, true },
    {  1, 25, true }, {  1, 25, true }, {  1, 25, true }, {  1, 25, true },
    {  1, 25, true }, {  1, 25, true }, {  1, 25, true }, {  1, 25, true },
    {  1, 25, true }, {  1, 25, true }, {  1, 25, true }, {  1, 25, true },
    {  1, 25, true }, {  1, 25, true }, {  1, 25, true }, {  1, 25, true },
    {  1, 25, true }, {  1, 25, true }, {  1, 25, true }, {  1, 25, true },
    {  1, 25, true }, {  1, 25, true }, {  1, 25, true }, {  1, 25, true },
    {  1, 25, true }, {  1, 25, true }, {  1, 25, true }, {  1, 25, true },
    {  1, 25, true }, {  1, 25, true }, {  1, 25, true }, {  1, 25, true },
    {  1, 25, true }, {  1, 25, true }, {  1, 25, true }, {  1, 25, true },
    {  1, 25, true }, {  1, 25, true }, {  1, 25, true }, {  1, 25, true },
    {  1, 25, true }, {  1, 25, true }, {  1, 25, true }, {  1, 25, true },
    {  1, 25, true }, {  1, 25, true }, {  1, 25, true }, {  1, 25, true },
    {  1, 25, true }, {  1, 25, true }, {  1, 25, true }, {  1, 25, true },
    {  1, 25, true }, {  1, 25, true }, {  1, 25, true }, {  1, 25, true },
    {  1, 25, true }, {  1, 25, true }, {  1, 25, true }, {  1, 26, true },
    {  0, 26, false}, {  1, 25, true }, {  1, 25, true }, {  1, 25, true },
    {  1, 25, true }, {  1, 25, true }, {  1, 25, true }, {  1, 25, true },
    {  1, 25, true }, {  1, 25, true }, {  1, 25, true }, {  1, 25, true },
    {  1, 25, true }, {  1, 25, true }, {  1, 25, true }, {  1, 25, true },
    {  1, 25, true }, {  1, 25, true }, {  1, 25, true }, {  1, 25, true },
    {  1, 25, true }, {  1, 25, true }, {  1, 25, true }, {  1, 25, true },
    {  1, 25, true }, {  1, 25, true }, {  1, 25, true }, {  1, 25, true },
    {  1, 25, true }, {  1, 25, true }, {  1, 25, true }, {  1, 25, true },
    {  1, 25, true }, {  1, 25, true }, {  1, 25, true }, {  1, 25, true },
    {  1, 25, true }, {  1, 25, true }, {  1, 25, true }, {  1, 25, true },
    {  1, 25, true }, {  1, 25, true }, {  1, 25, true }, {  1, 25, true },
    {  1, 25, true }, {  1, 25, true }, {  1, 25, true }, {  1, 16, true },
    {  1, 14, true }, {  1, 13, true }, {  1, 11, true }, {  1,  9, true },
    { 32,  9, false}, {  1, 10, true }, {  1, 12, true }, {  1, 15, true },
    {  1, 18, true }, {  1, 19, true }, {  1, 22, true }, {  1, 25, true },
    {  1, 25, true }, {  1, 24, true }, {  1, 23, true }, {  1, 21, true },
    {  1, 20, true }, {  1, 17, true }, {  1, 16, true }, {  1, 14, true },
    {  1, 13, true }, {  1, 12, true }, {  1, 15, true }, {  1, 18, true },
    {  1, 19, true }, {  1, 20, true }, {  1, 21, true }, {  1, 21, true },
    {  1, 17, true }, {  1, 16, true }, {  1, 14, true }, {180, 13, false},
    {  1,  7, true }, {  1,  5, true }, {  1,  9, true }, {  1, 11, true },
    {100, 11, false}, { 60, 10, false}, { 20,  8, false}, { 12,  7, false},
    {  1,  8, true }, {  1, 10, true }, {  1, 13, true }, {  1, 15, true },
    {  1, 18, true }, {  1, 19, true }, {  1, 20, true }, {  1, 22, true },
    {  1, 22, true }, {  1, 24, true }, {  1, 24, true }, {  1, 23, true },
    {  1, 23, true }, {  1, 23, true }, {  1, 17, true }, {  1, 18, true },
    {  1, 19, true }, {  1, 20, true }, {  1, 21, true }, {  1, 22, true },
    {  1, 22, true }, {  1, 17, true }, {  1, 14, true }, {  1, 12, true },
    {  1, 11, true }, {  1,  9, true }, {  1,  7, true }, {  1,  6, true },
    {  1,  8, true }, {  1, 13, true }, {  1, 16, true }, {  1, 18, true },
    {  1, 19, true }, {  1, 20, true }, {  1, 21, true }, {  1, 21, true },
    {  1, 17, true }, {  1, 15, true }, {  1, 16, true }, {  1, 18, true },
    {  1, 19, true }, {  1, 20, true }, {  1, 24, true }, {  1, 24, true },
    {  1, 23, true }, {  1, 22, true }, {  1, 21, true }, {  1, 18, true },
    {  1, 19, true }, {  1, 20, true }, {  1, 23, true }, {  1, 24, true },
    {  1, 24, true }, {  1, 22, true }, {  1, 21, true }, {  1, 15, true },
    {  1, 12, true }, {  1, 13, true }, {320, 13, false}, {  1, 12, true },
    {  1, 10, true }, {  1, 11, true }, {  1, 14, true }, {  1, 16, true },
    {  1, 17, true }, {  1, 17, true }, {  1, 15, true }, {  1, 13, true },
    {  1, 12, true }, {  1, 10, true }, {  1,  7, true }, {  1,  3, true },
};
}
