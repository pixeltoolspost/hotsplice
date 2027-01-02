// SPDX-License-Identifier: GPL-3.0-only
// The parts of ITU-T H.265 that say which pictures stand alone and in which order they are shown.
#include "bits.hpp"
#include "h26x.hpp"
#include <bit>
#include <cstdlib>

namespace patch::h26x {
namespace {
enum Unit : unsigned {
    Leading=6, SkippedLeading=8, LastOrdinary=9, BrokenLink=18, RestartWithLeading=19, Restart=20, OpenKeyframe=21,
    VideoSet=32, SequenceSet=33, PictureSet=34, Delimiter=35, SequenceEnd=36, StreamEnd=37, Filler=38, Message=39, LateMessage=40,
};
constexpr unsigned encoder_notes=5;

unsigned unit_type(const Bytes& unit) {
    require(unit.size()>=2 && !(unit[0]&0x80) && (unit[1]&7),"An H.265 unit is damaged.");
    require(!(unit[0]&1) && !(unit[1]>>3),"This H.265 file holds more than one layer, such as a second eye or alpha. Hot/Splice doesn't support that.");
    const unsigned type=unit[0]>>1;
    require((unit.size()==2)==(type==SequenceEnd || type==StreamEnd),"An H.265 unit is damaged.");
    return type;
}

// H.265 7.3.3. The first 96 bits are the ones that the file header repeats.
void skip_profile(Bits& bits,unsigned sublayers) {
    bits.read(32);
    bits.read(32);
    bits.read(32);
    std::array<std::pair<bool,bool>,8> present{};
    for (unsigned i=0;i<sublayers;++i) {
        const bool profile=bits.flag(),level=bits.flag();
        present[i]={profile,level};
    }
    if (sublayers) bits.read(2*(8-sublayers));
    for (unsigned i=0;i<sublayers;++i) {
        if (present[i].first) {
            bits.read(32);
            bits.read(32);
            bits.read(24);
        }
        if (present[i].second) bits.read(8);
    }
}

void skip_scaling_lists(Bits& bits) {
    for (unsigned size=0;size<4;++size)
        for (unsigned matrix=0;matrix<6;matrix+=size==3 ? 3 : 1) {
            if (!bits.flag()) {
                bits.ue();
                continue;
            }
            if (size>1) bits.se();
            for (unsigned i=0;i<std::min(64u,16u<<(2*size));++i) bits.se();
        }
}

// H.265 7.3.7 and 7.4.8. A set can be coded as a change to an earlier one. A set inside a picture says which.
ReferenceSet read_reference_set(Bits& bits,const std::vector<ReferenceSet>& known,bool in_picture) {
    constexpr auto invalid="The H.265 reference settings are invalid.";
    ReferenceSet set;
    if (!known.empty() && bits.flag()) {
        const auto back=in_picture ? uint64_t(bits.ue())+1 : 1;
        require(back<=known.size(),invalid);
        const auto& base=known[known.size()-size_t(back)];
        const bool negative=bits.flag();
        const auto step=(int64_t(bits.ue())+1)*(negative ? -1 : 1);
        // One entry for each picture in the earlier set, then one for the picture that owned it.
        auto entries=base.before;
        entries.insert(entries.end(),base.after.begin(),base.after.end());
        entries.push_back({0,false});
        std::vector<bool> kept(entries.size());
        for (size_t i=0;i<entries.size();++i) {
            entries[i].distance+=step;
            entries[i].used=bits.flag();
            kept[i]=entries[i].used || bits.flag();
        }
        for (size_t i=0;i<entries.size();++i) {
            if (!kept[i] || !entries[i].distance) continue;
            (entries[i].distance<0 ? set.before : set.after).push_back(entries[i]);
        }
        const auto nearer=[](const ReferenceSet::Entry& a,const ReferenceSet::Entry& b) { return std::abs(a.distance)<std::abs(b.distance); };
        std::ranges::sort(set.before,nearer);
        std::ranges::sort(set.after,nearer);
    } else {
        const auto before=bits.ue(),after=bits.ue();
        require(before<=16 && after<=16,invalid);
        const auto read=[&](std::vector<ReferenceSet::Entry>& side,unsigned count,int sign) {
            int64_t distance=0;
            for (unsigned i=0;i<count;++i) {
                distance+=sign*(int64_t(bits.ue())+1);
                side.push_back({distance,bits.flag()});
            }
        };
        read(set.before,before,-1);
        read(set.after,after,1);
    }
    require(set.before.size()+set.after.size()<=16,invalid);
    return set;
}

void read_display_information(Bits& bits,Syntax& syntax) {
    if (bits.flag() && bits.read(8)==255) bits.read(32); // pixel aspect
    if (bits.flag()) bits.read(1); // overscan
    if (bits.flag()) { // video format and range
        bits.read(3);
        syntax.full_range=bits.flag();
        if (bits.flag()) bits.read(24);
    }
    if (bits.flag()) { // chroma position
        bits.ue();
        bits.ue();
    }
    bits.read(1);
    require(!bits.flag(),"Interlaced H.265 isn't supported. Use a progressive master.");
    syntax.picture_structure=bits.flag();
    if (bits.flag()) for (unsigned i=0;i<4;++i) bits.ue();
    if (!bits.flag()) return;
    bits.read(32);
    bits.read(32);
    if (bits.flag()) bits.ue();
    syntax.buffer_model=bits.flag();
}

void read_sequence_set(const Bytes& unit,const Bytes& record,Syntax& syntax,PictureFacts& facts) {
    const auto bytes=unescape(std::span(unit).subspan(2));
    require(bytes.size()>13 && std::equal(bytes.begin()+1,bytes.begin()+13,record.begin()+1),
            "The H.265 file header disagrees with its own settings.");
    Bits bits(bytes);
    bits.read(4);
    const auto sublayers=bits.read(3);
    require(sublayers<7,"The H.265 file header is invalid.");
    bits.read(1);
    syntax.profile=bytes[1]&31u;
    syntax.high_tier=bytes[1]&32u;
    syntax.level=bytes[12];
    skip_profile(bits,sublayers);
    const auto id=bits.ue(),chroma=bits.ue();
    require(chroma!=3 || !bits.flag(),"H.265 with separately coded color planes isn't supported.");
    const auto width=bits.ue(),height=bits.ue();
    std::array<uint64_t,4> crop{};
    if (bits.flag()) for (auto& side:crop) side=bits.ue();
    const auto luma_depth=8+uint64_t(bits.ue()),chroma_depth=8+uint64_t(bits.ue());
    require(id<16 && chroma>=1 && chroma<=3 && luma_depth==chroma_depth && luma_depth<=12,
            "The H.265 chroma format or bit depth is unsupported.");
    syntax.order_bits=bits.ue()+4;
    require(syntax.order_bits<=16,"The H.265 display counter is invalid.");
    const bool every_layer=bits.flag();
    for (unsigned i=every_layer ? 0 : sublayers;i<=sublayers;++i) {
        syntax.references=bits.ue();
        syntax.reordered=bits.ue();
        bits.ue();
    }
    require(syntax.references<16,"The H.265 reference settings are invalid.");
    const auto smallest_block=bits.ue()+3,block_steps=bits.ue();
    require(smallest_block<=6 && block_steps<=3 && smallest_block+block_steps<=6,"The H.265 block sizes are invalid.");
    for (unsigned i=0;i<4;++i) bits.ue();
    if (bits.flag() && bits.flag()) skip_scaling_lists(bits);
    bits.read(2);
    if (bits.flag()) { // uncompressed blocks
        bits.read(8);
        bits.ue();
        bits.ue();
        bits.read(1);
    }
    const auto sets=bits.ue();
    require(sets<=64,"The H.265 reference settings are invalid.");
    for (unsigned i=0;i<sets;++i) syntax.reference_sets.push_back(read_reference_set(bits,syntax.reference_sets,false));
    syntax.long_term=bits.flag();
    if (syntax.long_term) {
        const auto count=bits.ue();
        syntax.listed_long_term=count!=0;
        require(count<=32,"The H.265 reference settings are invalid.");
        for (unsigned i=0;i<count;++i) bits.read(syntax.order_bits+1);
    }
    bits.read(2);
    if (bits.flag()) read_display_information(bits,syntax);

    const uint64_t across=chroma==3 ? 1 : 2,down=chroma==1 ? 2 : 1;
    const auto cut_across=(crop[0]+crop[1])*across,cut_down=(crop[2]+crop[3])*down;
    require(width && height && width<=16384 && height<=16384 && cut_across<width && cut_down<height,"The H.265 picture size is unsupported.");
    facts.width=uint16_t(width-cut_across);
    facts.height=uint16_t(height-cut_down);
    facts.depth=uint8_t(luma_depth);
    facts.chroma=chroma==1 ? PictureChroma::Yuv420 : chroma==2 ? PictureChroma::Yuv422 : PictureChroma::Yuv444;
    const auto block=uint64_t(1)<<(smallest_block+block_steps);
    const auto blocks=((width+block-1)/block)*((height+block-1)/block);
    while ((uint64_t(1)<<syntax.address_bits)<blocks) ++syntax.address_bits;
}

void read_message(uint32_t type,const Bytes& data,const Syntax& syntax,CodedPicture& picture,Bytes& display_settings,bool suffix) {
    switch (type) {
    case 0: picture.carried|=BufferStart|BufferTiming; return;
    case 1: {
        // The frame's structure takes seven bits. Anything more counts from earlier pictures.
        if (data.size()>(syntax.picture_structure ? 1u : 0u)) picture.carried|=BufferTiming;
        if (!syntax.picture_structure) return;
        Bits bits(data);
        const auto structure=bits.read(4),scan=bits.read(2);
        require(!structure && scan,"The H.265 pictures ask to be shown as fields or repeated. Use a progressive master.");
        return;
    }
    case 130: picture.carried|=BufferTiming; return;
    case 4: picture.carried|=BroadcastData; return;
    case 136: picture.carried|=PictureClock; return;
    // Filler, the encoder's own notes, a recovery point, scene hints, group structure, the active settings and picture checksums.
    case 3: case encoder_notes: case 6: case 9: case 128: case 129: case 132: return;
    // Pan and scan, frame packing, orientation, mastering display, light level, transfer, ambient light and color volume.
    case 2: case 45: case 47: case 137: case 144: case 147: case 148: case 149:
        append32(display_settings,type | (suffix ? 0x80000000u : 0));
        append32(display_settings,uint32_t(data.size()));
        display_settings.insert(display_settings.end(),data.begin(),data.end());
        return;
    default: picture.carried|=Unrecognized;
    }
}

void read_picture_set(const Bytes& unit,Syntax& syntax) {
    const auto bytes=unescape(std::span(unit).subspan(2));
    Bits bits(bytes);
    Syntax::PictureSet set{};
    set.id=bits.ue();
    bits.ue();
    set.dependent_slices=bits.flag();
    set.output_flag=bits.flag();
    set.extra_bits=bits.read(3);
    require(std::ranges::find(syntax.picture_sets,set.id,&Syntax::PictureSet::id)==syntax.picture_sets.end(),
            "The H.265 file header repeats a picture setting.");
    syntax.picture_sets.push_back(set);
}

struct SliceHeader {
    uint32_t order_low{};
    bool discards_earlier{},dependent{};
    ReferenceSet references;
    bool operator==(const SliceHeader&) const = default;
};

SliceHeader read_slice(const Bytes& unit,unsigned type,const Syntax& syntax,bool first,SliceStarts& starts) {
    const auto bytes=unescape(std::span(unit).subspan(2));
    Bits bits(bytes);
    SliceHeader slice;
    // One stored sample must hold one whole picture.
    require(bits.flag()==first,"A stored H.265 sample doesn't hold exactly one picture.");
    const bool keyframe=type>=16,restart=type==Restart || type==RestartWithLeading;
    if (keyframe) slice.discards_earlier=bits.flag();
    const auto set=std::ranges::find(syntax.picture_sets,bits.ue(),&Syntax::PictureSet::id);
    require(set!=syntax.picture_sets.end(),"An H.265 picture uses settings that the file header doesn't hold.");
    uint32_t start=0;
    if (!first) {
        slice.dependent=set->dependent_slices && bits.flag();
        start=bits.read(syntax.address_bits);
    }
    starts.add(start,size_t(set-syntax.picture_sets.begin()));
    if (slice.dependent) return slice;
    bits.read(set->extra_bits);
    const auto kind=bits.ue();
    require(kind<=2 && (!keyframe || kind==2),"An H.265 keyframe is invalid.");
    require(!set->output_flag || bits.flag(),"This H.265 file holds pictures that are never shown. Hot/Splice doesn't support that.");
    if (restart) return slice;
    slice.order_low=bits.read(syntax.order_bits);
    const auto& known=syntax.reference_sets;
    if (!bits.flag()) slice.references=read_reference_set(bits,known,true);
    else {
        require(!known.empty(),"The H.265 reference settings are invalid.");
        const auto index=bits.read(unsigned(std::bit_width(known.size()-1)));
        require(index<known.size(),"The H.265 reference settings are invalid.");
        slice.references=known[index];
    }
    if (syntax.long_term) {
        const auto listed=syntax.listed_long_term ? bits.ue() : 0u;
        require(!listed && !bits.ue(),"This H.265 file keeps some pictures as long-term references. Hot/Splice doesn't support that.");
    }
    return slice;
}
}

void read_hevc_configuration(const Bytes& record,Syntax& syntax,PictureFacts& facts) {
    require(record.size()>=23 && record[0]==1,"The H.265 file header is invalid.");
    syntax.name="H.265";
    syntax.length_bytes=(record[21]&3u)+1;
    require(syntax.length_bytes!=3,"The H.265 file header is invalid.");
    syntax.decoder_settings.assign(record.begin(),record.begin()+22);
    size_t at=23;
    const auto number=[&] {
        require(record.size()-at>=2,"The H.265 file header is truncated.");
        const auto value=size_t(record[at])<<8|record[at+1];
        at+=2;
        return value;
    };
    std::vector<Bytes> sequences,pictures;
    for (unsigned arrays=record[22];arrays;--arrays) {
        require(at<record.size(),"The H.265 file header is truncated.");
        const auto kind=record[at++]&63u;
        for (auto count=number();count;--count) {
            const auto size=number();
            require(size>2 && size<=record.size()-at,"The H.265 file header is truncated.");
            const Bytes unit(record.begin()+long(at),record.begin()+long(at+size));
            at+=size;
            require(unit_type(unit)==kind && (kind==VideoSet || kind==SequenceSet || kind==PictureSet || kind==Message || kind==LateMessage),
                    "The H.265 file header holds a feature that Hot/Splice doesn't support.");
            bool notes=kind==Message || kind==LateMessage;
            if (notes) each_message(std::span(unit).subspan(2),[&](uint32_t type,const Bytes&) { notes&=type==encoder_notes; });
            else syntax.parameter_sets.push_back(unit);
            if (kind==SequenceSet) sequences.push_back(unit);
            if (kind==PictureSet) pictures.push_back(unit);
            // Encoders also describe themselves here. A decoder ignores that, so it may differ between files.
            if (notes) continue;
            append32(syntax.decoder_settings,uint32_t(size));
            syntax.decoder_settings.insert(syntax.decoder_settings.end(),unit.begin(),unit.end());
        }
    }
    require(at==record.size(),"The H.265 file header is invalid.");
    require(sequences.size()==1 && !pictures.empty() && syntax.parameter_sets.size()==pictures.size()+2,
            "This H.265 file changes its settings part way through, or keeps them outside the file header. Use a master with one set of settings.");
    read_sequence_set(sequences.front(),record,syntax,facts);
    for (const auto& unit:pictures) read_picture_set(unit,syntax);
}

CodedPicture read_hevc_picture(const File& file,Span sample,const Syntax& syntax,PictureDetails& details) {
    CodedPicture picture;
    SliceHeader leading;
    picture.delimited=true;
    std::optional<unsigned> kind;
    each_unit(file,sample,syntax.length_bytes,[&](Span place,const Bytes& unit) {
        const auto type=unit_type(unit);
        if (type==SequenceEnd || type==StreamEnd) {
            require(kind.has_value(),"An H.265 stream ends before its picture.");
            const auto ending=type==StreamEnd ? Ending::Stream : Ending::Sequence;
            require(details.ending<ending,"A stored H.265 sample goes on after the end of its stream.");
            details.ending=ending;
            return;
        }
        require(details.ending==Ending::None,"A stored H.265 sample goes on after the end of its stream.");
        if (type<=LastOrdinary || (type>=BrokenLink && type<=OpenKeyframe)) {
            require(!kind || *kind==type,"A stored H.265 sample mixes two kinds of picture.");
            const auto header=read_slice(unit,type,syntax,!kind,details.slices);
            if (!kind) {
                picture.restart=type==Restart || type==RestartWithLeading || type==BrokenLink;
                picture.entry=picture.restart || type==OpenKeyframe;
                picture.role=(type==Restart || type==BrokenLink) ? Role::LoneKeyframe : type==RestartWithLeading ? Role::Keyframe : type==OpenKeyframe ? Role::OpenKeyframe :
                    type>=SkippedLeading ? Role::SkippedLeading : type>=Leading ? Role::Leading : Role::Ordinary;
                picture.unit_type=uint8_t(type);
                picture.discards_earlier=header.discards_earlier;
                picture.order_low=header.order_low;
                details.references=header.references;
                leading=header;
                // The pictures that the display counter is followed through. H.265 8.3.1.
                const bool passed_over=(type>=Leading && type<=LastOrdinary) || (type<Leading && !(type&1));
                picture.reference=(unit[1]&7)==1 && !passed_over;
            } else require(header.dependent || header==leading,"A stored H.265 sample holds more than one picture.");
            kind=type;
            return;
        }
        require((type>=VideoSet && type<=Delimiter) || type==Filler || type==Message || type==LateMessage,
                "This H.265 file uses a feature that Hot/Splice doesn't support (unit type "+std::to_string(type)+").");
        // Only a checksum or filler can follow the slices. Anything else would belong to the next picture.
        require(kind ? type==Filler || type==LateMessage : type!=LateMessage,"A stored H.265 sample holds more than one picture.");
        if (type==Delimiter || type==Filler) return;
        const auto whole=whole_unit(file,place);
        if (type==Message || type==LateMessage)
            each_message(std::span(whole).subspan(2),[&](uint32_t message,const Bytes& data) { read_message(message,data,syntax,picture,details.display_settings,type==LateMessage); });
        else require(std::ranges::find(syntax.parameter_sets,whole)!=syntax.parameter_sets.end(),
                     "This H.265 file changes its settings part way through. Use a master with one set of settings.");
    });
    require(kind.has_value(),"A stored H.265 sample holds no picture.");
    return picture;
}
std::vector<uint64_t> hevc_splice_headers(const File& file,Span sample,unsigned length_bytes) {
    std::vector<uint64_t> headers;
    each_unit(file,sample,length_bytes,[&](Span place,const Bytes& unit) {
        const auto type=unit_type(unit);
        if (type>=32) return;
        require(type==OpenKeyframe,"The H.265 splice does not start on a CRA picture.");
        require(headers.size()<4096,"The H.265 splice keyframe has too many slices.");
        headers.push_back(place.offset);
    });
    require(!headers.empty(),"The H.265 splice has no keyframe.");
    return headers;
}
}
