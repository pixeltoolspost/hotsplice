// SPDX-License-Identifier: GPL-3.0-only
#include "internal.hpp"
#include "codecs/prores.hpp"
#include <algorithm>
#include <bit>
#include <cmath>
#include <limits>
#include <optional>
#include <span>

namespace patch {
namespace {
constexpr size_t max_metadata = 256 * 1024 * 1024;
// FFmpeg opens at most 1000 streams, so a movie with more tracks could never be verified.
constexpr auto max_tracks = 1000;
constexpr uint64_t max_video_sample = 1024 * 1024 * 1024;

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
                    "unsupported structural atom in user data " + entry.type);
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
    require(data.size()==16+uint64_t(count)*20,"The PCM channel layout is incomplete.");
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
        require(codec!="lpcm" && !u16(b,30) && (u16(b,28)==0 || u16(b,28)==0xfffe),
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

void check_description(const Bytes& b, TrackIndex kind, Track& t) {
    require(b.size() >= 16 && u32(b,0) == b.size() && u16(b,14) == 1,
            "invalid sample description or data reference");
    auto codec = tag(b,4);
    if (kind == Video) {
        prores::read_description(t);
        bool terminator=false;
        t.video_extensions = atoms(b,86,b.size(),0,&terminator);
        allow(t.video_extensions," fiel colr pasp clap gama mdcv clli glbl udta meta ");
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
            if (a.type == "colr")
                require((a.data.size() == 10 && tag(a.data,0) == "nclc") ||
                        (a.data.size() == 11 && tag(a.data,0) == "nclx" && !(a.data[10]&0x7f)),
                        "unsupported color atom colr");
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
    } else if (kind == Audio) {
        t.pcm=pcm_description(b,t.scale);
    } else {
        require(codec=="tmcd" && b.size()>=36 && u32(b,16)==0 &&
                u32(b,20)<=1 && u32(b,24)==t.scale && (u32(b,32)&0xffffff)==0,
                "expected supported timecode description");
        t.drop_frame=u32(b,20)==1;
        t.nominal_fps=b[32];
        t.timecode_delta=u32(b,28);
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
        auto extensions = atoms(b,36,b.size());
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
    allow(reference->children," tmcd ");
    auto& link=reference->one("tmcd").data;
    require(link.size()==4 && u32(link,0),"unsupported timecode linkage");
    return u32(link,0);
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

uint64_t media_start(const Bytes& bytes,uint64_t track_duration,bool allow_trim) {
    auto list = atoms(bytes,0,bytes.size());
    require(list.size() == 1 && list.front().type == "elst", "unsupported edit list");
    const auto& entry = list.front().data;
    bool version0 = entry.size() == 20 && u32(entry,0) == 0 &&
                    u32(entry,8) == track_duration && u32(entry,16) == 65536;
    bool version1 = entry.size() == 28 && u32(entry,0) == 0x01000000 &&
                    u64(entry,8) == track_duration && u32(entry,24) == 65536;
    require((version0 || version1) && u32(entry,4) == 1,"unsupported nonidentity edit list");
    const auto first=version0 ? u32(entry,12) : u64(entry,16);
    require(first<=(version0 ? uint64_t(INT32_MAX) : uint64_t(INT64_MAX)) && (allow_trim || !first),
            "unsupported nonidentity edit list");
    return first;
}

Track parse_track(Atom& track, TrackIndex kind, uint64_t movie_duration,
                  uint32_t movie_scale, Span mdat) {
    allow(track.children," tkhd tref edts mdia udta meta tapt ");
    check_descriptive_atoms(track.children);
    const auto& tkhd = track.one("tkhd").data;
    const auto tkhd_extra=header_extension(tkhd,84);
    const auto display_duration=duration_at(tkhd,20,tkhd_extra);
    require(!(u32(tkhd,0)&0x00fffff8u) && display_duration<=movie_duration &&
            (kind==Opaque || (!u16(tkhd,32+tkhd_extra) && (kind==Audio || !u16(tkhd,34+tkhd_extra)))),
            "unsupported track header");
    unity_matrix(tkhd,40+tkhd_extra);
    Track t;
    t.kind=kind;
    t.display_duration=display_duration;
    t.display_width = u32(tkhd,76+tkhd_extra);
    t.display_height = u32(tkhd,80+tkhd_extra);
    if (kind == Video)
        require(t.display_width && t.display_width <= INT32_MAX &&
                t.display_height && t.display_height <= INT32_MAX,"invalid tkhd display dimensions");
    else if (kind!=Opaque)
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
        if (a.type == "edts" && kind!=Opaque) {
            t.media_edit=true;
            t.media_start=media_start(a.data,display_duration,kind!=Timecode);
        }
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
        allow(minf.children," gmhd hdlr dinf stbl ");
        auto& gmhd = minf.one("gmhd");
        allow(gmhd.children," gmin text tmcd ");
        auto& settings = gmhd.one("tmcd").data;
        auto tcmi = atoms(settings,0,settings.size());
        allow(tcmi," tcmi ");
        require(tcmi.size() == 1, "missing timecode media information");
    } else {
        allow(minf.children," smhd nmhd gmhd hdlr dinf stbl ");
    }
    auto& dinf = minf.one("dinf");
    allow(dinf.children," dref ");
    const Bytes local{0,0,0,0,0,0,0,1,0,0,0,12,'u','r','l',' ',0,0,0,1};
    require(dinf.one("dref").data == local, "external or unsupported data reference");
    auto& tbl = table(track);
    allow(tbl.children,kind==Opaque ? " stsd stts stsc stsz stco co64 stss ctts sdtp sgpd sbgp " :
                                      " stsd stts stsc stsz stco co64 stss ctts ");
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
    for (const auto& aperture:t.apertures)
        if (aperture.type=="enof")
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
        require(kind==Opaque || ticks==t.delta,
                "The track timing varies. Export at a constant frame or sample rate.");
        require(samples && (ticks || kind==Opaque) && samples<=UINT32_MAX-t.samples &&
                run_ticks<=t.duration-sample_ticks,"The track sample timing exceeds its declared duration.");
        t.samples+=samples;
        sample_ticks+=run_ticks;
    }
    require(sample_ticks==t.duration,"The track sample timing differs from its declared duration.");
    require(kind==Opaque || (t.delta && t.media_start%t.delta==0),
            "The edit list cuts through a sample. Export with a frame-aligned start.");
    require(kind==Opaque || (t.media_start<t.duration &&
                             durations_match(t.duration-t.media_start,t.scale,display_duration,movie_scale)),
            "The track header duration differs from its sample timing. Export a new master with consistent timing.");
    if (kind==Video && t.media_edit) {
        const auto after_last_picture_start=t.duration-t.media_start-t.delta+1;
        require(reaches(display_duration,movie_scale,after_last_picture_start,t.scale),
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
    uint64_t track_bytes = 0;
    for (uint32_t j = 0; j < chunks; ++j) {
        if (run+1 < runs && u32(sc,8+size_t(run+1)*12) == j+1) ++run;
        uint32_t count = u32(sc,12+size_t(run)*12);
        require(count <= t.samples-sample, "excess chunk samples");
        size_t p = 8 + size_t(j)*width;
        uint64_t start = width == 8 ? u64(co,p) : u32(co,p);
        require(start >= mdat.offset && start < mdat.offset+mdat.size, "chunk outside mdat");
        uint64_t length = uint64_t(count)*fixed;
        require(length <= mdat.offset+mdat.size-start, "chunk exceeds mdat");
        // Reused fixed-size samples can claim billions of frames. Refuse before storing them.
        require(length <= mdat.size-track_bytes, "overlapping media chunks");
        if (kind==Video || (kind==Opaque && !fixed)) {
            length=0;
            for (uint32_t i = 0; i < count; ++i) {
                uint32_t size = fixed ? fixed : u32(sz,12+size_t(sample+i)*4);
                if (kind==Video) {
                    require(size >= 36 && size <= std::min(max_video_sample,mdat.offset+mdat.size-start-length),
                            "invalid ProRes sample extent");
                    t.frames.push_back({start+length,size});
                } else require(size<=mdat.offset+mdat.size-start-length,"An untouched sample extends outside the media data.");
                length += size;
            }
        }
        require(length <= mdat.offset+mdat.size-start, "chunk exceeds mdat");
        require(length <= mdat.size-track_bytes, "overlapping media chunks");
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
        if (a.type=="ctts") {
            const auto entries=u32(a.data,4);
            require(kind==Video && (u32(a.data,0)==0 || u32(a.data,0)==0x01000000) &&
                    entries && a.data.size()==8+uint64_t(entries)*8,"The picture composition table is invalid.");
            uint64_t covered=0;
            for (uint32_t i=0;i<entries;++i) {
                const size_t p=8+size_t(i)*8;
                require(!u32(a.data,p+4),"Picture display and decode times differ. Export constant-rate intraframe ProRes.");
                covered+=u32(a.data,p);
            }
            require(covered==t.samples,"The picture composition table does not cover every frame.");
            continue;
        }
        if (a.type != "stss") continue;
        require(kind == Video && !u32(a.data,0) && u32(a.data,4) == sample &&
                a.data.size() == 8 + uint64_t(sample)*4, "unsupported sync sample table");
        for (uint32_t i=0; i<sample; ++i)
            require(u32(a.data,8+size_t(i)*4) == i+1, "all ProRes samples must be sync");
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

Movie::Movie(const File& input,MovieUse use) : file(input) {
    Span mdat{};
    uint64_t metadata_bytes=0;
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
            require(!mdat.offset && size > header, "expected one nonempty mdat");
            mdat = {pos+header,size-header};
        } else if (type == "ftyp") {
            require(pos == 0 && size == 20 && header == 8, "unsupported QuickTime brand");
            ftyp = file.read(pos,20);
            require(tag(ftyp,8) == "qt  " && tag(ftyp,16) == "qt  ", "expected QuickTime MOV");
        } else if (type == "moov" || type == "meta") {
            require(size <= max_metadata-metadata_bytes, "metadata size limit");
            metadata_bytes+=size;
            if (type == "moov") {
                require(metadata.type.empty() && header == 8, "invalid moov extent");
                faststart=!mdat.offset;
                auto bytes = file.read(pos,size);
                metadata = std::move(atoms(bytes,0,bytes.size()).front());
            } else {
                require(file_meta.empty(),"invalid file metadata extent");
                file_meta=file.read(pos,size);
                check_meta(Bytes(file_meta.begin()+header,file_meta.end()));
            }
        } else {
            require(type == "wide" || type == "free", "unsupported top-level atom " + printable(type));
        }
        pos += size;
    }
    require(mdat.offset && !ftyp.empty() && !metadata.type.empty(), "missing movie atoms");
    allow(metadata.children," mvhd trak udta meta ",true);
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
        auto parsed=parse_track(a,kind,duration,movie_scale,mdat);
        require(std::none_of(tracks.begin(),tracks.end(),[&](const Track& track) {
            return track.id==parsed.id;
        }),"duplicate track ID");
        tracks[index]=std::move(parsed);
        track_order.push_back(index);
        if (kind!=Opaque) links[index]=timecode_reference(a);
        require(kind!=Timecode || !links[index],"unsupported timecode linkage");
    }
    auto& v = tracks[Video];
    const auto& t = tracks[Timecode];
    if (use==MovieUse::AudioDonor)
        require(tracks[Audio].id,"The donor has no supported linear PCM track. Export the patch as PCM audio.");
    else if (use==MovieUse::Inspect)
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
    if (v.id) prores::read_frames(file,v);
}

bool matches_picture_clock(const Track& video,const Track& timecode) {
    return timecode.id &&
           timecode.nominal_fps==(uint64_t(timecode.scale)+timecode.timecode_delta/2)/timecode.timecode_delta &&
           uint64_t(video.delta)*timecode.scale==uint64_t(timecode.timecode_delta)*video.scale;
}

void check_video_compatibility(const Movie& master,const Movie& donor) {
    const auto& m = master.tracks[Video];
    const auto& d = donor.tracks[Video];
    if (uint64_t(m.delta)*d.scale!=uint64_t(d.delta)*m.scale)
        throw CompatibilityFailure("picture_rate_mismatch","incompatible ProRes video timing");
    if (!prores::compatible_header(m,d))
        throw CompatibilityFailure("picture_description_mismatch","incompatible ProRes video description header");
    const auto compare = [](const std::vector<Atom>& lhs,const std::vector<Atom>& rhs,
                            std::string_view field,std::string_view prefix) {
        auto a = std::find_if(lhs.begin(),lhs.end(),[&](const Atom& item){return item.type == field;});
        auto b = std::find_if(rhs.begin(),rhs.end(),[&](const Atom& item){return item.type == field;});
        if ((a==lhs.end())!=(b==rhs.end()) || (a!=lhs.end() && a->data!=b->data)) {
            auto message="incompatible ProRes video field "+std::string(prefix)+std::string(field)+".";
            if (field=="colr" || field=="gama" || field=="mdcv" || field=="clli")
                message+=" Export the donor with the master's color and HDR settings.";
            throw CompatibilityFailure("picture_metadata_mismatch",message);
        }
    };
    for (auto field : {"fiel","colr","pasp","clap","gama","mdcv","clli","glbl"})
        compare(m.video_extensions,d.video_extensions,field,"");
    if (m.display_width!=d.display_width || m.display_height!=d.display_height)
        throw CompatibilityFailure("picture_geometry_mismatch","incompatible ProRes tkhd display dimensions");
    for (auto field : {"clef","prof","enof"}) compare(m.apertures,d.apertures,field,"tapt/");
    if (m.prores_format!=d.prores_format)
        throw CompatibilityFailure("picture_bitstream_mismatch","incompatible ProRes bitstream color or format");
}

Atom Movie::mapped_metadata(const std::vector<std::vector<uint64_t>>& offsets,
                            const std::vector<uint32_t>& video_sizes) const {
    Atom result = metadata;
    for (auto& track : result.children) {
        if (track.type != "trak") continue;
        auto id=track_id(track);
        auto entry=std::find_if(tracks.begin(),tracks.end(),[&](const Track& item){return item.id==id;});
        require(entry!=tracks.end(),"missing track mapping");
        const auto& mapped=offsets.at(size_t(entry-tracks.begin()));
        auto& tbl = table(track);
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
