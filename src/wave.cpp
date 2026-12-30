// SPDX-License-Identifier: GPL-3.0-only
#include "wave.hpp"
#include <algorithm>
#include <array>
#include <bit>
#include <charconv>

namespace patch {
namespace {
std::string_view tag_at(const Bytes& b,size_t pos) {
    require(pos<=b.size() && b.size()-pos>=4,"The WAVE chunk header is incomplete.");
    return {reinterpret_cast<const char*>(b.data()+pos),4};
}

uint64_t number(const Bytes& bytes,size_t pos,size_t width,bool big_endian=false) {
    require(pos<=bytes.size() && bytes.size()-pos>=width,"The WAVE numeric field is incomplete.");
    uint64_t value=0;
    for (size_t i=0;i<width;++i)
        value=(value<<8)|bytes[pos+(big_endian ? i : width-i-1)];
    return value;
}

std::string_view xml_text(std::string_view text,std::string_view start,std::string_view end) {
    const auto first=text.find(start);
    if (first==text.npos) return {};
    text.remove_prefix(first+start.size());
    const auto last=text.find(end);
    return last==text.npos ? std::string_view{} : text.substr(0,last);
}

std::vector<std::string> ixml_names(std::string_view text,unsigned channels) {
    auto list=xml_text(text,"<TRACK_LIST>","</TRACK_LIST>");
    std::vector<std::string> names(channels);
    bool named=false;
    for (;;) {
        const auto track=xml_text(list,"<TRACK>","</TRACK>");
        if (track.empty()) break;
        auto ordinal=xml_text(track,"<INTERLEAVE_INDEX>","</INTERLEAVE_INDEX>");
        if (ordinal.empty()) ordinal=xml_text(track,"<CHANNEL_INDEX>","</CHANNEL_INDEX>");
        if (ordinal.empty()) ordinal="0";
        unsigned channel{};
        const auto parsed=std::from_chars(ordinal.data(),ordinal.data()+ordinal.size(),channel);
        const auto name=xml_text(track,"<NAME>","</NAME>");
        if (parsed.ec==std::errc{} && parsed.ptr==ordinal.data()+ordinal.size() && channel && channel<=channels &&
            !name.empty() && name.size()<=256 && std::all_of(name.begin(),name.end(),[](unsigned char c) {
                return c>=32 && c<=126 && c!='<' && c!='&';
            })) {
            names[channel-1]=name;
            named=true;
        }
        list.remove_prefix(size_t(track.data()-list.data())+track.size()+std::string_view("</TRACK>").size());
    }
    return named ? names : std::vector<std::string>{};
}

PcmFormat read_format(const Bytes& b,bool big_endian) {
    require(b.size()>=16,"The WAVE format chunk is too short.");
    const auto word=[&](size_t offset) { return uint32_t(number(b,offset,2,big_endian)); };
    const auto dword=[&](size_t offset) { return uint32_t(number(b,offset,4,big_endian)); };
    auto tag=word(0);
    const auto channels=word(2),rate=dword(4),bits=word(14);
    require(channels>=1 && channels<=32 && rate && rate<=INT32_MAX && (bits==16 || bits==24 || bits==32),
            "Use a WAVE file with up to 32 channels of 16-, 24-, or 32-bit PCM.");
    const auto frame_bytes=channels*(bits/8);
    require(word(12)==frame_bytes && dword(8)==uint64_t(rate)*frame_bytes,
            "The WAVE block alignment or byte rate disagrees with its sample format.");
    PcmFormat pcm{rate,channels,bits,false,big_endian,{}};
    if (tag==0xfffe) {
        const std::array<uint8_t,12> subtype_tail{0,0,0x10,0,0x80,0,0,0xaa,0,0x38,0x9b,0x71};
        require(!big_endian && b.size()>=40 && word(16)==22 && word(18)==bits &&
                std::equal(subtype_tail.begin(),subtype_tail.end(),b.begin()+28),
                "Use packed PCM with matching valid and container bit depth in WAVE extensible format.");
        tag=dword(24);
        const auto mask=dword(20);
        require(!mask || unsigned(std::popcount(mask))==channels,"The WAVE channel mask disagrees with its channel count.");
        pcm.labels=speaker_bitmap(mask,channels);
    } else {
        require(b.size()==16 || (b.size()==18 && !word(16)),"The WAVE format has unsupported extension data.");
        if (channels==1) pcm.labels={"C"};
        if (channels==2) pcm.labels={"L","R"};
        pcm.inferred_layout=!pcm.labels.empty();
    }
    require(tag==1 || (tag==3 && bits==32),"Export the audio as integer PCM or 32-bit float PCM.");
    pcm.floating=tag==3;
    return pcm;
}

struct LargeLengths {
    uint64_t riff{},audio{},frames{};
    std::vector<std::pair<std::string,uint64_t>> chunks;
    size_t next{};
};

LargeLengths read_ds64(const Bytes& ds) {
    require(ds.size()>=28,"The RF64 or BW64 size table is incomplete.");
    LargeLengths lengths{number(ds,0,8),number(ds,8,8),number(ds,16,8),{},0};
    const auto count=number(ds,24,4);
    require(ds.size()==28+count*12,"The RF64 or BW64 size table does not cover every listed chunk.");
    for (size_t i=0;i<count;++i) {
        const auto offset=28+i*12;
        lengths.chunks.emplace_back(std::string(tag_at(ds,offset)),number(ds,offset+4,8));
    }
    return lengths;
}
}

bool is_wave(const File& file) {
    if (file.size()<12) return false;
    const auto head=file.read(0,12);
    const auto kind=tag_at(head,0);
    return tag_at(head,8)=="WAVE" && (kind=="RIFF" || kind=="RIFX" || kind=="RF64" || kind=="BW64");
}

Wave::Wave(const File& input) : file(input) {
    require(is_wave(file),"Choose a RIFF, RF64, BW64, or RIFX WAVE file.");
    const auto head=file.read(0,12);
    const auto kind=tag_at(head,0);
    const bool big_endian=kind=="RIFX",large=kind=="RF64" || kind=="BW64";
    auto riff_size=number(head,4,4,big_endian);
    uint64_t pos=12;
    LargeLengths lengths;
    Span ixml{};
    std::optional<uint64_t> fact_samples;
    if (large) {
        const auto chunk=file.read(pos,8);
        const auto size=number(chunk,4,4);
        require(riff_size==UINT32_MAX && tag_at(chunk,0)=="ds64" && size<=file.size()-20 && size<=256*1024*1024,
                "The RF64 or BW64 file needs a valid leading size table.");
        lengths=read_ds64(file.read(pos+8,size));
        riff_size=lengths.riff;
        pos+=8+size+(size&1);
    }
    require(riff_size==file.size()-8,"The WAVE file length disagrees with its RIFF header.");
    while (pos<file.size()) {
        const auto chunk=file.read(pos,8);
        const auto id=tag_at(chunk,0);
        auto size=number(chunk,4,4,big_endian);
        if (large && size==UINT32_MAX) {
            if (id=="data") size=lengths.audio;
            else {
                require(lengths.next<lengths.chunks.size() && lengths.chunks[lengths.next].first==id,
                        "The RF64 or BW64 size table has no matching chunk.");
                size=lengths.chunks[lengths.next++].second;
            }
        }
        pos+=8;
        require(size<=file.size()-pos && (size&1)<=file.size()-pos-size,"A WAVE chunk extends past the end of the file.");
        if (id=="fmt ") {
            require(!pcm.channels && size<=40,"The WAVE file needs one supported format chunk.");
            pcm=read_format(file.read(pos,size),big_endian);
        } else if (id=="data") {
            require(!data.offset && size && (!large || size==lengths.audio),"The WAVE file needs one complete audio data chunk.");
            data={pos,size};
        } else if (id=="fact") {
            require(!fact_samples && size>=4,"The WAVE sample count is ambiguous. Export a single PCM track.");
            fact_samples=number(file.read(pos,4),0,4,big_endian);
        } else if (id=="plst" || (id=="LIST" && size>=4 && tag_at(file.read(pos,4),0)=="wavl")) {
            throw std::runtime_error("The WAVE uses a playback list. Export the audible range as one PCM file.");
        } else if (id=="bext") {
            require(!time_reference && size>=346,"The Broadcast WAVE time reference is invalid.");
            const auto fields=file.read(pos+338,8);
            time_reference=(number(fields,4,4,big_endian)<<32)|number(fields,0,4,big_endian);
        } else if (id=="iXML" && !ixml.size && size<=1024*1024) {
            ixml={pos,size};
        }
        pos+=size+(size&1);
    }
    require(pcm.channels && data.size && data.size%pcm.frame_bytes()==0 && lengths.next==lengths.chunks.size(),
            "The WAVE file has missing or partial PCM sample frames.");
    samples=data.size/pcm.frame_bytes();
    require(!lengths.frames || lengths.frames==samples,"The RF64 or BW64 sample count disagrees with the PCM data.");
    require(!fact_samples || *fact_samples==samples || (large && *fact_samples==UINT32_MAX && lengths.frames==samples),
            "The WAVE playback sample count disagrees with its PCM data. Export the audible range as one PCM file.");
    if (ixml.size) {
        const auto xml=file.read(ixml.offset,ixml.size);
        channel_names=ixml_names({reinterpret_cast<const char*>(xml.data()),xml.size()},pcm.channels);
    }
    file.unchanged();
}
}
