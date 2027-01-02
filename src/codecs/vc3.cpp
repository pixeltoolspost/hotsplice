// SPDX-License-Identifier: GPL-3.0-only
#include "vc3.hpp"
#include "../internal.hpp"

#include <algorithm>

namespace patch::vc3 {
namespace {
constexpr uint32_t index_start=0x170;
constexpr uint32_t marker_size=4;

struct Mode {
    uint32_t cid;
    uint8_t depth;
    uint16_t width, height; // Fixed for DNxHD, zero for DNxHR.
    uint32_t unit_bytes_or_scale;
    std::string_view name;
    bool fields=false;
    bool full_chroma=false;
    bool depth12=false;
    uint8_t version=1; // Coding-unit header version. DNxHR always writes 3.
    bool mbaff=false;
};

constexpr Mode modes[] {
    {1253,8,1920,1080,188416,"DNxHD LB"},
    {1237,8,1920,1080,606208,"DNxHD SQ"},
    {1238,8,1920,1080,917504,"DNxHD HQ"},
    {1235,10,1920,1080,917504,"DNxHD HQX"},
    {1241,10,1920,1080,458752,"DNxHD HQX",true},
    {1242,8,1920,1080,303104,"DNxHD SQ",true},
    {1243,8,1920,1080,458752,"DNxHD HQ",true},
    {1250,10,1280,720,458752,"DNxHD HQX"},
    {1251,8,1280,720,458752,"DNxHD HQ"},
    {1252,8,1280,720,303104,"DNxHD SQ"},
    {1256,10,1920,1080,1835008,"DNxHD 444",false,true,false,2},
    // Thin rasters. The MOV reader separately checks the label set it can preserve.
    {1258,8,960,720,212992,"DNxHD TR",false,false,false,2},
    {1259,8,1440,1080,417792,"DNxHD TR",false,false,false,2},
    {1260,8,1440,1080,417792,"DNxHD TR",false,false,false,2,true},
    {1244,8,1440,1080,303104,"DNxHD TR",true},
    {1274,8,0,0,5888,"DNxHR LB",false,false,false,3},
    {1273,8,0,0,18944,"DNxHR SQ",false,false,false,3},
    {1272,8,0,0,28672,"DNxHR HQ",false,false,false,3},
    {1271,10,0,0,28672,"DNxHR HQX",false,false,true,3},
    {1270,10,0,0,57344,"DNxHR 444",false,true,true,3},
};

const Mode& mode_for(uint32_t cid) {
    const auto mode=std::find_if(std::begin(modes),std::end(modes),
                                [cid](const Mode& item){ return item.cid==cid; });
    require(mode!=std::end(modes),"Unsupported DNx compression ID (CID "+std::to_string(cid)+").");
    return *mode;
}

uint16_t u16(const Bytes& bytes,size_t at) {
    return uint16_t(bytes[at])<<8 | bytes[at+1];
}

uint32_t unit_bytes(const Mode& mode,uint16_t width,uint16_t height) {
    if (mode.width) return mode.unit_bytes_or_scale;
    const auto blocks=((uint64_t(width)+15)/16)*((uint64_t(height)+15)/16);
    const auto scaled=blocks*mode.unit_bytes_or_scale/255;
    return uint32_t(std::max(uint64_t(8192),(scaled+2048)/4096*4096));
}

void check_unit(const File& file, uint64_t offset, uint32_t size, const Bytes& header,
                uint32_t lines, uint8_t version, bool older_label) {
    const auto header_size=header.size();
    require(size>header_size+marker_size,"Truncated DNx coding unit.");
    require(u32(header,0)==header_size && (header[4]==version || (older_label && header[4]==1)),
            "Unsupported DNx coding-unit prefix or version.");
    require(u16(header,0x16a)==lines*4+4 && u16(header,0x16c)==lines,
            "Invalid DNx coding-unit line index size or count.");
    uint32_t previous=0;
    for (uint32_t line=0;line<lines;++line) {
        const auto row=u32(header,index_start+4*line);
        require((line ? row>previous : row==0) && row%4==0 && row<size-header_size-marker_size,
                "Invalid DNx coding-unit line offset.");
        previous=row;
    }
    require(u32(file.read(offset+size-marker_size,marker_size),0)==0x600dc0de,
            "Missing DNx coding-unit end marker.");
}

void check_header(const Bytes& header, const Mode& mode, uint16_t width, uint16_t height, uint8_t parity, uint8_t depth) {
    require(header[5]==parity,"Unsupported DNx scan or field parity.");
    require(header[6]==(mode.mbaff ? 0xa0 : 0x80),"Unsupported DNx MBAFF or coding-unit flags.");
    require(header[7]==0xa0,"Unsupported DNx alpha, auxiliary or premultiplication flags.");
    const auto rows=u16(header,0x18);
    require(stored_width(mode.cid,u16(header,0x1a))==width && unit_rows(mode.cid,rows)==height && u16(header,0x1d)==rows,
            "Unsupported DNx coded raster or inconsistent field geometry.");
    require(header[0x21]==(depth==8 ? 0x38 : depth==10 ? 0x58 : 0x78),
            "DNx bit depth or reserved depth bits disagree with the qualified CID.");
    // Bit 0 permits the adaptive colour transform, which only the 4:4:4 formats have.
    // Bits 1 and 2 hold the colour volume. The DNxHD formats and RGB have only been seen with volume 0.
    const bool wide_gamut=!mode.width && (header[0x2c]&6)==2 && (!mode.full_chroma || header[0x2c]&1);
    const uint8_t flags=(mode.fields ? 0 : 0x80) | (mode.full_chroma ? 0x40 | (header[0x2c]&1) : 0) | (wide_gamut ? 2 : 0);
    require(header[0x2c]==flags,"Unsupported DNx subsampling, colour volume, transform or scan flags.");
}

// Only the macroblocks say which colour model a 4:4:4 picture holds. Each one starts with an 11-bit
// quantiser scale and then its colour transform flag. The first row starts right after the header, so
// this reads the first macroblock's flag. The verifier checks every row.
PictureChroma chroma(const Mode& mode,const Bytes& header,const Bytes& first_macroblock) {
    if (!mode.full_chroma) return PictureChroma::Yuv422;
    const bool adaptive=header[0x2c]&1;
    const bool transformed=first_macroblock[1]&0x10;
    require(adaptive || !transformed,"DNx colour transform flag disagrees with its picture header.");
    if (transformed) return PictureChroma::Yuv444;
    return adaptive ? PictureChroma::AdaptiveRgb444 : PictureChroma::Rgb444;
}
}

bool thin_raster(uint16_t width,uint16_t height) { return (width==1440 && height==1080) || (width==960 && height==720); }

bool supported_raster(PictureCodec codec,uint16_t width,uint16_t height) {
    if (codec==PictureCodec::DnxHD)
        return std::any_of(std::begin(modes),std::end(modes),[&](const Mode& mode) {
            return mode.width && mode.width==width && mode.height==height;
        });
    // DNxHR scales to the raster. read_sample() derives the exact unit size, header extent and
    // row count from it, and requires the coding unit to carry the same raster.
    return width>=256 && height>=120 && width<=8192 && height<=8192 && width%2==0 &&
           uint64_t(width)*height<=8192u*4320u;
}

uint16_t stored_width(uint32_t cid,uint16_t labelled) {
    const auto& mode=mode_for(cid);
    return thin_raster(mode.width,mode.height) && labelled==mode.width/3*4 ? mode.width : labelled;
}

uint16_t unit_rows(uint32_t cid,uint16_t labelled) {
    const auto& mode=mode_for(cid);
    return mode.fields && labelled==mode.height ? labelled/2 : labelled;
}

PictureFacts read_sample(const File& file,Span packet,PictureCodec expected,uint16_t width,uint16_t height,
                         bool fields) {
    const uint16_t unit_height=fields ? height/2 : height;
    const uint32_t lines=(uint32_t(unit_height)+15)/16;
    // Derive the header extent from the bounded MOV raster. No untrusted count
    // in the coding unit controls the read or the line-offset walk.
    const uint32_t header_size=std::max(0x280u,index_start+4*lines);
    require(packet.size>header_size+marker_size,"Truncated DNx coding unit.");
    auto header=file.read(packet.offset,header_size+2);
    const Bytes first_macroblock(header.end()-2,header.end());
    header.resize(header_size);
    const auto& mode=mode_for(u32(header,0x28));
    const bool hr=!mode.width;
    // FFmpeg marks the progressive thin rasters version 1, Resolve version 2.
    const bool older_label=thin_raster(mode.width,mode.height);
    require(expected==(hr ? PictureCodec::DnxHR : PictureCodec::DnxHD),
            "DNx compression ID (CID) disagrees with the container mapping.");
    require(mode.fields==fields,"DNx scan differs from the container (progressive or paired fields).");
    require(hr || (width==mode.width && height==mode.height),"Unsupported DNx coded raster for the CID.");
    const auto size=unit_bytes(mode,width,unit_height);
    require(packet.size==size*(fields ? 2 : 1),
            "DNx sample size differs from its CID and raster. Expected complete coding units.");
    const uint8_t depth=mode.depth12 && header[0x21]==0x78 ? 12 : mode.depth;
    check_header(header,mode,width,unit_height,fields ? 2 : 1,depth);
    check_unit(file,packet.offset,size,header,lines,mode.version,older_label);
    if (fields) {
        const auto offset=packet.offset+size;
        const auto second=file.read(offset,header_size);
        require(u32(second,0x28)==mode.cid,"DNx field compression ID (CID) differs.");
        require(u16(second,0x1a)==u16(header,0x1a),"DNx field width labels differ.");
        require(u16(second,0x18)==u16(header,0x18),"DNx field height labels differ.");
        check_header(second,mode,width,unit_height,3,depth);
        check_unit(file,offset,size,second,lines,mode.version,older_label);
    }
    return {expected,chroma(mode,header,first_macroblock),
            fields || mode.mbaff ? PictureScan::TopFieldFirst : PictureScan::Progressive,width,height,
            depth,0,uint8_t(header[0x2c]>>1&3),mode.cid,static_cast<uint32_t>(packet.size),mode.mbaff,
            u16(header,0x1a)!=width,u16(header,0x18)!=unit_height};
}

bool supported_rate(const PictureFacts& picture,uint32_t scale,uint32_t delta) {
    const auto is=[&](uint32_t num,uint32_t den=1) {
        return uint64_t(scale)*den==uint64_t(delta)*num;
    };
    if (picture.scan!=PictureScan::Progressive) return is(25) || is(30000,1001);
    const bool standard=is(24000,1001) || is(24) || is(25) || is(30000,1001) || is(50) || is(60000,1001);
    if (picture.codec==PictureCodec::DnxHR)
        return standard || is(15) || is(30) || is(48000,1001) || is(48) || is(60) || is(72) || is(100) ||
               is(120000,1001) || is(120);
    return standard;
}

std::string_view profile(const PictureFacts& picture) {
    return mode_for(picture.cid).name;
}
}
