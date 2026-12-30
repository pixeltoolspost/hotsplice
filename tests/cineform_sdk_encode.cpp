// SPDX-License-Identifier: GPL-3.0-only
// Encodes raw frames with GoPro's CineForm SDK, for tests/cineform_sdk.py.
// Usage: cineform_sdk_encode v210|rg48|b64a WIDTH HEIGHT QUALITY FLAGS < frames > packets
// Every packet is written after its length, as a 32-bit big-endian number.
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

using std::size_t; // The SDK headers expect a global size_t.
#include "CFHDEncoder.h"

int main(int argc,char** argv) {
    if (argc!=6) return 2;
    const std::string format=argv[1];
    const int width=std::atoi(argv[2]),height=std::atoi(argv[3]);
    const auto quality=CFHD_EncodingQuality(std::strtol(argv[4],nullptr,0));
    const auto flags=CFHD_EncodingFlags(std::strtol(argv[5],nullptr,0));
    const bool yuv=format=="v210",rgb=format=="rg48";
    const size_t pitch=yuv ? size_t(width+47)/48*128 : size_t(width)*(rgb ? 6 : 8);
    CFHD_EncoderRef encoder{};
    const auto check=[](CFHD_Error error,const char* step) {
        if (!error) return;
        std::fprintf(stderr,"CineForm SDK %s failed: %d\n",step,int(error));
        std::exit(1);
    };
    check(CFHD_OpenEncoder(&encoder,nullptr),"open");
    check(CFHD_PrepareToEncode(encoder,width,height,
                               yuv ? CFHD_PIXEL_FORMAT_V210 : rgb ? CFHD_PIXEL_FORMAT_RG48 : CFHD_PIXEL_FORMAT_B64A,
                               yuv ? CFHD_ENCODED_FORMAT_YUV_422 : rgb ? CFHD_ENCODED_FORMAT_RGB_444 : CFHD_ENCODED_FORMAT_RGBA_4444,
                               flags,quality),"prepare");
    std::vector<uint8_t> frame(pitch*height);
    while (std::fread(frame.data(),1,frame.size(),stdin)==frame.size()) {
        void* data{};
        size_t size{};
        check(CFHD_EncodeSample(encoder,frame.data(),int(pitch)),"encode");
        check(CFHD_GetSampleData(encoder,&data,&size),"read sample");
        const uint8_t length[]{uint8_t(size>>24),uint8_t(size>>16),uint8_t(size>>8),uint8_t(size)};
        std::fwrite(length,1,4,stdout);
        std::fwrite(data,1,size,stdout);
    }
    CFHD_CloseEncoder(encoder);
}
