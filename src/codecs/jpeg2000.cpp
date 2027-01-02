// SPDX-License-Identifier: GPL-3.0-only
// The parts of ITU-T T.800 that say what a codestream holds and whether all of it is there.
#include "jpeg2000.hpp"
#include "h26x.hpp"
#include "../engine.hpp"
#include "../mxf.hpp"

#include <algorithm>

namespace patch::jpeg2000 {
namespace {
using mxf::supported;

enum Marker : unsigned {
    Start=0xff4f,Capabilities=0xff50,Size=0xff51,Coding=0xff52,ComponentCoding=0xff53,Profile=0xff56,Quantization=0xff5c,
    Region=0xff5e,ProgressionChange=0xff5f,PackedHeaders=0xff60,TilePart=0xff90,Data=0xff93,End=0xffd9,
};
constexpr uint64_t largest_picture=256*1024*1024;
constexpr uint64_t largest_header=1024*1024;

struct Codestream {
    Bytes size;     // the size marker
    Bytes settings; // everything that says how the picture was coded, apart from its quantizer
    bool reversible{}; // the 5/3 wavelet, which lossless pictures need
};

unsigned number(std::span<const uint8_t> bytes,size_t at,size_t count) {
    require(at<=bytes.size() && count<=bytes.size()-at,"A JPEG 2000 header is truncated.");
    unsigned value=0;
    for (size_t i=0;i<count;++i) value=value<<8|bytes[at+i];
    return value;
}

uint32_t count_tiles(const Bytes& size) {
    const auto across=number(size,4,4),down=number(size,8,4),wide=number(size,20,4),high=number(size,24,4),left=number(size,28,4),top=number(size,32,4);
    require(wide && high && left<across && top<down,"A JPEG 2000 picture has an invalid tile size.");
    const auto count=((uint64_t(across)-left+wide-1)/wide)*((uint64_t(down)-top+high-1)/high);
    require(count && count<=65535,"A JPEG 2000 picture has too many tiles.");
    return uint32_t(count);
}

// The markers from `at` up to the one that ends the header. Returns where that one is.
template<class Each>
uint64_t each_marker(const File& file,Span picture,uint64_t at,unsigned last,Each each) {
    for (const auto begin=at;;) {
        require(at<=picture.size && picture.size-at>=4,"A JPEG 2000 picture is truncated.");
        const auto head=file.read(picture.offset+at,4);
        const auto kind=number(head,0,2);
        if (kind==last) return at;
        require(kind>=0xff50 && kind<=0xff6f,"A JPEG 2000 header is damaged.");
        const uint64_t length=number(head,2,2);
        require(length>=2 && length<=picture.size-at-2 && at-begin<=largest_header,"A JPEG 2000 header is damaged.");
        each(kind,Span{picture.offset+at+2,length});
        at+=2+length;
    }
}

// Every tile has to be there, in parts that follow each other up to the end marker. Returns where the picture ends.
uint64_t read_tiles(const File& file,Span picture,uint64_t at,uint32_t tiles) {
    std::vector<uint8_t> parts(tiles),promised(tiles);
    for (;;) {
        require(at<=picture.size && picture.size-at>=2,"A JPEG 2000 picture is truncated.");
        if (number(file.read(picture.offset+at,2),0,2)==End) break;
        require(picture.size-at>=16,"A JPEG 2000 picture is truncated.");
        const auto part=file.read(picture.offset+at,12);
        require(number(part,0,2)==TilePart && number(part,2,2)==10,"A JPEG 2000 tile is damaged.");
        const auto tile=number(part,4,2),place=number(part,10,1),count=number(part,11,1);
        uint64_t length=number(part,6,4);
        if (!length) length=picture.size-at-2; // the last part can run to the end marker
        require(tile<parts.size() && place==parts[tile] && place<255 && length>=14 && length<=picture.size-at-2 &&
                (!count || !promised[tile] || promised[tile]==count),"A JPEG 2000 tile is damaged or missing.");
        if (count) promised[tile]=uint8_t(count);
        ++parts[tile];
        const auto data=each_marker(file,{picture.offset,at+length},at+12,Data,[](unsigned,Span) {});
        require(data+2<=at+length,"A JPEG 2000 tile is damaged or missing.");
        at+=length;
    }
    for (size_t i=0;i<parts.size();++i)
        require(parts[i] && (!promised[i] || parts[i]==promised[i]),"A JPEG 2000 tile is damaged or missing.");
    return at+2;
}

Codestream read_picture(const File& file,Span picture,const Callbacks& callbacks) {
    require(picture.size>=64 && picture.size<=largest_picture,"A JPEG 2000 picture has an invalid size.");
    const auto head=file.read(picture.offset,8);
    supported(number(head,0,4)!=12 || number(head,4,4)!=0x6a502020,
              "Its pictures are JP2 files instead of plain JPEG 2000 codestreams. With FFmpeg, export with -format j2k.");
    require(number(head,0,2)==Start && number(head,2,2)==Size,"A JPEG 2000 picture doesn't begin with its size.");
    Codestream found;
    bool coding=false,quantization=false;
    auto at=each_marker(file,picture,2,TilePart,[&](unsigned kind,Span place) {
        supported(kind!=Capabilities && kind!=Profile,"High-throughput JPEG 2000 (HTJ2K) can't be repaired.");
        supported(kind!=PackedHeaders,"This JPEG 2000 file keeps its packet headers apart from its pictures.");
        coding|=kind==Coding;
        quantization|=kind==Quantization;
        if (kind!=Size && kind!=Coding && kind!=ComponentCoding && kind!=Region && kind!=ProgressionChange) return;
        const auto bytes=file.read(place.offset,size_t(place.size));
        if (kind==Coding) found.reversible=number(bytes,11,1)==1;
        if (kind==Size) {
            require(found.size.empty(),"A JPEG 2000 header gives its size twice.");
            found.size=bytes;
        }
        append32(found.settings,kind);
        found.settings.insert(found.settings.end(),bytes.begin(),bytes.end());
    });
    require(coding && quantization,"A JPEG 2000 header is incomplete.");
    at=read_tiles(file,picture,at,count_tiles(found.size));
    if (picture.size-at>=2)
        supported(number(file.read(picture.offset+at,2),0,2)!=Start,"The JPEG 2000 pictures are stored as separate fields. Hot/Splice needs whole frames.");
    while (at<picture.size) {
        callbacks.check();
        const auto padding=file.read(picture.offset+at,size_t(std::min<uint64_t>(picture.size-at,65536)));
        require(std::ranges::all_of(padding,[](uint8_t byte) { return !byte; }),"Unknown data follows a JPEG 2000 picture.");
        at+=padding.size();
    }
    return found;
}

void read_size(const Bytes& size,PictureFacts& facts) {
    const auto width=number(size,4,4),height=number(size,8,4),components=number(size,36,2);
    require(size.size()==38+3*size_t(components),"A JPEG 2000 header is damaged.");
    supported(!number(size,12,4) && !number(size,16,4) && width && height && width<=16384 && height<=16384,"The JPEG 2000 picture size is unsupported.");
    supported(components==3,"JPEG 2000 needs three color components, with no alpha channel.");
    const auto part=[&](unsigned component,unsigned field) { return number(size,38+3*component+field,1); };
    const auto depth=part(0,0)+1;
    supported(depth==8 || depth==10 || depth==12 || depth==16,"The JPEG 2000 bit depth is unsupported.");
    for (unsigned i=1;i<3;++i) supported(part(i,0)==part(0,0),"The JPEG 2000 components have different bit depths.");
    const auto across=part(1,1),down=part(1,2);
    supported(part(0,1)==1 && part(0,2)==1 && part(2,1)==across && part(2,2)==down &&
              ((across==1 && down==1) || (across==2 && (down==1 || down==2))),"The JPEG 2000 color sampling is unsupported.");
    facts.width=uint16_t(width);
    facts.height=uint16_t(height);
    facts.depth=uint8_t(depth);
    facts.chroma=across==1 ? PictureChroma::Yuv444 : down==1 ? PictureChroma::Yuv422 : PictureChroma::Yuv420;
}
}

void read_pictures(const File& file,Track& track,const Callbacks& callbacks,hotsplice_phase phase) {
    auto stream=std::make_shared<h26x::Stream>();
    auto& syntax=stream->syntax;
    syntax.name="JPEG 2000";
    for (size_t i=0;i<track.frames.size();++i) {
        callbacks.check();
        const auto found=read_picture(file,track.frames[i],callbacks);
        if (!i) {
            read_size(found.size,track.picture);
            syntax.decoder_settings=found.settings;
            syntax.parameter_sets={found.size};
            syntax.reversible=found.reversible;
        }
        supported(found.settings==syntax.decoder_settings,"The JPEG 2000 settings change part way through.");
        h26x::CodedPicture picture;
        picture.type='I';
        picture.restart=picture.entry=picture.delimited=true;
        stream->pictures.push_back(picture);
        stream->shown.push_back(uint32_t(i));
        stream->cuts.push_back(uint32_t(i));
        callbacks.update(phase,i+1,track.frames.size());
    }
    stream->sync.assign(stream->pictures.size(),true);
    stream->ends=stream->cuts;
    track.picture.codec=PictureCodec::Jpeg2000;
    track.width=track.picture.width;
    track.height=track.picture.height;
    track.coded=std::move(stream);
}

Tile tile_size(const Track& track) {
    const auto& size=track.coded->syntax.parameter_sets.front();
    return {number(size,20,4),number(size,24,4)};
}
}
