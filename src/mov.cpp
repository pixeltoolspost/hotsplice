// SPDX-License-Identifier: GPL-3.0-only
#include "internal.hpp"
#include "mxf.hpp"
#include "codecs/cfhd.hpp"
#include "codecs/h26x.hpp"
#include "codecs/prores.hpp"
#include "codecs/vc3.hpp"
#include <algorithm>
#include <bit>
#include <cmath>
#include <limits>
#include <optional>
#include <span>
#include <sstream>
#include <iomanip>
extern "C" {
#include <libavutil/avstring.h>
}

namespace patch {
namespace {
constexpr size_t max_metadata = 256 * 1024 * 1024;
// FFmpeg opens at most 1000 streams, so a movie with more tracks could never be verified.
constexpr auto max_tracks = 1000;
constexpr uint64_t max_video_sample = 1024 * 1024 * 1024;
constexpr size_t max_media_boxes = 16;
constexpr uint32_t min_coded_sample = 6;

uint16_t u16(const Bytes& b, size_t p) {
    require(p <= b.size() && b.size() - p >= 2, "truncated 16-bit field");
    return (uint16_t(b[p]) << 8) | b[p + 1];
}
uint64_t u64(const Bytes& b, size_t p) { return (uint64_t(u32(b,p)) << 32) | u32(b,p+4); }

std::string tag(const Bytes& b, size_t p) {
    require(p <= b.size() && b.size() - p >= 4, "truncated fourcc");
    return std::string(b.begin() + p, b.begin() + p + 4);
}

// A damaged type can hold control or non-UTF-8 bytes. Keep them out of messages and JSON.
std::string printable(std::string type) {
    std::replace_if(type.begin(),type.end(),[](unsigned char c) { return c<32 || c>126; },'?');
    return type;
}

bool container(std::string_view type) {
    return type == "moov" || type == "trak" || type == "mdia" || type == "minf" ||
           type == "stbl" || type == "dinf" || type == "tref" || type == "gmhd" ||
           type == "udta";
}

std::vector<Atom> atoms(const Bytes& b, size_t start, size_t end, unsigned depth = 0,
                        bool* udta_terminator = nullptr, bool descend = true) {
    require(depth <= 8, "atom nesting limit");
    std::vector<Atom> result;
    while (start < end) {
        if (udta_terminator && end - start == 4 && u32(b,start) == 0) {
            *udta_terminator = true;
            break;
        }
        require(end - start >= 8, "truncated atom");
        uint64_t length = u32(b,start);
        size_t header = 8;
        if (length == 1) {
            require(end-start >= 16,"truncated extended atom");
            length = u64(b,start+8);
            header = 16;
        }
        require(length >= header && length <= end-start,"invalid nested atom size");
        Atom a{tag(b,start+4), {}, {}};
        a.extended_size = header == 16;
        if (descend && container(a.type))
            a.children = atoms(b,start+header,start+length,depth+1,
                               a.type == "udta" ? &a.zero_terminated : nullptr,a.type != "udta");
        else a.data.assign(b.begin()+start+header,b.begin()+start+length);
        result.push_back(std::move(a));
        start += length;
    }
    return result;
}

void allow(const std::vector<Atom>& list, std::string_view names, bool repeat_tracks = false) {
    std::vector<std::string_view> seen;
    for (const auto& atom : list) {
        require(names.find(" " + atom.type + " ") != std::string_view::npos,
                "unsupported atom " + printable(atom.type));
        require((repeat_tracks && atom.type == "trak") || atom.type == "free" ||
                std::find(seen.begin(), seen.end(), atom.type) == seen.end(),
                "duplicate atom " + printable(atom.type));
        seen.push_back(atom.type);
    }
}

void box(const Bytes& b, size_t length) {
    require(b.size() == length && u32(b,0) == 0, "unsupported version, flags or box size");
}

void check_meta(const Bytes& bytes) {
    // QuickTime writes bare children. ISO writers can precede them with zero version/flags.
    size_t start = u32(bytes,0) == 0 ? 4 : 0;
    auto fields = atoms(bytes,start,bytes.size(),0,nullptr,false);
    allow(fields," hdlr mhdr keys ilst ctry lang free ");
    std::string handler;
    size_t key_count = 0;
    const Atom* items = nullptr;
    for (const auto& field : fields) {
        if (field.type == "hdlr") {
            require(field.data.size() >= 24 && u32(field.data,0) == 0,"invalid metadata handler");
            handler = tag(field.data,8);
        }
        if (field.type == "keys") {
            require(u32(field.data,0) == 0,"unsupported metadata keys version");
            key_count = u32(field.data,4);
            require(atoms(field.data,8,field.data.size(),0,nullptr,false).size() == key_count,
                    "metadata key count differs");
        }
        if (field.type == "ilst") items = &field;
    }
    require(items && (handler == "mdta" || handler == "mdir"),"unsupported inline metadata handler");
    for (auto& item : atoms(items->data,0,items->data.size(),0,nullptr,false)) {
        if (handler == "mdta") {
            uint32_t index = u32(Bytes(item.type.begin(),item.type.end()),0);
            require(index && index <= key_count,"metadata item key is out of range");
        }
        for (auto& value : atoms(item.data,0,item.data.size(),0,nullptr,false)) {
            if (value.type == "data") require(value.data.size() >= 8,"short inline metadata value");
            else require(value.type == "mean" || value.type == "name" || value.type == "itif",
                         "unsupported metadata item atom " + printable(value.type));
        }
    }
}

void check_descriptive_atoms(const std::vector<Atom>& fields) {
    for (const auto& field : fields) {
        if (field.type == "meta") check_meta(field.data);
        if (field.type != "udta") continue;
        for (const auto& entry : field.children) {
            // User data values are opaque. Do not let structural boxes escape that context.
            constexpr std::string_view structural =
                " moov mvhd cmov mdat moof mvex traf trun sidx mfra trak tkhd tref tapt udta "
                " edts elst mdia mdhd hdlr minf dinf dref stbl stsd stts ctts stsc stsz stz2 "
                " stco co64 stss sdtp sgpd sbgp saio saiz senc sinf uuid pssh "
                " iloc iinf iref idat pitm iprp ipco ipma colr gama mdcv clli pasp clap fiel chan "
                " wave enda avcC hvcC lhvC av1C vpcC dvcC dvvC sv3d st3d esds glbl ";
            require(structural.find(" " + entry.type + " ") == std::string_view::npos,
                    "unsupported structural atom in user data " + printable(entry.type));
            if (entry.type == "meta") check_meta(entry.data);
        }
    }
}

void check_clap(const Bytes& data,uint16_t width,uint16_t height) {
    require(data.size() == 32,"invalid clap clean aperture size");
    for (size_t i=4;i<32;i+=8) require(u32(data,i),"zero clap denominator");
    double clean_width = double(u32(data,0))/u32(data,4);
    double clean_height = double(u32(data,8))/u32(data,12);
    double offset_x = double(int32_t(u32(data,16)))/u32(data,20);
    double offset_y = double(int32_t(u32(data,24)))/u32(data,28);
    require(clean_width > 0 && clean_height > 0 &&
            clean_width+2*std::abs(offset_x) <= width && clean_height+2*std::abs(offset_y) <= height,
            "clap clean aperture exceeds coded raster");
}

bool pcm_codec(std::string_view codec) {
    return codec=="sowt" || codec=="twos" || codec=="in24" || codec=="in32" || codec=="fl32" || codec=="lpcm";
}

bool mp4_brand(const std::string& brand) {
    constexpr std::string_view brands[]{"isom","iso2","iso4","iso5","iso6","mp41","mp42","avc1","M4V "};
    return std::ranges::find(brands,brand)!=std::end(brands);
}

void check_picture_entry(Atom& track,bool mp4) {
    const auto codec=tag(track.one("mdia").one("minf").one("stbl").one("stsd").data,12);
    require(codec!="avc3","This file keeps its H.264 settings inside the pictures (avc3). Export it again as standard H.264 (avc1).");
    require(!mp4 || h26x::recognizes(codec),"An MP4 needs H.264 or H.265 pictures. Use a QuickTime MOV for other formats.");
}

TrackIndex track_type(Atom& track) {
    auto& media=track.one("mdia");
    const auto type = tag(media.one("hdlr").data,8);
    if (type == "vide") return Video;
    if (type == "tmcd") return Timecode;
    if (type == "soun") {
        const auto codec=tag(media.one("minf").one("stbl").one("stsd").data,12);
        if (pcm_codec(codec)) return Audio;
    }
    return Opaque;
}

void unity_matrix(const Bytes& b, size_t at) {
    const std::array<uint32_t,9> unity{65536,0,0,0,65536,0,0,0,0x40000000};
    for (auto v : unity) {
        require(u32(b,at) == v, "unsupported display matrix");
        at += 4;
    }
}

std::vector<std::string_view> pcm_layout(const Bytes& data,unsigned channels) {
    require(data.size()>=16 && !u32(data,0),"The PCM channel layout has an unsupported header.");
    const auto layout=u32(data,4),bitmap=u32(data,8),count=u32(data,12);
    // Core Audio leaves room for channel descriptions that a named layout doesn't use.
    const auto described=16+uint64_t(count)*20;
    require(data.size()==described || (!count && layout && (data.size()-16)%20==0),
            "The PCM channel layout is incomplete.");
    std::vector<std::string_view> labels;
    if (layout==0) {
        require(!bitmap && count==channels,"The PCM channel descriptions disagree with the channel count.");
        for (unsigned i=0;i<count;++i) {
            auto label=mov_speaker_label(u32(data,16+size_t(i)*20));
            if (label.empty()) return {};
            labels.push_back(label);
        }
    } else if (layout==0x10000) {
        require(!count && unsigned(std::popcount(bitmap))==channels,"The PCM channel bitmap disagrees with the channel count.");
        for (unsigned i=0;i<32;++i) {
            if (!(bitmap & (1u<<i))) continue;
            auto label=mov_speaker_label(i+1);
            if (label.empty()) return {};
            labels.push_back(label);
        }
    } else {
        require(!count && !bitmap && (!(layout&0xffffu) || (layout&0xffffu)==channels),
                "The PCM layout tag disagrees with the channel count.");
        labels=mov_speaker_order(layout,channels);
    }
    return labels.size()==channels ? labels : std::vector<std::string_view>{};
}

PcmFormat pcm_description(const Bytes& b,uint32_t scale) {
    const auto codec=tag(b,4);
    const auto version=u16(b,16);
    const size_t header=version==0 ? 36 : version==1 ? 52 : 72;
    require(version<=2 && b.size()>=header,"The PCM sample description is unsupported.");
    PcmFormat pcm;
    if (version==2) {
        const auto flags=u32(b,60);
        const auto rate=std::bit_cast<double>(u64(b,40));
        require(codec=="lpcm" && u16(b,24)==3 && u16(b,26)==16 && u16(b,28)==0xfffe &&
                !u16(b,30) && u32(b,32)==65536 && u32(b,36)==72 && rate==scale && u32(b,68)==1,
                "The MOV needs a packed linear PCM sample description at the track's sample rate.");
        pcm.channels=u32(b,48);
        pcm.bits=u32(b,56);
        pcm.floating=bool(flags&1);
        pcm.big_endian=bool(flags&2);
        require(flags==((pcm.floating ? 9u : 12u)|(pcm.big_endian ? 2u : 0u)),
                "The PCM format must be packed and interleaved.");
    } else {
        // QuickTime's own writers put -1 in the compression ID of uncompressed sound.
        require(codec!="lpcm" && !u16(b,30) && (u16(b,28)==0 || u16(b,28)>=0xfffe),
                "The MOV needs an uncompressed PCM sample description.");
        pcm.channels=u16(b,24);
        pcm.bits=codec=="sowt" || codec=="twos" ? 16 : codec=="in24" ? 24 : 32;
        pcm.floating=codec=="fl32";
        pcm.big_endian=codec!="sowt";
        const auto stored_rate=u32(b,32);
        require((u16(b,26)==16 || u16(b,26)==pcm.bits) && (uint64_t(stored_rate)==(uint64_t(scale)<<16) ||
                                    (!stored_rate && scale>UINT16_MAX)),
                "The PCM sample description disagrees with the track's sample rate.");
    }
    pcm.rate=scale;
    require(pcm.channels>=1 && pcm.channels<=32 && (pcm.bits==16 || pcm.bits==24 || pcm.bits==32) &&
            (!pcm.floating || pcm.bits==32),"Use 16-, 24-, or 32-bit integer PCM or 32-bit float PCM with up to 32 channels.");
    if (version==1)
        require(u32(b,36)==1 && u32(b,40)==pcm.sample_bytes() && u32(b,44)==pcm.frame_bytes() &&
                (u32(b,48)==2 || u32(b,48)==pcm.sample_bytes()),"The PCM packet layout is unsupported.");
    if (version==2)
        require(u32(b,64)==pcm.frame_bytes(),"The PCM packet size disagrees with the channel count or sample width.");

    auto extensions=atoms(b,header,b.size());
    allow(extensions," wave enda chan udta meta ");
    check_descriptive_atoms(extensions);
    std::optional<bool> little_endian;
    auto read_endian=[&](const Bytes& order) {
        require(order.size()==2 && u16(order,0)<=1,"The PCM byte-order field is invalid.");
        const bool little=u16(order,0)!=0;
        require(!little_endian || *little_endian==little,"The PCM byte-order fields disagree.");
        little_endian=little;
    };
    for (const auto& atom:extensions) {
        if (atom.type=="chan") pcm.labels=pcm_layout(atom.data,pcm.channels);
        if (atom.type=="enda") read_endian(atom.data);
        if (atom.type=="wave") {
            size_t end=atom.data.size();
            if (end>=8 && u32(atom.data,end-8)==8 && !u32(atom.data,end-4)) end-=8;
            auto wave=atoms(atom.data,0,end);
            allow(wave," frma enda ");
            for (const auto& field:wave) {
                if (field.type=="enda") read_endian(field.data);
                else require(field.data.size()==4 && tag(field.data,0)==codec,"The PCM wave format disagrees with the sample entry.");
            }
        }
    }
    if (little_endian) {
        require((codec!="sowt" && codec!="twos" && codec!="lpcm") || *little_endian!=pcm.big_endian,
                "The PCM byte order disagrees with the codec tag.");
        pcm.big_endian=!*little_endian;
    }
    return pcm;
}

const Bytes& dnx_extension(const Track& track,std::string_view type,size_t size) {
    const auto it=std::find_if(track.video_extensions.begin(),track.video_extensions.end(),
                               [type](const Atom& atom){ return atom.type==type; });
    require(it!=track.video_extensions.end() && !it->extended_size && it->data.size()==size,
            "Missing or invalid DNx "+std::string(type)+" extension.");
    return it->data;
}

std::string_view compressor_name(const Track& track) {
    const auto& entry=track.description;
    return {reinterpret_cast<const char*>(entry.data()+51),entry[50]};
}

// Thin rasters code 3/4 of the labelled width. Each contradictory MOV label set needs its own proof.
bool dnx_thin_raster(const Track& track,uint32_t cid) {
    return cid==1244 || cid==1258 || cid==1259 || cid==1260 ||
           (track.width==1440 && track.height==1080) || (track.width==960 && track.height==720);
}

// Resolve marks its 1080i movies progressive in APRG, while ARES declares two fields. read_sample()
// then requires both field units in every stored sample, and the decoder must report interlaced frames.
bool resolve_scan_label(const Track& track,uint32_t scan,uint32_t fields) {
    const auto name=compressor_name(track);
    return scan==1 && fields==2 && name.starts_with("Avid DNxHD ") && name.find("1080i")!=name.npos;
}

void check_dnx_description(Track& track) {
    const auto& b=track.description;
    require(b.size()>=86 && !u32(b,8) && !u16(b,12) && !u32(b,16) &&
            u32(b,36)==0x00480000 && u32(b,40)==0x00480000 && !u32(b,44) &&
            u16(b,48)==1 && b[50]<=31 && u16(b,82)==24 && u16(b,84)==0xffff,
            "Unsupported DNx video sample entry header.");
    require(std::all_of(b.begin()+51+b[50],b.begin()+82,[](uint8_t byte){ return byte==0; }),
            "Invalid DNx compressor name padding.");
    track.width=u16(b,32);
    track.height=u16(b,34);
    bool terminator=false;
    track.video_extensions=atoms(b,86,b.size(),0,&terminator);
    require(terminator,"Missing DNx sample entry terminator.");
    const bool hr=track.codec=="AVdh";
    track.picture.codec=hr ? PictureCodec::DnxHR : PictureCodec::DnxHD;
    const auto cid=hr ? 0 : u32(dnx_extension(track,"ARES",112),8);
    const bool resolve_720p100=cid==1258;
    require(hr || resolve_720p100 || !dnx_thin_raster(track,cid),
            "This DNxHD type stores a narrower picture. Hot/Splice doesn't support it in a MOV.");
    if (resolve_720p100) {
        require(track.width==1280 && track.height==720 && compressor_name(track)=="Avid DNxHD 720p 100/85/55/45 8-",
                "This DNxHD type stores a narrower picture. The MOV doesn't have the supported Resolve 720p 100 sample entry.");
        track.width=960;
        track.dnx_ares_width=1706;
    }
    require(vc3::supported_raster(track.picture.codec,track.width,track.height),"Unsupported DNx picture size.");
    allow(track.video_extensions,hr ? " ACLR ADHR colr pasp fiel clap gama mdcv clli rowb " :
                                      " ACLR APRG ARES colr pasp fiel clap gama mdcv clli ");
    const auto& aclr=dnx_extension(track,"ACLR",16);
    const auto range=u32(aclr,8);
    require(tag(aclr,0)=="ACLR" && tag(aclr,4)=="0001" && (range==1 || range==2) && !u32(aclr,12),
            "Invalid DNx ACLR version, range or reserved field.");
    track.dnx_range=uint8_t(range);
    if (hr) {
        const auto& adhr=dnx_extension(track,"ADHR",24);
        require(tag(adhr,0)=="0001","Unsupported DNx ADHR version.");
    } else {
        const auto& aprg=dnx_extension(track,"APRG",16);
        const auto& ares=dnx_extension(track,"ARES",112);
        const auto scan=u32(aprg,8),fields=u32(ares,20);
        const auto ares_width=resolve_720p100 ? track.dnx_ares_width : track.width;
        require(tag(aprg,0)=="APRG" && tag(aprg,4)=="0001" && (scan==1 || scan==2) && !u32(aprg,12),
                "Invalid DNx APRG version, scan or reserved field.");
        const auto format=fields==2 ? 4u : track.height==1080 ? 5u : 6u;
        require(tag(ares,0)=="ARES" && tag(ares,4)=="0001" && (fields==1 || fields==2) &&
                (!resolve_720p100 || fields==1) &&
                (scan==fields || resolve_scan_label(track,scan,fields)) &&
                u32(ares,12)==ares_width && u32(ares,16)==track.height/fields && !u32(ares,24) &&
                u32(ares,28)==format &&
                std::all_of(ares.begin()+32,ares.end(),[](uint8_t byte){return byte==0;}),
                "Invalid DNx ARES version, raster, fields or format for APRG scan, or nonzero reserved fields.");
        if (fields==2) track.field_type=1;
    }
    for (const auto& atom:track.video_extensions) {
        const auto& data=atom.data;
        require(!atom.extended_size,"Unsupported extended DNx "+atom.type+" extension.");
        if (atom.type=="pasp") {
            require(data.size()==8 && u32(data,0) && u32(data,0)<=INT32_MAX && u32(data,4) && u32(data,4)<=INT32_MAX,
                    "Invalid DNx pixel aspect.");
            track.dnx_pixel_aspect={u32(data,0),u32(data,4)};
        }
        if (atom.type=="rowb")
            require(data.size()==4 && u32(data,0),"Invalid DNx rowb extension.");
        if (atom.type=="fiel") {
            if (track.field_type)
                require(data==Bytes{2,1},"DNx fiel must signal top-coded, top-displayed scan.");
            else
                require(data==Bytes{1,0},"DNx fiel must signal progressive scan.");
        }
        if (atom.type=="clap") {
            require(!resolve_720p100,"The supported Resolve 720p 100 sample entry has no clean aperture extension.");
            check_clap(data,track.width,track.height);
            require(uint64_t(u32(data,0))==uint64_t(track.width)*u32(data,4) &&
                    uint64_t(u32(data,8))==uint64_t(track.height)*u32(data,12) &&
                    !u32(data,16) && !u32(data,24),"DNx clean aperture must match the coded raster.");
        }
        if (atom.type=="colr") {
            const bool nclx=data.size()==11 && tag(data,0)=="nclx";
            require((data.size()==10 && tag(data,0)=="nclc") || nclx,"Invalid DNx colr extension.");
            // Primaries and transfer are labels that VC-3 does not carry. They stay as the master
            // has them. read_dnx_frames() checks the matrix against the coding units.
            const auto primaries=u16(data,4),transfer=u16(data,6);
            require(((primaries>=1 && primaries<=12) || primaries==22) && primaries!=3 &&
                    transfer>=1 && transfer<=18 && transfer!=3,"Invalid DNx colr primaries or transfer.");
            require(!nclx || data[10]==(range==2 ? 0x80 : 0),"DNx nclx range disagrees with ACLR.");
        }
        if (atom.type=="gama") require(data.size()==4 && u32(data,0),"Invalid DNx gama extension.");
        if (atom.type=="mdcv") require(data.size()==24,"Invalid DNx mdcv extension.");
        if (atom.type=="clli") require(data.size()==4,"Invalid DNx clli extension.");
    }
    const auto [horizontal,vertical]=track.dnx_pixel_aspect;
    if (resolve_720p100)
        require(horizontal==4 && vertical==3,"The Resolve 720p 100 pixel aspect must be 4:3.");
    else require(hr || horizontal==vertical,"DNxHD pixel aspect must be square.");
}

struct DepthLabel {
    uint32_t cid;
    uint8_t depth, container_depth;
    std::string_view compressor;
};

// Known writers whose ADHR depth differs from their pictures. Resolve writes 12-bit for every DNxHR
// type, and QuickTime wrote 10-bit for 12-bit HQX. read_sample() requires one depth code in every
// stored coding unit and the decoder must return that depth. The bitstream therefore settles the
// depth without the label. The output keeps the master's label, and the donor's entry must match it.
constexpr DepthLabel depth_labels[] {
    {1274,8,12,"Avid DNxHR LB 12-bit"},
    {1273,8,12,"Avid DNxHR SQ 12-bit"},
    {1272,8,12,"Avid DNxHR HQ 12-bit"},
    {1271,10,12,"Avid DNxHR HQX 10-bit"},
    {1270,10,12,"Avid DNxHR 444 10-bit"},
    {1271,12,10,"DNxHR HQX"},
};

bool known_depth_label(const Track& track,const PictureFacts& facts,unsigned container_depth) {
    return std::any_of(std::begin(depth_labels),std::end(depth_labels),[&](const DepthLabel& label) {
        return label.cid==facts.cid && label.depth==facts.depth && label.container_depth==container_depth &&
               label.compressor==compressor_name(track);
    });
}

// Track geometry must be the coded width, or that width scaled by the pixel aspect to within one
// pixel. The value stays as the master has it, and the donor must match.
bool dnx_display_width(const Track& track,uint32_t fixed) {
    const auto coded=uint64_t(track.width)<<16;
    const auto [horizontal,vertical]=track.dnx_pixel_aspect;
    if (horizontal==vertical) return fixed==coded;
    const auto scaled=coded*horizontal/vertical;
    return fixed==coded || (fixed<=scaled+65536 && scaled<=uint64_t(fixed)+65536);
}

void check_dnx_color(const Track& track,const PictureFacts& facts) {
    const auto colr=std::find_if(track.video_extensions.begin(),track.video_extensions.end(),
                                 [](const Atom& atom){ return atom.type=="colr"; });
    const bool declared=colr!=track.video_extensions.end();
    if (facts.chroma==PictureChroma::Rgb444) {
        require(track.dnx_range==2 && !declared,"DNx RGB requires full range and no colr override.");
        return;
    }
    // VC-3 has one code for the BT.709 and BT.601 matrices. SD writers use it with a BT.601 colr.
    const auto matrix=declared ? u16(colr->data,8) : 1;
    require(facts.color_volume ? declared && matrix==9 : matrix==1 || (matrix==6 && track.height<=576),
            std::string("DNx colr matrix disagrees with the VC-3 colour volume. The pictures say ")+
            (facts.color_volume ? "Rec.2020" : "Rec.709")+" and the MOV color tag doesn't. Export again from software that writes both.");
}

// ADHR repeats the coding unit's colour volume. Code 3 means the volume is declared elsewhere.
// Resolve writes it for P3, with the primaries in colr and BT.709 matrix coding.
bool dnx_volume_label(const Track& track,const PictureFacts& facts,unsigned volume) {
    return volume==facts.color_volume || (volume==3 && !facts.color_volume && facts.chroma!=PictureChroma::Rgb444 &&
           std::any_of(track.video_extensions.begin(),track.video_extensions.end(),
                       [](const Atom& atom){ return atom.type=="colr"; }));
}

void read_dnx_frames(const File& file,Track& track) {
    const auto height=uint32_t(track.height)<<16;
    if (track.dnx_ares_width) {
        constexpr auto labelled=1280u<<16,displayed=1707u<<16;
        require(track.display_width==labelled && track.display_height==height,
                "The Resolve 720p 100 track size must be 1280 by 720.");
        require(track.apertures.size()==3,"The Resolve 720p 100 track apertures are incomplete.");
        for (const auto name:{"clef","prof","enof"}) {
            const auto aperture=std::ranges::find(track.apertures,name,&Atom::type);
            require(aperture!=track.apertures.end() && !aperture->extended_size && !u32(aperture->data,0) &&
                    u32(aperture->data,4)==(std::string_view(name)=="enof" ? labelled : displayed) &&
                    u32(aperture->data,8)==height,"The Resolve 720p 100 track apertures differ from the supported labels.");
        }
    } else {
        require(dnx_display_width(track,track.display_width) && track.display_height==height,
                "DNx display raster must match the coded raster and pixel aspect.");
        for (const auto& aperture:track.apertures)
            require(dnx_display_width(track,u32(aperture.data,4)) && u32(aperture.data,8)==height,
                    "DNx track aperture must match the coded raster and pixel aspect.");
    }
    const auto codec=track.picture.codec;
    const bool hr=codec==PictureCodec::DnxHR;
    const auto& format=hr ? dnx_extension(track,"ADHR",24) : dnx_extension(track,"ARES",112);
    bool first=true;
    for (const auto packet:track.frames) {
        const auto facts=vc3::read_sample(file,packet,codec,track.width,track.height,track.field_type!=0);
        require(u32(format,hr ? 4 : 8)==facts.cid,"DNx MOV compression ID (CID) disagrees with the VC-3 coding unit.");
        require(!track.dnx_ares_width || !facts.display_width_label,"The Resolve 720p 100 coding-unit raster must be 960 by 720.");
        if (hr) {
            const auto code=u32(format,12);
            require(code>=1 && code<=3,"Invalid DNx ADHR depth.");
            const auto depth=6+2*code;
            if (depth!=facts.depth) {
                require(known_depth_label(track,facts,depth),"DNx ADHR depth disagrees with the VC-3 coding unit.");
                track.dnx_container_depth=uint8_t(depth);
            }
            const auto transform=facts.is_444() && facts.chroma!=PictureChroma::Rgb444 ? 1u : 0u;
            require(u32(format,8)==(facts.is_444() ? 2u : 0u) && u32(format,16)>>16==transform &&
                    dnx_volume_label(track,facts,u32(format,16)&0xffff) && !u32(format,20),
                    "DNx ADHR subsampling, colour transform, colour volume or alpha disagrees with the VC-3 coding unit.");
        }
        if (first) {
            track.picture=facts;
            require(vc3::supported_rate(facts,track.scale,track.delta),"Unsupported DNx frame rate.");
            check_dnx_color(track,facts);
            first=false;
        }
        require(facts.is_rgb()==track.picture.is_rgb(),
                "The DNx 4:4:4 pictures mix RGB and YCbCr. Export the file again with one color model.");
        require(facts==track.picture,"DNx coding-unit picture format or size changes between stored samples.");
    }

    // A known mislabeled writer has already matched by its exact compressor name.
    if (track.dnx_container_depth) return;
    const auto compressor=compressor_name(track);
    // Check explicit depth labels without relying on them for format detection.
    const auto native_label=std::to_string(track.picture.depth)+"-bit";
    for (const auto label: {std::string_view("8-bit"),std::string_view("10-bit"),std::string_view("12-bit")}) {
        if (compressor.find(label)!=std::string_view::npos)
            require(label==native_label,
                    "DNx compressor name bit depth disagrees with the VC-3 coding units.");
    }
}

// The version, vendor, quality and compressor fields only name the writer. The packets are what counts,
// and read_frames() checks every one. check_video_compatibility() compares the fields.
void check_cineform_description(Track& track) {
    const auto& b=track.description;
    require(b.size()>=86 && !u32(b,8) && !u16(b,12) && !u32(b,44) && u16(b,48)<=1 && b[50]<=31 &&
            (u16(b,82)==24 || u16(b,82)==32) && u16(b,84)==0xffff,
            "Unsupported CineForm video sample entry header.");
    track.width=u16(b,32);
    track.height=u16(b,34);
    // The transform needs whole blocks across. Rows are padded inside the picture. 4:2:2 needs a width that is
    // a multiple of 16, which cfhd::read_frames() checks.
    require(track.width>=64 && track.height>=64 && track.width<=8192 && track.height<=4320,"Unsupported CineForm raster.");
    require(track.width%8==0,"Unsupported CineForm raster. Use a width that is a multiple of 16.");
    track.picture.codec=PictureCodec::CineForm;
    track.picture.width=track.width;
    track.picture.height=track.height;
    bool terminator=false; // Older QuickTime writers end the entry with four zero bytes.
    track.video_extensions=atoms(b,86,b.size(),0,&terminator,false);
    allow(track.video_extensions," fiel pasp colr gama clap almo ");
    for (const auto& atom:track.video_extensions) {
        require(!atom.extended_size,"Unsupported extended CineForm sample-entry atom.");
        // How the picture was multiplied by its alpha: straight, or premultiplied with white or black.
        if (atom.type=="almo")
            require(atom.data.size()==4 && u32(atom.data,0)>=0x100 && u32(atom.data,0)<=0x102,"Invalid CineForm alpha mode.");
        if (atom.type=="gama") require(atom.data.size()==4 && u32(atom.data,0),"Invalid CineForm gama extension.");
        if (atom.type=="clap") check_clap(atom.data,track.width,track.height);
        if (atom.type=="fiel")
            require(atom.data==Bytes{1,0},"CineForm fiel must signal progressive scan.");
        if (atom.type=="pasp")
            require(atom.data.size()==8 && u32(atom.data,0) && u32(atom.data,0)==u32(atom.data,4),
                    "CineForm pixel aspect must be 1:1.");
        if (atom.type=="colr") {
            require(atom.data.size()==10 && tag(atom.data,0)=="nclc","Unsupported CineForm colour declaration. Use an nclc tag.");
        }
    }
}

// QuickTime ends the entry after one reserved byte, and Resolve can follow that with a reel name.
// Other writers pad it to 36 bytes.
size_t timecode_entry_size(const Bytes& entry) {
    const bool named=entry.size()>=42 && tag(entry,38)=="name" && u32(entry,34)==entry.size()-34;
    return entry.size()==34 || named ? 34 : 36;
}

// Adobe and GoPro give the timecode its own clock and round it: 2997/125 stands for 24000/1001.
// Returns the frame length on the track's clock, or zero when it isn't whole there.
uint32_t timecode_delta(uint32_t scale,uint32_t delta,uint32_t track_scale,uint32_t nominal_fps) {
    if (scale==track_scale) return delta;
    if (!scale || !delta || !nominal_fps) return 0;
    uint64_t rate=scale,frame=delta;
    if (uint64_t(delta)*nominal_fps*999==uint64_t(scale)*1000) {
        rate=uint64_t(nominal_fps)*1000;
        frame=1001;
    }
    const auto ticks=track_scale*frame;
    return ticks%rate || ticks/rate>UINT32_MAX ? 0 : uint32_t(ticks/rate);
}

void check_description(const Bytes& b, TrackIndex kind, Track& t) {
    require(b.size() >= 16 && u32(b,0) == b.size() && u16(b,14) == 1,
            "invalid sample description or data reference");
    auto codec = tag(b,4);
    if (kind == Video) {
        if (codec=="AVdn" || codec=="AVdh") {
            check_dnx_description(t);
            return;
        }
        if (codec=="CFHD") {
            check_cineform_description(t);
            return;
        }
        const bool coded=h26x::recognizes(codec);
        if (coded) require(b.size()>=86,"The picture description is truncated.");
        else prores::read_description(t);
        bool terminator=false;
        t.video_extensions = atoms(b,86,b.size(),0,&terminator);
        allow(t.video_extensions,codec=="avc1" ? " avcC fiel colr pasp clap gama mdcv clli btrt " :
              coded ? " hvcC fiel colr pasp clap gama mdcv clli btrt " :
                                         " fiel colr pasp clap gama mdcv clli glbl udta meta ");
        check_descriptive_atoms(t.video_extensions);
        for (auto& a : t.video_extensions) {
            if (a.type == "fiel") {
                if (a.data==Bytes{2,9} || a.data==Bytes{2,1}) t.field_type=1;
                else if (a.data==Bytes{2,14} || a.data==Bytes{2,6}) t.field_type=2;
                else require(a.data==Bytes{1,0},"Use a donor with progressive, top-field-first, or bottom-field-first ProRes.");
            }
            if (a.type == "pasp")
                require(a.data.size() == 8 && u32(a.data,0) && u32(a.data,4) &&
                        u32(a.data,0) <= INT32_MAX && u32(a.data,4) <= INT32_MAX,"invalid pasp pixel aspect");
            if (a.type == "colr") {
                const auto color_type=tag(a.data,0);
                const bool icc=(color_type=="prof" || color_type=="rICC") && a.data.size()>=132 &&
                    u32(a.data,4)==a.data.size()-4 && tag(a.data,40)=="acsp";
                require((a.data.size()==10 && color_type=="nclc") ||
                        (a.data.size()==11 && color_type=="nclx" && !(a.data[10]&0x7f)) || icc,
                        "unsupported color atom colr");
            }
            if (a.type == "clap") check_clap(a.data,u16(b,32),u16(b,34));
            if (a.type == "gama") require(a.data.size() == 4 && u32(a.data,0),"invalid gama");
            if (a.type == "mdcv") require(a.data.size() == 24,"invalid mdcv");
            if (a.type == "clli") require(a.data.size() == 4,"invalid clli");
            if (a.type == "glbl") {
                const auto& nested=a.data;
                require(nested.size()>=86 && u32(nested,0)==nested.size() && tag(nested,4)==codec &&
                        std::equal(b.begin()+32,b.begin()+50,nested.begin()+32) &&
                        u16(b,82)==u16(nested,82),"unsupported VideoToolbox global description");
                bool nested_terminator=false;
                const auto fields=atoms(nested,86,nested.size(),0,&nested_terminator);
                allow(fields," fiel colr pasp ");
                for (const auto& field:fields) {
                    auto outer=std::find_if(t.video_extensions.begin(),t.video_extensions.end(),
                                            [&](const Atom& candidate){return candidate.type==field.type;});
                    require(outer!=t.video_extensions.end() && outer->data==field.data,
                            "global description differs from video " + field.type);
                }
            }
        }
        if (coded) h26x::read_description(t);
    } else if (kind == Audio) {
        t.pcm=pcm_description(b,t.scale);
    } else {
        // Flag 4 permits negative timecode. The start value must still lie within one day.
        const auto entry_size=timecode_entry_size(b);
        require(codec=="tmcd" && b.size()>=entry_size && u32(b,16)==0 &&
                (u32(b,20)<=1 || u32(b,20)==4) && !b[33] &&
                (entry_size==34 || !u16(b,34)),
                "expected supported timecode description");
        t.drop_frame=u32(b,20)==1;
        t.nominal_fps=b[32];
        t.timecode_delta=timecode_delta(u32(b,24),u32(b,28),t.scale,t.nominal_fps);
        require(t.nominal_fps && t.timecode_delta,
                "Invalid timecode rate. Export with continuous timecode or use a master without a timecode track.");
        const auto nominal=(uint64_t(t.scale)+t.timecode_delta/2)/t.timecode_delta;
        const auto divisor=nominal/t.nominal_fps;
        require(divisor && nominal==uint64_t(t.nominal_fps)*divisor,
                "The timecode counter does not match its clock. Export with continuous timecode.");
        if (t.drop_frame)
            require((t.nominal_fps==30 || t.nominal_fps==60 || t.nominal_fps==120) &&
                    uint64_t(t.scale)*1001==uint64_t(t.timecode_delta)*nominal*1000,
                    "Drop-frame timecode requires 29.97, 59.94, or 119.88 fps.");
        auto extensions = atoms(b,entry_size,b.size());
        allow(extensions," name udta meta ");
        check_descriptive_atoms(extensions);
        for (const auto& extension : extensions)
            if (extension.type == "name")
                require(extension.data.size() >= 4 && u16(extension.data,0) == extension.data.size()-4,
                        "invalid timecode reel name");
    }
}

Atom& table(Atom& track) { return track.one("mdia").one("minf").one("stbl"); }

size_t header_extension(const Bytes& header,size_t short_size) {
    const auto version=u32(header,0)>>24;
    require(version<=1 && header.size()==short_size+12*version,"The movie has an unsupported timing header.");
    return 12*version;
}

uint64_t duration_at(const Bytes& header,size_t offset,size_t extension) {
    return extension ? u64(header,offset+8) : u32(header,offset);
}

uint32_t track_id(Atom& track) {
    const auto& header=track.one("tkhd").data;
    return u32(header,header_extension(header,84) ? 20 : 12);
}

uint32_t timecode_reference(Atom& track) {
    auto reference=std::find_if(track.children.begin(),track.children.end(),[](const Atom& atom) {
        return atom.type=="tref";
    });
    if (reference==track.children.end()) return 0;
    allow(reference->children," tmcd chap ");
    // QuickTime zeroes a reference when it removes the track it named.
    uint32_t timecode=0;
    for (const auto& link:reference->children) {
        require(link.data.size()==4 && (link.type=="tmcd" || !u32(link.data,0)),
                link.type=="tmcd" ? "unsupported timecode linkage" : "unsupported atom chap");
        if (link.type=="tmcd") timecode=u32(link.data,0);
    }
    return timecode;
}

// Accept the floor or ceiling of the finer duration on the coarser clock.
bool durations_match(uint64_t a,uint32_t a_scale,uint64_t b,uint32_t b_scale) {
    if (!a_scale || !b_scale) return false;
    const auto a_seconds=a/a_scale,b_seconds=b/b_scale;
    if (a_seconds>b_seconds) return durations_match(b,b_scale,a,a_scale);
    const auto a_fraction=(a%a_scale)*b_scale,b_fraction=(b%b_scale)*a_scale;
    const uint64_t tolerance=std::max(a_scale,b_scale);
    if (a_seconds==b_seconds)
        return std::max(a_fraction,b_fraction)-std::min(a_fraction,b_fraction)<tolerance;
    if (b_seconds-a_seconds!=1) return false;
    const auto remaining=uint64_t(a_scale)*b_scale-a_fraction;
    return remaining<tolerance && b_fraction<tolerance-remaining;
}

bool reaches(uint64_t time,uint32_t scale,uint64_t threshold,uint32_t threshold_scale) {
    const auto seconds=time/scale,threshold_seconds=threshold/threshold_scale;
    if (seconds!=threshold_seconds) return seconds>threshold_seconds;
    return (time%scale)*threshold_scale >= (threshold%threshold_scale)*scale;
}

void check_opaque_description(const Atom& entry) {
    require(entry.type!="enca" && entry.type!="encv" && entry.type!="encs" &&
            entry.type!="enct" && entry.type!="drmi" && entry.type!="drms",
            "Encrypted tracks cannot be copied. Export a self-contained master without encryption.");
    require(entry.data.size()>=8 && u16(entry.data,6)==1,
            "The track uses an external or unsupported media reference. Export a self-contained MOV.");
}

void read_edit(const Bytes& bytes,TrackIndex kind,Track& track) {
    auto list = atoms(bytes,0,bytes.size());
    require(list.size() == 1 && list.front().type == "elst", "unsupported edit list");
    const auto& entry = list.front().data;
    // FFmpeg's timecode edit also counts the time before the first reordered picture.
    // Its picture edit can be one tick short, which check_long_header() proves.
    const auto fits=[&](uint64_t shown) {
        return shown==track.display_duration || (kind==Timecode && shown>track.display_duration) ||
               (kind==Video && track.display_duration && shown==track.display_duration-1);
    };
    bool version0 = entry.size() == 20 && u32(entry,0) == 0 &&
                    fits(u32(entry,8)) && u32(entry,16) == 65536;
    bool version1 = entry.size() == 28 && u32(entry,0) == 0x01000000 &&
                    fits(u64(entry,8)) && u32(entry,24) == 65536;
    require((version0 || version1) && u32(entry,4) == 1,"unsupported nonidentity edit list");
    const auto first=version0 ? u32(entry,12) : u64(entry,16);
    require(first<=(version0 ? uint64_t(INT32_MAX) : uint64_t(INT64_MAX)) && (kind!=Timecode || !first),
            "unsupported nonidentity edit list");
    track.media_edit=true;
    track.media_start=first;
    track.edit_duration=version0 ? u32(entry,8) : u64(entry,8);
}

constexpr const char* wrong_length="The track sample timing differs from its declared duration.";

bool written_by_ffmpeg_812(const Atom& movie) {
    constexpr std::string_view name="Lavf62.12.102";
    const auto ends_with_name=[&](const Bytes& data,const Bytes& start) {
        return data.size()==start.size()+name.size() && std::equal(start.begin(),start.end(),data.begin()) &&
               std::equal(name.begin(),name.end(),data.begin()+std::ptrdiff_t(start.size()));
    };
    for (const auto& user:movie.children) {
        if (user.type!="udta") continue;
        for (const auto& entry:user.children) {
            if (entry.type=="\xa9swr" && ends_with_name(entry.data,{0,uint8_t(name.size()),0x55,0xc4})) return true;
            if (entry.type!="meta" || u32(entry.data,0)) continue;
            for (const auto& list:atoms(entry.data,4,entry.data.size(),0,nullptr,false)) {
                if (list.type!="ilst") continue;
                for (const auto& item:atoms(list.data,0,list.data.size(),0,nullptr,false))
                    if (item.type=="\xa9too" && ends_with_name(item.data,{0,0,0,uint8_t(16+name.size()),'d','a','t','a',0,0,0,1,0,0,0,0}))
                        return true;
            }
        }
    }
    return false;
}

// FFmpeg 8.1.2 takes the media header's length from the display times. For the start it uses the smallest offset among
// the pictures stored up to time zero instead of the first picture's, so one frame too many can be declared.
bool declares_extra_frame(const std::vector<int64_t>& offsets,int64_t first_time,uint32_t delta) {
    const auto first=offsets.front();
    auto smallest=first;
    for (size_t i=0;i<offsets.size() && int64_t(i)*delta<=first;++i) smallest=std::min(smallest,offsets[i]);
    return first==first_time && first-smallest==int64_t(delta);
}

// The frame table and track header come from other values, so a file that lost a frame doesn't fit. The edit list is
// right apart from its rounding, which this predicts to the tick.
void check_long_header(const Movie& movie) {
    const auto& picture=movie.tracks[Video];
    const auto& clock=movie.tracks[Timecode];
    const bool short_edit=picture.media_edit && picture.edit_duration!=picture.display_duration;
    if (!picture.overstated && !clock.overstated) {
        require(!short_edit,"unsupported nonidentity edit list");
        return;
    }
    require(picture.coded && picture.overstated==picture.delta && picture.media_edit && !picture.media_start &&
            (!clock.overstated || (clock.scale==picture.scale && clock.overstated==picture.overstated)) &&
            written_by_ffmpeg_812(movie.metadata),wrong_length);
    const auto shown=[&](uint64_t ticks) {
        return ticks/picture.scale*movie.movie_scale+(ticks%picture.scale*movie.movie_scale+picture.scale-1)/picture.scale;
    };
    require(declares_extra_frame(picture.coded->offsets,picture.coded->first_time,picture.delta) &&
            picture.display_duration==shown(picture.duration) &&
            picture.edit_duration==shown(picture.duration+picture.delta)-shown(picture.delta),wrong_length);
}

Track parse_track(Atom& track, TrackIndex kind, uint64_t movie_duration,
                  uint32_t movie_scale, const std::vector<Span>& media, bool mp4) {
    // QuickTime's load settings are a preloading hint.
    allow(track.children," tkhd tref edts mdia udta meta tapt load ");
    check_descriptive_atoms(track.children);
    const auto& tkhd = track.one("tkhd").data;
    const auto tkhd_extra=header_extension(tkhd,84);
    const auto display_duration=duration_at(tkhd,20,tkhd_extra);
    // Resolve rounds sound up to the next movie clock tick and the movie duration down.
    // Its AAC sound also keeps the padding in the last block. That track is copied with its own header.
    const uint64_t rounding=movie_duration>uint64_t(INT64_MAX)-movie_scale ? 0 : kind==Audio ? 1 : kind==Opaque ? movie_scale/4 : 0;
    if (display_duration>movie_duration+rounding) {
        const char* names[]{"picture","sound","timecode","extra"};
        throw std::runtime_error(std::string("The ")+names[kind]+" track runs past the end of the movie. "
                                 "Export the movie again so its tracks end together.");
    }
    // QuickTime defines the low four bits as enabled, in movie, in preview and in poster.
    require(!(u32(tkhd,0)&0x00fffff0u) &&
            (kind==Opaque || (!u16(tkhd,32+tkhd_extra) && (kind==Audio || !u16(tkhd,34+tkhd_extra)))),
            "unsupported track header");
    unity_matrix(tkhd,40+tkhd_extra);
    Track t;
    t.kind=kind;
    t.mp4=mp4;
    t.display_duration=display_duration;
    t.display_width = u32(tkhd,76+tkhd_extra);
    t.display_height = u32(tkhd,80+tkhd_extra);
    if (kind == Video)
        require(t.display_width && t.display_width <= INT32_MAX &&
                t.display_height && t.display_height <= INT32_MAX,"invalid tkhd display dimensions");
    else if (kind==Audio) // Resolve gives its timecode track the size of the picture.
        require(!t.display_width && !t.display_height,"unexpected nonvideo track dimensions");
    t.id = track_id(track);
    require(t.id != 0, "zero track ID");
    auto& mdia = track.one("mdia");
    allow(mdia.children," mdhd hdlr minf udta meta ");
    const auto& handler=mdia.one("hdlr").data;
    t.audio_handler=tag(handler,8)=="soun";
    if (t.audio_handler && handler.size()>24 && handler.size()<=280) {
        auto first=handler.begin()+24;
        if (*first==handler.size()-25) ++first;
        const auto end=std::find(first,handler.end(),0);
        if (std::all_of(first,end,[](uint8_t value) { return value>=32 && value<=126; }))
            t.handler_name.assign(first,end);
    }
    check_descriptive_atoms(mdia.children);
    const auto& mdhd = mdia.one("mdhd").data;
    const auto mdhd_extra=header_extension(mdhd,24);
    require(!(u32(mdhd,0)&0x00ffffffu),"The track timing header has unsupported flags.");
    t.scale = u32(mdhd,mdhd_extra ? 20 : 12);
    t.duration = duration_at(mdhd,16,mdhd_extra);
    require(t.scale && t.scale<=INT32_MAX && t.duration<=uint64_t(INT64_MAX),"The track uses an unsupported timescale or duration.");
    for (auto& a : track.children) {
        if (a.type == "edts" && kind!=Opaque) read_edit(a.data,kind,t);
        if (a.type != "tapt") continue;
        require(kind == Video,"tapt aperture requires video");
        t.apertures = atoms(a.data,0,a.data.size());
        require(!t.apertures.empty(),"empty tapt aperture");
        allow(t.apertures," clef prof enof ");
        for (const auto& aperture : t.apertures) {
            box(aperture.data,12);
            require(u32(aperture.data,4) && u32(aperture.data,4) <= INT32_MAX &&
                    u32(aperture.data,8) && u32(aperture.data,8) <= INT32_MAX,
                    "invalid tapt aperture dimensions");
        }
    }
    auto& minf = mdia.one("minf");
    if (kind == Video) {
        allow(minf.children," vmhd hdlr dinf stbl ");
        require(minf.one("vmhd").data.size() == 12, "invalid video media header");
    } else if (kind == Audio) {
        allow(minf.children," smhd hdlr dinf stbl ");
        box(minf.one("smhd").data,8);
    } else if (kind==Timecode) {
        allow(minf.children,mp4 ? " gmhd nmhd hdlr dinf stbl " : " gmhd hdlr dinf stbl ");
        if (!mp4 || std::ranges::find(minf.children,"nmhd",&Atom::type)==minf.children.end()) {
            auto& gmhd = minf.one("gmhd");
            allow(gmhd.children," gmin text tmcd ");
            auto& settings = gmhd.one("tmcd").data;
            auto tcmi = atoms(settings,0,settings.size());
            allow(tcmi," tcmi ");
            require(tcmi.size() == 1, "missing timecode media information");
        }
    } else {
        allow(minf.children," smhd nmhd gmhd hdlr dinf stbl ");
    }
    auto& dinf = minf.one("dinf");
    allow(dinf.children," dref ");
    const Bytes local{0,0,0,0,0,0,0,1,0,0,0,12,'u','r','l',' ',0,0,0,1};
    // QuickTime writes a self-contained alias where other writers use a self-contained URL.
    const Bytes local_alias{0,0,0,0,0,0,0,1,0,0,0,12,'a','l','i','s',0,0,0,1};
    const auto& reference=dinf.one("dref").data;
    require(reference==local || reference==local_alias, "external or unsupported data reference");
    auto& tbl = table(track);
    const auto& sd = tbl.one("stsd").data;
    const auto descriptions=u32(sd,4);
    require(u32(sd,0)==0 && descriptions && (kind==Opaque || descriptions==1),
            "The track has an unsupported sample description.");
    t.codec=tag(sd,12);
    if (kind==Opaque) {
        const auto entries=atoms(sd,8,sd.size(),0,nullptr,false);
        require(entries.size()==descriptions,"The track sample descriptions are incomplete.");
        for (const auto& entry:entries) check_opaque_description(entry);
    } else {
        t.description.assign(sd.begin()+8, sd.end());
        check_description(t.description,kind,t);
    }
    // The picture format is known only after the sample description is read.
    allow(tbl.children,kind==Opaque ? " stsd stts stsc stsz stco co64 stss ctts sdtp sgpd sbgp " :
                        t.coded ? " stsd stts stsc stsz stco co64 stss ctts sdtp cslg sgpd sbgp " :
                        kind==Video && !t.picture.is_prores() ? " stsd stts stsc stsz stco co64 stss ctts sdtp " :
                                      " stsd stts stsc stsz stco co64 stss ctts ");
    for (const auto& aperture:t.apertures)
        if (aperture.type=="enof" && !t.picture.is_dnx())
            require(u32(aperture.data,4)==(uint32_t(t.width)<<16) &&
                    u32(aperture.data,8)==(uint32_t(t.height)<<16),
                    "tapt enof differs from the coded raster");
    const auto& ts = tbl.one("stts").data;
    const auto timing_runs=u32(ts,4);
    require(!u32(ts,0) && timing_runs && ts.size()==8+uint64_t(timing_runs)*8,
            "The track sample timing table is incomplete.");
    t.delta=u32(ts,12);
    uint64_t sample_ticks=0;
    for (uint32_t i=0;i<timing_runs;++i) {
        const size_t offset=8+size_t(i)*8;
        const auto samples=u32(ts,offset), ticks=u32(ts,offset+4);
        const auto run_ticks=uint64_t(samples)*ticks;
        // AVFoundation can round just the duration of its last stored sample. That changes
        // the end of the track, while all decode and presentation starts stay on the frame grid.
        const bool rounded_tail=t.picture.codec==PictureCodec::H265 && !mp4 && timing_runs==2 &&
            i==1 && samples==1 && ticks>t.delta && uint64_t(ticks-t.delta)*1000<t.scale &&
            std::ranges::any_of(tbl.children,[](const Atom& atom) { return atom.type=="sgpd"; });
        require(kind==Opaque || ticks==t.delta || rounded_tail,
                "The track timing varies. Export at a constant frame or sample rate.");
        require(samples && (ticks || kind==Opaque) && samples<=UINT32_MAX-t.samples &&
                run_ticks<=t.duration-sample_ticks,"The track sample timing exceeds its declared duration.");
        t.samples+=samples;
        sample_ticks+=run_ticks;
    }
    if (t.coded || kind==Timecode) {
        t.overstated=t.duration-sample_ticks;
        t.duration=sample_ticks;
    }
    require(sample_ticks==t.duration,wrong_length);
    if (t.coded) {
        // Bounds the tables by the file's real size.
        uint64_t media_bytes=0;
        for (const auto span:media) media_bytes+=span.size;
        require(t.samples<=media_bytes/min_coded_sample,"invalid sample sizes");
        h26x::read_tables(tbl,t,!mp4);
    }
    require(kind==Opaque || (t.delta && t.media_start%t.delta==0),
            "The edit list cuts through a sample. Export with a frame-aligned start.");
    require(kind==Opaque || (t.media_start<t.duration &&
                             durations_match(t.duration-t.media_start,t.scale,display_duration,movie_scale)),
            "The track header duration differs from its sample timing. Export a new master with consistent timing.");
    if (kind==Video && t.media_edit) {
        const auto after_last_picture_start=t.duration-t.media_start-t.delta+1;
        require(reaches(t.edit_duration,movie_scale,after_last_picture_start,t.scale),
                "The picture edit list can hide trailing frames. Export a clip with no hidden trailing pictures.");
    }
    if (kind == Audio) require(t.delta == 1,"The PCM track needs one sample per tick at its sample rate.");
    if (kind == Timecode) {
        require(t.samples==1,"expected one timecode sample");
        // FFmpeg MOV clips larger stts deltas to a single tick.
        require(t.delta<=UINT32_MAX-480000u,
                "The stored timecode duration exceeds the supported range. Export with a lower timecode timescale.");
    }

    const auto& sz = tbl.one("stsz").data;
    uint32_t fixed = u32(sz,4);
    require(!u32(sz,0) && u32(sz,8) == t.samples &&
            sz.size() == 12 + (fixed ? 0 : uint64_t(t.samples) * 4), "invalid sample sizes");
    // QuickTime's own writers put 1 here for sound. The sample description then holds the size.
    if (kind == Audio && fixed == 1) fixed = uint32_t(t.pcm.frame_bytes());
    require(kind == Video || kind == Opaque || (kind == Audio && fixed == t.pcm.frame_bytes()) ||
            (kind == Timecode && fixed == 4), "unsupported sample size layout");
    const auto& sc = tbl.one("stsc").data;
    uint32_t runs = u32(sc,4);
    require(!u32(sc,0) && runs && sc.size() == 8 + uint64_t(runs)*12, "invalid chunk runs");
    auto offset = std::find_if(tbl.children.begin(),tbl.children.end(),
                              [](const Atom& a){return a.type == "co64" || a.type == "stco";});
    require(offset != tbl.children.end(), "missing chunk offsets");
    const size_t width = offset->type == "co64" ? 8 : 4;
    require(std::none_of(offset+1,tbl.children.end(),[](const Atom& a){
        return a.type == "co64" || a.type == "stco";
    }), "multiple chunk offset tables");
    const auto& co = offset->data;
    uint32_t chunks = u32(co,4);
    require(!u32(co,0) && chunks && co.size() == 8 + uint64_t(chunks)*width,
            "invalid chunk offsets");
    uint32_t prior = 0;
    for (uint32_t j = 0; j < runs; ++j) {
        size_t p = 8 + size_t(j)*12;
        uint32_t first = u32(sc,p);
        require((j || first == 1) && first > prior && first <= chunks &&
                u32(sc,p+4) && u32(sc,p+8) && u32(sc,p+8)<=descriptions, "invalid chunk run");
        prior = first;
    }
    uint32_t sample = 0, run = 0;
    uint64_t track_bytes = 0, media_bytes = 0;
    for (const auto span:media) media_bytes+=span.size;
    for (uint32_t j = 0; j < chunks; ++j) {
        if (run+1 < runs && u32(sc,8+size_t(run+1)*12) == j+1) ++run;
        uint32_t count = u32(sc,12+size_t(run)*12);
        require(count <= t.samples-sample, "excess chunk samples");
        size_t p = 8 + size_t(j)*width;
        uint64_t start = width == 8 ? u64(co,p) : u32(co,p);
        const auto box=std::find_if(media.begin(),media.end(),[start](Span span) {
            return start>=span.offset && start-span.offset<span.size;
        });
        require(box!=media.end(), "chunk outside mdat");
        const auto mdat=*box;
        uint64_t length = uint64_t(count)*fixed;
        require(length <= mdat.offset+mdat.size-start, "chunk exceeds mdat");
        // Reused fixed-size samples can claim billions of frames. Refuse before storing them.
        require(length <= media_bytes-track_bytes, "overlapping media chunks");
        if (kind==Video || (kind==Opaque && !fixed)) {
            length=0;
            for (uint32_t i = 0; i < count; ++i) {
                uint32_t size = fixed ? fixed : u32(sz,12+size_t(sample+i)*4);
                if (kind==Video) {
                    require(size >= (t.coded ? min_coded_sample : 36) && size <= std::min(max_video_sample,mdat.offset+mdat.size-start-length),
                            t.picture.is_dnx() ? "invalid DNx sample extent" : t.coded ? "invalid coded picture extent" :
                            t.picture.is_cineform() ? "invalid CineForm sample extent" : "invalid ProRes sample extent");
                    t.frames.push_back({start+length,size});
                } else require(size<=mdat.offset+mdat.size-start-length,"An untouched sample extends outside the media data.");
                length += size;
            }
        }
        require(length <= mdat.offset+mdat.size-start, "chunk exceeds mdat");
        require(length <= media_bytes-track_bytes, "overlapping media chunks");
        track_bytes += length;
        t.chunks.push_back({{start,length},sample,count});
        sample += count;
    }
    require(sample == t.samples, "chunk table does not cover samples");
    for (auto& a : tbl.children) {
        if (kind==Opaque) {
            if (a.type=="sbgp" || a.type=="sgpd") {
                const auto group=tag(a.data,4);
                require(group=="roll" || group=="prol",
                        "The untouched track contains unsupported sample groups. Export a self-contained MOV.");
            }
            continue;
        }
        if (t.coded) break; // read_tables() has checked them
        if (a.type=="sdtp") {
            // One value for every picture, with no dependency on others, stays true after a replacement.
            require(a.data.size()==4+uint64_t(t.samples) && !u32(a.data,0) && (a.data[4]>>4&3)!=1 &&
                    std::all_of(a.data.begin()+4,a.data.end(),[&](uint8_t value) { return value==a.data[4]; }),
                    "The picture dependency table is invalid or varies.");
            continue;
        }
        if (a.type=="ctts") {
            const auto entries=u32(a.data,4);
            require(kind==Video && (u32(a.data,0)==0 || u32(a.data,0)==0x01000000) &&
                    entries && a.data.size()==8+uint64_t(entries)*8,"The picture composition table is invalid.");
            uint64_t covered=0;
            for (uint32_t i=0;i<entries;++i) {
                const size_t p=8+size_t(i)*8;
                require(!u32(a.data,p+4),t.picture.is_dnx() ? "DNx picture display and decode times differ." :
                        t.picture.is_cineform() ? "CineForm picture display and decode times differ." :
                        "Picture display and decode times differ. Export constant-rate intraframe ProRes.");
                covered+=u32(a.data,p);
            }
            require(covered==t.samples,"The picture composition table does not cover every frame.");
            continue;
        }
        if (a.type != "stss") continue;
        require(kind == Video && !u32(a.data,0) && u32(a.data,4) == sample &&
                a.data.size() == 8 + uint64_t(sample)*4, "unsupported sync sample table");
        for (uint32_t i=0; i<sample; ++i)
            require(u32(a.data,8+size_t(i)*4) == i+1, t.picture.is_dnx() ? "all DNx samples must be sync" :
                    t.picture.is_cineform() ? "all CineForm samples must be sync" : "all ProRes samples must be sync");
    }
    return t;
}
}

uint32_t u32(const Bytes& b, size_t p) {
    require(p <= b.size() && b.size()-p >= 4, "truncated 32-bit field");
    return uint32_t(b[p])<<24 | uint32_t(b[p+1])<<16 | uint32_t(b[p+2])<<8 | b[p+3];
}
void append32(Bytes& b, uint32_t n) {
    for (int shift=24; shift>=0; shift-=8) b.push_back(uint8_t(n >> shift));
}
void append64(Bytes& b, uint64_t n) { append32(b,uint32_t(n>>32)); append32(b,uint32_t(n)); }

Atom& Atom::one(std::string_view name) {
    auto found = std::find_if(children.begin(),children.end(),[name](const Atom& a){return a.type == name;});
    require(found != children.end(), "missing atom " + std::string(name));
    return *found;
}
Bytes Atom::encode() const {
    const size_t overhead=(extended_size?16:8)+(zero_terminated?4:0);
    const size_t content_limit=max_metadata-overhead;
    require(data.size()<=content_limit, "metadata size limit");
    Bytes content = data;
    for (const auto& child : children) {
        auto bytes = child.encode();
        require(bytes.size()<=content_limit-content.size(), "metadata size limit");
        content.insert(content.end(),bytes.begin(),bytes.end());
    }
    if (zero_terminated) append32(content,0);
    Bytes result;
    append32(result,extended_size ? 1 : uint32_t(content.size()+8));
    result.insert(result.end(),type.begin(),type.end());
    if (extended_size) append64(result,content.size()+16);
    result.insert(result.end(),content.begin(),content.end());
    return result;
}

Movie::Movie(const File& input,const Callbacks& callbacks,MovieUse use,hotsplice_phase phase) : file(input) {
    if (mxf::detects(file)) {
#ifdef HOTSPLICE_MXF_WRITE
        load_mxf(callbacks,phase,use);
        require(use!=MovieUse::AudioDonor || tracks[Audio].id,"The donor has no supported linear PCM track. Export the patch as PCM audio.");
        return;
#else
        throw std::runtime_error("MXF is read-only. Use inspect or describe to inventory it.");
#endif
    }
    std::vector<Span> media;
    uint64_t metadata_bytes=0;
    bool mp4=false;
    for (uint64_t pos = 0; pos < file.size();) {
        auto head = file.read(pos,8);
        uint64_t size = u32(head,0);
        auto type = tag(head,4);
        size_t header = 8;
        if (size == 1) {
            size = u64(file.read(pos+8,8),0);
            header = 16;
        }
        if (size == 0 && header == 8 && (type == "wide" || type == "free"))
            size = file.size()-pos;
        require(size >= header && size <= file.size()-pos, "invalid top-level atom extent");
        if (type == "mdat") {
            // Resolve once wrote its timecode sample in a second media box.
            require(size > header && media.size()<max_media_boxes, "invalid media box");
            media.push_back({pos+header,size-header});
        } else if (type == "ftyp") {
            require(pos == 0 && size >= 16 && size <= 256 && header == 8, "unsupported QuickTime brand");
            ftyp = file.read(pos,size);
            mp4 = mp4_brand(tag(ftyp,8));
            // QuickTime's own writer leaves three empty brands after its name.
            require(mp4 || size == 20 || size == 32, "unsupported QuickTime brand");
            require(mp4 || (tag(ftyp,8) == "qt  " && tag(ftyp,16) == "qt  " &&
                    std::all_of(ftyp.begin()+20,ftyp.end(),[](uint8_t byte) { return !byte; })), "expected QuickTime MOV");
        } else if (type == "uuid" && mp4) {
            constexpr uint8_t adobe_xmp[]{0xbe,0x7a,0xcf,0xcb,0x97,0xa9,0x42,0xe8,0x9c,0x71,0x99,0x94,0x91,0xe3,0xaf,0xac};
            require(header==8 && size>=24 && size<=max_metadata-metadata_bytes && xmp.empty(),"invalid uuid extent");
            metadata_bytes+=size;
            xmp=file.read(pos,size);
            // Others can hold offsets or signatures that a replacement would break, such as Content Credentials.
            require(std::equal(std::begin(adobe_xmp),std::end(adobe_xmp),xmp.begin()+8),
                    "This MP4 holds private data, such as Content Credentials, that a replacement could make wrong. Export it again without that data.");
        } else if (type == "moov" || type == "meta") {
            require(size <= max_metadata-metadata_bytes, "metadata size limit");
            metadata_bytes+=size;
            if (type == "moov") {
                require(metadata.type.empty() && header == 8, "invalid moov extent");
                faststart=media.empty();
                auto bytes = file.read(pos,size);
                metadata = std::move(atoms(bytes,0,bytes.size()).front());
            } else {
                require(file_meta.empty(),"invalid file metadata extent");
                file_meta=file.read(pos,size);
                check_meta(Bytes(file_meta.begin()+header,file_meta.end()));
            }
        } else {
            require(type != "moof" && type != "styp" && type != "sidx",
                    "This is a fragmented movie. Export it again as a standard MOV or MP4.");
            require(type == "wide" || type == "free" || type == "skip", "unsupported top-level atom " + printable(type));
        }
        pos += size;
    }
    // A movie from before the ftyp box has no brand. Its index still has to be QuickTime.
    require(!media.empty() && !metadata.type.empty(), "missing movie atoms");
    allow(metadata.children,mp4 ? " mvhd trak udta meta iods " : " mvhd trak udta meta ",true);
    require(std::count_if(metadata.children.begin(),metadata.children.end(),[](const Atom& atom) {
        return atom.type=="trak";
    })<=max_tracks,"The movie has more than 1000 tracks. Export a master with fewer tracks.");
    check_descriptive_atoms(metadata.children);
    const auto& header = metadata.one("mvhd").data;
    const auto mvhd_extra=header_extension(header,100);
    unity_matrix(header,36+mvhd_extra);
    movie_scale = u32(header,mvhd_extra ? 20 : 12);
    const auto duration=duration_at(header,16,mvhd_extra);
    require(!(u32(header,0)&0x00ffffffu) && movie_scale && movie_scale<=INT32_MAX && duration &&
            duration<=uint64_t(INT64_MAX) && u32(header,20+mvhd_extra)==65536,"unsupported movie timing");
    uint32_t requested_timecode=0;
    for (auto& atom:metadata.children) {
        if (atom.type=="trak" && track_type(atom)==Video) {
            check_picture_entry(atom,mp4);
            requested_timecode=timecode_reference(atom);
            break;
        }
    }
    std::vector<uint32_t> links(3);
    std::vector<uint32_t> timecode_ids;
    for (auto& a : metadata.children) {
        if (a.type != "trak") continue;
        auto kind = track_type(a);
        if (kind==Timecode) {
            const auto id=track_id(a);
            timecode_ids.push_back(id);
            if ((requested_timecode && id!=requested_timecode) || tracks[Timecode].id) kind=Opaque;
        }
        size_t index=kind;
        if (kind==Opaque || tracks[kind].id) {
            require(kind==Audio || kind==Opaque,"The file has more than one picture or primary timecode track.");
            index=tracks.size();
            tracks.emplace_back();
            links.push_back(0);
        }
        auto parsed=parse_track(a,kind,duration,movie_scale,media,mp4);
        require(std::none_of(tracks.begin(),tracks.end(),[&](const Track& track) {
            return track.id==parsed.id;
        }),"duplicate track ID");
        tracks[index]=std::move(parsed);
        track_order.push_back(index);
        if (kind!=Opaque) links[index]=timecode_reference(a);
        require(kind!=Timecode || !links[index],"unsupported timecode linkage");
    }
    check_long_header(*this);
    auto& v = tracks[Video];
    const auto& t = tracks[Timecode];
    if (use==MovieUse::AudioDonor) {
        require(!v.picture.is_cineform(),"A CineForm MOV is unqualified as a PCM donor. Export the patch as PCM audio.");
        require(!v.coded,"An H.264 or H.265 movie is unqualified as a PCM donor. Export the patch as PCM audio.");
        require(!v.picture.is_dnx(),"A DNx MOV is unqualified as a PCM donor. Export the patch as PCM audio.");
        require(tracks[Audio].id,"The donor has no supported linear PCM track. Export the patch as PCM audio.");
    } else if (use==MovieUse::Inspect)
        require(v.id || tracks[Audio].id,"The MOV has no supported picture or PCM track.");
    else require(v.id,"The file has no picture track. Choose a MOV with ProRes video.");
    require(!links[Video] || links[Video]==t.id,"expected linked video timecode");
    linked_timecode=links[Video]!=0;
    if (t.id) {
        timecode = u32(file.read(t.chunks.front().bytes.offset,4),0);
        auto day=uint32_t(t.nominal_fps)*86400;
        if (t.drop_frame) day-=uint32_t(t.nominal_fps/15)*(1440-144);
        // A coarse movie clock may end inside the final timecode frame.
        const auto whole_ticks=(t.display_duration/movie_scale)*t.scale;
        const auto partial_ticks=((t.display_duration%movie_scale)*t.scale+movie_scale-1)/movie_scale;
        const auto visible=(whole_ticks+partial_ticks+t.timecode_delta-1)/t.timecode_delta;
        timecode_frames=std::min({uint64_t(v.visible_samples()),t.duration/t.timecode_delta,visible});
        require(timecode<day && (!linked_timecode || !matches_picture_clock(v,t) || uint64_t(timecode)+timecode_frames<=day),
                "Timecode crosses midnight. Use a master with timecode that stays within one day.");
    }
    for (size_t i=0;i<tracks.size();++i) {
        if (tracks[i].kind!=Audio) continue;
        require(!links[i] || std::find(timecode_ids.begin(),timecode_ids.end(),links[i])!=timecode_ids.end(),
                "expected linked PCM timecode");
    }
    std::vector<Span> spans;
    for (const auto& track : tracks)
        for (const auto& chunk : track.chunks) spans.push_back(chunk.bytes);
    std::sort(spans.begin(),spans.end(),[](Span lhs,Span rhs){ return lhs.offset < rhs.offset; });
    for (size_t i=1;i<spans.size();++i)
        require(spans[i-1].offset+spans[i-1].size <= spans[i].offset, "overlapping media chunks");
    if (v.picture.is_dnx()) read_dnx_frames(file,v);
    else if (v.picture.is_cineform()) {
        const auto coded=[&](uint32_t width,uint32_t height) {
            return width==(uint32_t(v.width)<<16) && height==(uint32_t(v.height)<<16);
        };
        require(coded(v.display_width,v.display_height) &&
                std::all_of(v.apertures.begin(),v.apertures.end(),[&](const Atom& aperture) {
                    return coded(u32(aperture.data,4),u32(aperture.data,8));
                }),"CineForm requires the coded display raster and matching track apertures.");
        cfhd::read_frames(file,v,callbacks,phase);
    } else if (v.coded) h26x::read_pictures(file,v,callbacks,phase);
    else if (v.id) prores::read_frames(file,v);
}

bool is_numeric_color(const Bytes& data) {
    return data.size()>=10 && (tag(data,0)=="nclc" || tag(data,0)=="nclx");
}

namespace {
std::string_view camera_field(std::string_view key) {
    for (std::string_view prefix : {"com.apple.quicktime.","com.apple.proapps."})
        if (key.starts_with(prefix)) key.remove_prefix(prefix.size());
    using Field = std::pair<std::string_view,std::string_view>;
    static constexpr Field fields[]{
        {"make","camera_make"}, {"manu","camera_make"}, {"\xa9" "mak","camera_make"},
        {"model","camera_model"}, {"modl","camera_model"}, {"\xa9" "mod","camera_model"},
        {"\xa9" "mdl","camera_model"}, {"camera.identifier","camera_identifier"},
        {"camera.lens_model","lens"}, {"lens","lens"}, {"lens_model","lens"},
        {"reel","reel"}, {"reel_name","reel"}, {"scene","scene"}, {"scen","scene"},
        {"take","take"}, {"vendor","vendor"}, {"vndr","vendor"},
        {"log_gamut","log_gamut"}, {"camera.log_gamut","log_gamut"},
        {"color_space","color_space_tag"}, {"camera.log","log_gamut"},
        {"dolby_vision","dolby_vision"}, {"dolby_vision_profile","dolby_vision"}};
    const auto found=std::find_if(std::begin(fields),std::end(fields),
        [key](const Field& entry) { return entry.first==key; });
    return found==std::end(fields) ? std::string_view{} : found->second;
}

bool hidden(int32_t value) {
    return value<32 || (value>=127 && value<=159) || value==0x061c || (value>=0x200b && value<=0x200f) ||
           (value>=0x2028 && value<=0x202e) || (value>=0x2060 && value<=0x206f) || value==0xfeff;
}

std::string preview_text(std::span<const uint8_t> bytes) {
    // Clip text can be arbitrary. Suppress non-printing control and direction
    // marks so metadata cannot impersonate another line of the preview.
    if (bytes.empty()) return "present (empty)";
    if (bytes.size()>120) return "present (value exceeds preview length)";
    auto* cursor=bytes.data();
    const auto* end=cursor+bytes.size();
    while (cursor<end) {
        int32_t value=0;
        if (av_utf8_decode(&value,&cursor,end,0)<0 || hidden(value))
            return "present (non-displayable text)";
    }
    return {bytes.begin(),bytes.end()};
}

void add_tag(ClipTags& tags,std::string_view field,std::string value) {
    if (field.empty()) return;
    size_t count=0;
    for (const auto& [key,previous]:tags) {
        if (key!=field) continue;
        if (previous==value) return;
        ++count;
    }
    if (count<2) tags.emplace_back(field,std::move(value));
    else if (count==2) tags.emplace_back(field,"additional values present");
}

void inline_tags(ClipTags& tags,const Bytes& bytes) {
    const auto fields=atoms(bytes,u32(bytes,0)==0 ? 4 : 0,bytes.size(),0,nullptr,false);
    const Atom* keys=nullptr;
    const Atom* items=nullptr;
    bool indexed=false;
    for (const auto& field:fields) {
        if (field.type=="hdlr") indexed=tag(field.data,8)=="mdta";
        if (field.type=="keys") keys=&field;
        if (field.type=="ilst") items=&field;
    }
    std::vector<Atom> names;
    if (indexed && keys) names=atoms(keys->data,8,keys->data.size(),0,nullptr,false);
    if (!items) return;
    for (const auto& item:atoms(items->data,0,items->data.size(),0,nullptr,false)) {
        auto key=std::string_view(item.type);
        if (indexed) {
            const auto index=u32(Bytes(item.type.begin(),item.type.end()),0);
            if (!index || index>names.size() || names[index-1].type!="mdta") continue;
            const auto& name=names[index-1].data;
            if (name.empty()) continue;
            key={reinterpret_cast<const char*>(name.data()),name.size()};
        }
        const auto field=camera_field(key);
        if (field.empty()) continue;
        for (const auto& value:atoms(item.data,0,item.data.size(),0,nullptr,false)) {
            if (value.type!="data") continue;
            const auto encoding=u32(value.data,0);
            const auto payload=std::span(value.data).subspan(8);
            if (encoding==1) add_tag(tags,field,preview_text(payload));
            else if ((encoding==21 || encoding==22) && !payload.empty() && payload.size()<=8) {
                uint64_t number=(encoding==21 && (payload.front()&128)) ? UINT64_MAX : 0;
                for (auto byte:payload) number=(number<<8)|byte;
                add_tag(tags,field,encoding==21 ? std::to_string(std::bit_cast<int64_t>(number)) :
                                                  std::to_string(number));
            } else add_tag(tags,field,"present (opaque value)");
        }
    }
}

void descriptive_tags(ClipTags& tags,const std::vector<Atom>& fields) {
    for (const auto& field:fields) {
        if (field.type=="meta") inline_tags(tags,field.data);
        else if (field.type=="udta") {
            for (const auto& entry:field.children) {
                if (entry.type=="meta") inline_tags(tags,entry.data);
                else {
                    const auto key=camera_field(entry.type);
                    if (key.empty()) continue;
                    auto text=std::span(entry.data);
                    if (text.size()>=4 && u16(entry.data,0)==text.size()-4) text=text.subspan(4);
                    add_tag(tags,key,preview_text(text));
                }
            }
        } else if (field.type=="trak" || field.type=="mdia") descriptive_tags(tags,field.children);
    }
}
}

std::string terminal_text(const std::string& text) {
    std::string result;
    const auto* cursor=reinterpret_cast<const uint8_t*>(text.data());
    const auto* end=cursor+text.size();
    while (cursor<end) {
        const auto* first=cursor;
        int32_t value=0;
        const bool valid=av_utf8_decode(&value,&cursor,end,0)>=0;
        if (valid && !hidden(value)) result.append(first,cursor);
        else result+="\xef\xbf\xbd";
    }
    return result;
}

ClipTags clip_tags(const Movie& movie) {
    ClipTags tags;
    if (!movie.file_meta.empty()) {
        const auto header=u32(movie.file_meta,0)==1 ? 16u : 8u;
        inline_tags(tags,Bytes(movie.file_meta.begin()+header,movie.file_meta.end()));
    }
    descriptive_tags(tags,movie.metadata.children);
    descriptive_tags(tags,movie.tracks[Video].video_extensions);
    const auto& timecode=movie.tracks[Timecode].description;
    if (timecode.size()>36) {
        for (const auto& field:atoms(timecode,timecode_entry_size(timecode),timecode.size()))
            if (field.type=="name") add_tag(tags,"timecode_reel",preview_text(std::span(field.data).subspan(4)));
    }
    return tags;
}

#ifdef HOTSPLICE_MXF_WRITE
void Movie::load_mxf(const Callbacks& callbacks,hotsplice_phase phase,MovieUse use) {
    auto document=mxf::read_document(file,callbacks,phase,use==MovieUse::AudioMaster);
    const std::string_view wrapper=document->clip_wrapped ? "MXF OP-Atom" : "MXF OP1a";
    uint32_t id=0;
    const auto add=[&](Track track,size_t index) {
        track.id=++id;
        track.wrapper=wrapper;
        if (index==tracks.size()) tracks.emplace_back();
        tracks[index]=std::move(track);
        track_order.push_back(index);
    };
    add(std::move(document->video),Video);
    for (auto& sound:document->sounds) {
        const bool first=sound.track.kind==Audio && !tracks[Audio].id;
        add(std::move(sound.track),first ? size_t(Audio) : tracks.size());
    }
    timecode_problem=document->facts.timecode_problem;
    if (document->clock.nominal_fps) {
        add(document->clock,Timecode);
        timecode=document->timecode;
        timecode_frames=document->timecode_frames;
        linked_timecode=true;
    }
    for (const auto& track:document->retained) add(track,tracks.size());
    movie_scale=tracks[Video].scale;
    mxf=std::move(document);
}
#endif

bool matches_picture_clock(const Track& video,const Track& timecode) {
    return timecode.id &&
           timecode.nominal_fps==(uint64_t(timecode.scale)+timecode.timecode_delta/2)/timecode.timecode_delta &&
           uint64_t(video.delta)*timecode.scale==uint64_t(timecode.timecode_delta)*video.scale;
}

namespace {
const Atom* find_extension(const Track& track,std::string_view type) {
    const auto found=std::find_if(track.video_extensions.begin(),track.video_extensions.end(),
                                  [&](const Atom& atom) { return atom.type==type; });
    return found==track.video_extensions.end() ? nullptr : &*found;
}

// The three H.273 codes in a colr atom or ProRes frame header, in file order.
constexpr const char* color_settings[]{"color primaries","transfer function","color matrix"};

}

std::string color_code_name(size_t setting,unsigned code) {
    if (code==1) return "Rec.709";
    if (code==2) return "unspecified";
    if (code==5) return "Rec.601 625-line";
    if (code==6) return "Rec.601 525-line";
    if (code==9 && setting!=1) return "Rec.2020";
    if (setting==0 && code==11) return "DCI-P3";
    if (setting==0 && code==12) return "P3-D65";
    if (setting==1 && code==16) return "PQ";
    if (setting==1 && code==18) return "HLG";
    return "code "+std::to_string(code);
}

namespace {
void check_color_code(size_t setting,unsigned master,unsigned donor,const std::string& where) {
    if (master==donor) return;
    const std::string name=color_settings[setting],wanted=color_code_name(setting,master);
    throw ColorMismatch("The "+name+where+(setting ? " differs" : " differ")+". The master has "+wanted+" and the fix has "+
                        color_code_name(setting,donor)+". Set the "+name+" to "+wanted+" and export the fix again.");
}

// Every color and HDR value stays as the master has it, so the fix must declare the same ones.
void check_color_settings(const Track& master,const Track& donor) {
    const auto* wanted=find_extension(master,"colr");
    const auto* actual=find_extension(donor,"colr");
    if (!wanted!=!actual)
        throw ColorMismatch(wanted ?
            "The fix has no color tag. Turn on color tags with the master's color settings and export the fix again." :
            "The master has no color tag and the fix has one. Turn off color tags and export the fix again.");
    if (wanted && (!is_numeric_color(wanted->data) || !is_numeric_color(actual->data))) {
        if (wanted->data!=actual->data)
            throw ColorMismatch("The embedded ICC color profile differs. Embed the master's profile and export the fix again.");
    } else if (wanted) {
        for (size_t setting=0;setting<3;++setting)
            check_color_code(setting,u16(wanted->data,4+2*setting),u16(actual->data,4+2*setting),"");
        const auto range=[](const Atom& atom) -> std::string {
            if (atom.data.size()!=11) return "not present";
            return atom.data[10]&128 ? "full" : "video";
        };
        if (range(*wanted)!=range(*actual))
            throw ColorMismatch("Color range differs (master "+range(*wanted)+", donor "+range(*actual)+
                                "). Match the master's data range and export the fix again.");
        if (wanted->data!=actual->data)
            throw ColorMismatch("The color tag type differs. Export the fix with the same software as the master.");
    }
    const auto check=[&](const char* type,const std::string& setting,auto describe) {
        const auto* expected=find_extension(master,type);
        const auto* found=find_extension(donor,type);
        if (!expected && !found) return;
        if (!expected)
            throw ColorMismatch("The fix has "+setting+" and the master has none. Turn that setting off and export the fix again.");
        const auto value=describe(*expected);
        if (!found)
            throw ColorMismatch("The fix has no "+setting+". Set it to "+value+" and export the fix again.");
        if (expected->data!=found->data)
            throw ColorMismatch("The "+setting+" differs. The master has "+value+" and the fix has "+describe(*found)+
                                ". Use the master's values and export the fix again.");
    };
    check("mdcv","HDR mastering display setting",mastering_display_name);
    check("clli","HDR content light level setting",light_level_name);
    check("gama","gamma setting",[](const Atom& atom) {
        std::ostringstream value;
        value<<std::fixed<<std::setprecision(3)<<u32(atom.data,0)/65536.0;
        return value.str();
    });
}
}

std::string light_level_name(const Atom& clli) {
    return "MaxCLL "+std::to_string(u16(clli.data,0))+" and MaxFALL "+std::to_string(u16(clli.data,2));
}

std::string mastering_display_name(const Atom& mdcv) {
    // Green, blue and red primaries, then white, in units of 0.00002. Luminance is in 0.0001 nits.
    struct Gamut { const char* name; std::array<uint16_t,8> points; };
    constexpr Gamut gamuts[]{{"Rec.709",{15000,30000,7500,3000,32000,16500,15635,16450}},
                             {"P3-D65",{13250,34500,7500,3000,34000,16000,15635,16450}},
                             {"Rec.2020",{8500,39850,6550,2300,35400,14600,15635,16450}}};
    std::array<uint16_t,8> points;
    for (size_t i=0;i<points.size();++i) points[i]=u16(mdcv.data,2*i);
    const auto gamut=std::find_if(std::begin(gamuts),std::end(gamuts),[&](const Gamut& entry) { return entry.points==points; });
    std::ostringstream name;
    if (gamut!=std::end(gamuts)) name<<gamut->name;
    else {
        name<<"custom primaries";
        for (const auto point:points) name<<' '<<point/50000.0;
    }
    name<<std::setprecision(8)<<", "<<u32(mdcv.data,16)/10000.0<<" nits maximum, "
        <<u32(mdcv.data,20)/10000.0<<" nits minimum";
    return name.str();
}

// Decoders and file labels can look the same for both, so the wrong model would only show on screen.
static void check_color_model(const Track& master,const Track& donor) {
    if (!master.picture.is_dnx() || !master.picture.is_444() || !donor.picture.is_444() ||
        master.picture.is_rgb()==donor.picture.is_rgb()) return;
    const auto model=[](const Track& track) { return std::string(track.picture.is_rgb() ? "RGB" : "YCbCr"); };
    throw ColorMismatch("The 4:4:4 color model differs. The master has "+model(master)+" pictures and the fix has "+
                        model(donor)+" pictures. Export the fix again as "+model(master)+" 4:4:4.");
}

void check_video_compatibility(const Movie& master,const Movie& donor) {
    const auto& m = master.tracks[Video];
    const auto& d = donor.tracks[Video];
    if (bool(master.mxf)!=bool(donor.mxf) || m.mp4!=d.mp4)
        throw CompatibilityFailure("container_mismatch","The master and fix use different containers. Export the fix in the master's container.");
    if (m.picture.codec!=d.picture.codec)
        throw CompatibilityFailure("picture_codec_mismatch","The master and donor picture codec mappings differ.");
    if (uint64_t(m.delta)*d.scale!=uint64_t(d.delta)*m.scale)
        throw CompatibilityFailure("picture_rate_mismatch",m.picture.is_dnx() ?
                                   "incompatible DNx video timing" : m.picture.is_cineform() ?
                                   "incompatible CineForm video timing" : m.coded ?
                                   "incompatible coded video timing" : "incompatible ProRes video timing");
    if (master.mxf) {
        if (m.wrapper!=d.wrapper)
            throw CompatibilityFailure("container_mismatch","The MXF wrapping differs. Export the fix with the master settings.");
        if (m.width!=d.width || m.height!=d.height)
            throw CompatibilityFailure("picture_geometry_mismatch","The MXF picture size differs. Match the master.");
        check_color_model(m,d);
        if (m.codec!=d.codec || m.picture!=d.picture || m.prores_format!=d.prores_format)
            throw CompatibilityFailure("picture_bitstream_mismatch","The MXF picture profile, scan, depth, colour or sample size differs. Match the master.");
        if (m.description!=d.description)
            throw CompatibilityFailure("picture_description_mismatch",
                                       mxf::descriptor_difference(m.description,d.description)+" Export the fix with the master settings and writer.");
        if (m.picture.codec==PictureCodec::AvcIntra && m.coded->syntax.name!=d.coded->syntax.name)
            throw CompatibilityFailure("picture_bitstream_mismatch","The AVC-Intra classes differ. Export the fix with the master's class.");
        if (m.coded && m.coded->syntax.decoder_settings!=d.coded->syntax.decoder_settings)
            throw CompatibilityFailure("picture_configuration_mismatch","The "+std::string(m.coded->syntax.name)+
                                       " encoder settings stored in the pictures differ. Export the fix with the master's encoder and settings.");
        return;
    }
    if (m.picture.is_dnx()) {
        check_color_model(m,d);
        // A different color volume also changes the coding units, so name the setting first.
        if (m.picture.cid==d.picture.cid) check_color_settings(m,d);
        if (m.picture!=d.picture)
            throw CompatibilityFailure("picture_bitstream_mismatch","DNx compression ID (CID), raster, scan, depth, color format or sample size differs.");
        if (m.description!=d.description)
            throw CompatibilityFailure("picture_description_mismatch","DNx sample entries differ. Match the export settings and writer.");
        if (m.display_width!=d.display_width || m.display_height!=d.display_height)
            throw CompatibilityFailure("picture_geometry_mismatch","DNx track display dimensions differ.");
        if (m.apertures.size()!=d.apertures.size() ||
            !std::equal(m.apertures.begin(),m.apertures.end(),d.apertures.begin(),[](const Atom& lhs,const Atom& rhs) {
                return lhs.type==rhs.type && lhs.data==rhs.data && lhs.extended_size==rhs.extended_size;
            }))
            throw CompatibilityFailure("picture_geometry_mismatch","DNx track aperture metadata differs.");
        return;
    }
    if (m.picture.is_cineform()) {
        if (m.picture!=d.picture || m.cineform.sdk!=d.cineform.sdk || m.cineform.ffmpeg_qualities!=d.cineform.ffmpeg_qualities ||
            m.cineform.sdk_quality!=d.cineform.sdk_quality)
            throw CompatibilityFailure("picture_bitstream_mismatch",
                                       "CineForm pixel format or quality differs. Match export settings.");
        if (m.cineform!=d.cineform)
            throw CompatibilityFailure("picture_bitstream_mismatch",
                                       "The color settings stored inside the CineForm pictures differ. Match export settings.");
        // Resolve leaves random bytes after the compressor name, so two of its exports never match there.
        const auto entry=[](Bytes bytes) {
            std::fill(bytes.begin()+51+bytes.at(50),bytes.begin()+82,uint8_t{0});
            return bytes;
        };
        if (entry(m.description)!=entry(d.description))
            throw CompatibilityFailure("picture_description_mismatch",
                                       "CineForm sample entries differ. Match export settings and writer.");
        return;
    }
    if (m.coded) {
        h26x::check_compatible(m,d);
        check_color_settings(m,d);
        for (const auto field:{"fiel","pasp","clap"}) {
            const auto *wanted=find_extension(m,field),*actual=find_extension(d,field);
            if (!wanted!=!actual || (wanted && wanted->data!=actual->data))
                throw CompatibilityFailure("picture_metadata_mismatch","The picture setting "+std::string(field)+" differs.");
        }
        if (m.display_width!=d.display_width || m.display_height!=d.display_height ||
            !std::equal(m.apertures.begin(),m.apertures.end(),d.apertures.begin(),d.apertures.end(),[](const Atom& lhs,const Atom& rhs) {
                return lhs.type==rhs.type && lhs.data==rhs.data;
            }))
            throw CompatibilityFailure("picture_geometry_mismatch","The display size differs.");
        return;
    }
    if (!prores::compatible_header(m,d))
        throw CompatibilityFailure("picture_description_mismatch","incompatible ProRes video description header");
    const auto compare = [](const std::vector<Atom>& lhs,const std::vector<Atom>& rhs,
                            std::string_view field,std::string_view prefix) {
        auto a = std::find_if(lhs.begin(),lhs.end(),[&](const Atom& item){return item.type == field;});
        auto b = std::find_if(rhs.begin(),rhs.end(),[&](const Atom& item){return item.type == field;});
        if ((a==lhs.end())!=(b==rhs.end()) || (a!=lhs.end() && a->data!=b->data))
            throw CompatibilityFailure("picture_metadata_mismatch",
                                       "incompatible ProRes video field "+std::string(prefix)+std::string(field)+".");
    };
    check_color_settings(m,d);
    for (auto field : {"fiel","pasp","clap","glbl"})
        compare(m.video_extensions,d.video_extensions,field,"");
    if (m.display_width!=d.display_width || m.display_height!=d.display_height)
        throw CompatibilityFailure("picture_geometry_mismatch","incompatible ProRes tkhd display dimensions");
    for (auto field : {"clef","prof","enof"}) compare(m.apertures,d.apertures,field,"tapt/");
    for (size_t setting=0;setting<3;++setting)
        check_color_code(setting,m.prores_format[setting+1],d.prores_format[setting+1]," inside the ProRes pictures");
    if (m.prores_format!=d.prores_format)
        throw CompatibilityFailure("picture_bitstream_mismatch","incompatible ProRes bitstream color or format. Match the master's encoded color and picture settings.");
}

namespace {
void write_length(Bytes& header,size_t at,bool wide,uint64_t length) {
    for (size_t i=wide ? 8 : 4;i--;length>>=8) header.at(at+i)=uint8_t(length);
}

// States the lengths that the frame table gives, without FFmpeg 8.1.2's extra frame.
void correct_lengths(Atom& track,const Track& entry) {
    auto& media=track.one("mdia").one("mdhd").data;
    const bool wide=header_extension(media,24)!=0;
    write_length(media,wide ? 24 : 16,wide,entry.duration);
    if (entry.kind!=Video) return;
    auto& edits=track.one("edts").data;
    const auto entry_size=atoms(edits,0,edits.size()).front().data.size();
    write_length(edits,edits.size()-entry_size+8,entry_size==28,entry.display_duration);
}
}

Atom Movie::mapped_metadata(const std::vector<std::vector<uint64_t>>& offsets,
                            const std::vector<uint32_t>& video_sizes,const h26x::Timing* timing) const {
    Atom result = metadata;
    const auto& video=tracks[Video];
    // New first pictures can take away the only order that explains the extra frame.
    const bool corrected=timing && video.overstated && !declares_extra_frame(timing->offsets,video.coded->first_time,video.delta);
    for (auto& track : result.children) {
        if (track.type != "trak") continue;
        auto id=track_id(track);
        auto entry=std::find_if(tracks.begin(),tracks.end(),[&](const Track& item){return item.id==id;});
        require(entry!=tracks.end(),"missing track mapping");
        const auto& mapped=offsets.at(size_t(entry-tracks.begin()));
        auto& tbl = table(track);
        if (corrected && (entry->kind==Video || entry->kind==Timecode)) correct_lengths(track,*entry);
        if (entry->kind==Video && timing) h26x::write_timing(tbl.children,*entry,*timing);
        for (auto& atom : tbl.children) {
            if (atom.type == "stco" || atom.type == "co64") {
                atom.type = "co64";
                atom.data = Bytes(4);
                append32(atom.data,uint32_t(mapped.size()));
                for (auto v : mapped) append64(atom.data,v);
            }
            if (entry->kind == Video && atom.type == "stsz") {
                // Preserve fixed-size tables when all the output samples have equal sizes.
                uint32_t fixed=u32(atom.data,4) ? video_sizes.front() : 0;
                if (fixed && !std::all_of(video_sizes.begin(),video_sizes.end(),
                                          [fixed](uint32_t size){return size==fixed;})) fixed=0;
                atom.data = Bytes(4);
                append32(atom.data,fixed);
                append32(atom.data,uint32_t(video_sizes.size()));
                if (!fixed)
                    for (auto size : video_sizes) append32(atom.data,size);
            }
        }
    }
    return result;
}
}
