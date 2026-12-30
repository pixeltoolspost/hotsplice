// SPDX-License-Identifier: GPL-3.0-only
#include "prores.hpp"
#include "../internal.hpp"

#include <algorithm>

namespace patch::prores {
namespace {
uint16_t u16(const Bytes& bytes,size_t offset) {
    return (uint16_t(bytes[offset])<<8)|bytes[offset+1];
}
}

void read_description(Track& track) {
    const auto& bytes=track.description;
    require(bytes.size()>=86,"short ProRes video description");
    const std::string_view tag(reinterpret_cast<const char*>(bytes.data()+4),4);
    const bool is_444=tag=="ap4h" || tag=="ap4x";
    track.picture.chroma=is_444 ? PictureChroma::Yuv444 : PictureChroma::Yuv422;
    require((tag=="apco" || tag=="apcs" || tag=="apcn" || tag=="apch" || is_444) &&
            u16(bytes,48)==1 && (u16(bytes,82)==24 || (is_444 && u16(bytes,82)==32)),
            "expected supported ProRes video description");
    track.width=u16(bytes,32);
    track.height=u16(bytes,34);
    require(track.width && track.height && uint64_t(track.width)*track.height<=8192u*4320u,
            "unsupported ProRes raster");
}

std::array<uint8_t,6> read_frame(const File& file,Span frame,uint16_t width,uint16_t height,
                                 bool is_444,uint8_t field_type) {
    require(frame.size>=28,"Truncated ProRes frame header.");
    const auto bytes=file.read(frame.offset,28);
    const auto alpha=uint8_t(bytes[25]&0x0f);
    require(u32(bytes,0)==frame.size && u32(bytes,4)==0x69637066 &&
            u16(bytes,8)>=20 && uint64_t(u16(bytes,8))+8<frame.size &&
            u16(bytes,10)<=1 && u16(bytes,16)==width && u16(bytes,18)==height &&
            alpha<=(is_444?2:0),"unsupported ProRes frame header");
    require(bytes[20]==((is_444?0xc0:0x80)|(field_type<<2)),
            "ProRes field order or chroma differs from the track description. Export a matching ProRes file.");
    return {bytes[20],bytes[22],bytes[23],bytes[24],alpha,uint8_t(bytes[25]>>4)};
}

void read_frames(const File& file,Track& track) {
    const bool is_444=track.picture.chroma==PictureChroma::Yuv444;
    for (const auto frame:track.frames) {
        const auto header=read_frame(file,frame,track.width,track.height,is_444,track.field_type);
        const auto alpha=header[4];
        const std::array<uint8_t,5> format{header[0],header[1],header[2],header[3],alpha};
        if (frame.offset==track.frames.front().offset) {
            track.prores_format=format;
            track.alpha_mode=alpha;
        }
        require(format==track.prores_format,"variable ProRes frame format");
        track.prores_flag_nibbles|=uint16_t(1u<<header[5]);
    }
    track.picture.width=track.width;
    track.picture.height=track.height;
    track.picture.scan=static_cast<PictureScan>(track.field_type);
    track.picture.alpha_mode=track.alpha_mode;
}

bool compatible_header(const Track& master,const Track& donor) {
    const auto& a=master.description;
    const auto& b=donor.description;
    // Vendor, quality and compressor name are not decoder configuration.
    return std::equal(a.begin()+4,a.begin()+20,b.begin()+4) &&
           std::equal(a.begin()+32,a.begin()+50,b.begin()+32) &&
           std::equal(a.begin()+82,a.begin()+86,b.begin()+82);
}
}
