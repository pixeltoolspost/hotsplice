// SPDX-License-Identifier: GPL-3.0-only
// The parts of ITU-T H.264 that say which pictures stand alone and in which order they are shown.
#include "bits.hpp"
#include "h26x.hpp"
#include "../engine.hpp"
#include "../mxf.hpp"

#include <cstring>

namespace patch::h26x {
namespace {
enum Unit : unsigned { Slice=1, RestartSlice=5, Message=6, SequenceSet=7, PictureSet=8, Delimiter=9, SequenceEnd=10, StreamEnd=11, Filler=12 };

void skip_scaling_list(Bits& bits,unsigned size) {
    int last=8,next=8;
    for (unsigned i=0;i<size;++i) {
        if (next) next=(last+bits.se()%256+256)%256;
        if (next) last=next;
    }
}

void skip_buffer_model(Bits& bits) {
    const auto schedules=bits.ue()+1;
    require(schedules<=32,"The H.264 buffer model is invalid.");
    bits.read(8);
    for (unsigned i=0;i<schedules;++i) {
        bits.ue();
        bits.ue();
        bits.read(1);
    }
    bits.read(20);
}

void read_display_information(Bits& bits,Syntax& syntax) {
    if (bits.flag() && bits.read(8)==255) bits.read(32); // pixel aspect
    if (bits.flag()) bits.read(1); // overscan
    syntax.video_signal=bits.flag();
    if (syntax.video_signal) { // video format and range
        bits.read(3);
        syntax.full_range=bits.flag();
        if (bits.flag()) {
            syntax.color_primaries=bits.read(8);
            syntax.transfer_characteristics=bits.read(8);
            syntax.matrix_coefficients=bits.read(8);
        }
    }
    if (bits.flag()) { // chroma position
        bits.ue();
        bits.ue();
    }
    if (bits.flag()) { // timing
        syntax.tick_units=bits.read(32);
        syntax.time_scale=bits.read(32);
        syntax.fixed_frame_rate=bits.flag();
    }
    const bool nal=bits.flag();
    if (nal) skip_buffer_model(bits);
    const bool vcl=bits.flag();
    if (vcl) skip_buffer_model(bits);
    syntax.buffer_model=nal || vcl;
    if (syntax.buffer_model) bits.read(1);
    syntax.picture_structure=bits.flag();
}

void read_sequence_set(const Bytes& unit,Syntax& syntax,PictureFacts& facts,bool allow_fields=false) {
    const auto bytes=unescape(std::span(unit).subspan(1));
    Bits bits(bytes);
    const auto profile=syntax.profile=bits.read(8);
    syntax.constraint_flags=bits.read(8);
    syntax.level=bits.read(8);
    syntax.sequence_id=bits.ue();
    require(syntax.sequence_id<=31,"The H.264 sequence setting number is invalid.");
    unsigned chroma=1,luma_depth=8,chroma_depth=8;
    constexpr std::array high{100u,110u,122u,244u,44u};
    if (std::ranges::find(high,profile)!=high.end()) {
        chroma=bits.ue();
        if (chroma==3) require(!bits.flag(),"H.264 with separately coded color planes isn't supported.");
        luma_depth=8+bits.ue();
        chroma_depth=8+bits.ue();
        bits.read(1);
        if (bits.flag())
            for (unsigned i=0;i<(chroma==3 ? 12u : 8u);++i)
                if (bits.flag()) skip_scaling_list(bits,i<6 ? 16 : 64);
    } else require(profile==66 || profile==77 || profile==88,"Use an H.264 master with the Baseline, Main or High profile.");
    require(chroma>=1 && chroma<=3 && luma_depth==chroma_depth && luma_depth<=10,"The H.264 chroma format or bit depth is unsupported.");
    syntax.frame_number_bits=bits.ue()+4;
    syntax.order_type=bits.ue();
    if (syntax.order_type==0) syntax.order_bits=bits.ue()+4;
    require((syntax.order_type==0 && syntax.order_bits<=16) || syntax.order_type==2,
            "This H.264 file codes its display order in a way that Hot/Splice doesn't support.");
    require(syntax.frame_number_bits<=16,"The H.264 frame counter is invalid.");
    syntax.references=bits.ue();
    bits.read(1);
    const auto columns=uint64_t(bits.ue())+1,rows=uint64_t(bits.ue())+1;
    syntax.fields=!bits.flag();
    require(!syntax.fields || allow_fields,"Interlaced H.264 isn't supported. Use a progressive master.");
    if (syntax.fields) bits.read(1);
    bits.read(1);
    std::array<uint64_t,4> crop{};
    if (bits.flag()) for (auto& side:crop) side=bits.ue();
    const uint64_t across=chroma==3 ? 1 : 2,down=(chroma==1 ? 2 : 1)*(syntax.fields ? 2 : 1);
    const auto width=columns*16,height=rows*(syntax.fields ? 32 : 16),cut_across=(crop[0]+crop[1])*across,cut_down=(crop[2]+crop[3])*down;
    require(width<=16384 && height<=16384 && cut_across<width && cut_down<height,"The H.264 picture size is unsupported.");
    syntax.coded_width=uint32_t(width);
    syntax.coded_height=uint32_t(height);
    facts.width=uint16_t(width-cut_across);
    facts.height=uint16_t(height-cut_down);
    facts.depth=uint8_t(luma_depth);
    facts.chroma=chroma==1 ? PictureChroma::Yuv420 : chroma==2 ? PictureChroma::Yuv422 : PictureChroma::Yuv444;
    if (bits.flag()) read_display_information(bits,syntax);
}

void read_picture_set(const Bytes& unit,Syntax& syntax) {
    const auto bytes=unescape(std::span(unit).subspan(1));
    Bits bits(bytes);
    Syntax::PictureSet set{};
    set.id=bits.ue();
    require(set.id<=255 && bits.ue()==syntax.sequence_id,"An H.264 picture setting names an unknown sequence setting.");
    syntax.cabac=bits.flag();
    set.bottom_order=bits.flag();
    require(!bits.ue(),"H.264 slice groups aren't supported.");
    bits.ue();
    bits.ue();
    bits.read(3);
    bits.se();
    bits.se();
    bits.se();
    bits.read(2);
    set.redundant=bits.flag();
    require(std::ranges::find(syntax.picture_sets,set.id,&Syntax::PictureSet::id)==syntax.picture_sets.end(),
            "The H.264 settings repeat a picture setting.");
    syntax.picture_sets.push_back(set);
}

void read_message(uint32_t type,const Bytes& data,const Syntax& syntax,CodedPicture& picture,Bytes& display_settings) {
    switch (type) {
    case 0: picture.carried|=BufferStart; return;
    case 1: {
        // Without a buffer model this message holds only the frame's structure and an optional clock.
        if (syntax.buffer_model) {
            picture.carried|=BufferTiming;
            return;
        }
        if (!syntax.picture_structure) return;
        Bits bits(data);
        const auto structure=bits.read(4);
        if (syntax.fields) {
            constexpr std::array<unsigned,9> clocks{1,1,1,2,2,3,3,2,3};
            require(structure<=6,"The AVC-Intra pictures ask to be shown more than once.");
            for (unsigned i=0;i<clocks[structure];++i) if (bits.flag()) {
                picture.carried|=PictureClock;
                break;
            }
            return;
        }
        require(structure==0,"The H.264 pictures ask to be shown as fields or repeated. Use a progressive master.");
        if (bits.flag()) picture.carried|=PictureClock;
        return;
    }
    case 4: picture.carried|=BroadcastData; return;
    // Filler, the encoder's own notes, repeated reference marking and scene or quality hints.
    case 6: {
        // Decoding from here on is exact at once: no pictures to wait for, and an exact match.
        Bits bits(data);
        if (!bits.ue() && bits.flag()) picture.entry=true;
        return;
    }
    case 3: case 5: case 7: case 9: case 10: case 11: case 12: case 20: case 21: return;
    // Pan and scan, frame packing, orientation, mastering display, light level, transfer and ambient light.
    case 2: case 45: case 47: case 137: case 144: case 147: case 148:
        append32(display_settings,type);
        append32(display_settings,uint32_t(data.size()));
        display_settings.insert(display_settings.end(),data.begin(),data.end());
        return;
    default: picture.carried|=Unrecognized;
    }
}

struct SliceHeader {
    uint32_t frame_number{},restart_id{},order_low{};
    int32_t bottom{};
    bool discards_earlier{};
    bool field{},bottom_field{};
    bool operator==(const SliceHeader&) const = default;
};

SliceHeader read_slice(const Bytes& unit,const Syntax& syntax,bool first,bool& intra,SliceStarts* starts=nullptr) {
    const bool restart=(unit[0]&31)==RestartSlice,reference=unit[0]&0x60;
    const auto bytes=unescape(std::span(unit).subspan(1));
    Bits bits(bytes);
    SliceHeader slice;
    const auto start=bits.ue();
    const bool leads=start==0;
    const auto type=bits.ue()%5;
    intra&=type==2;
    // Slices of one picture may use different picture settings.
    const auto set=std::ranges::find(syntax.picture_sets,bits.ue(),&Syntax::PictureSet::id);
    require(set!=syntax.picture_sets.end(),"An H.264 picture uses settings that the file header doesn't hold.");
    slice.frame_number=bits.read(syntax.frame_number_bits);
    if (syntax.fields) slice.field=bits.flag();
    if (slice.field) slice.bottom_field=bits.flag();
    if (starts) {
        starts->structure=slice.field ? 1u+unsigned(slice.bottom_field) : 0u;
        starts->add(start,size_t(set-syntax.picture_sets.begin()));
    }
    if (restart) slice.restart_id=bits.ue();
    if (syntax.order_type==0) {
        slice.order_low=bits.read(syntax.order_bits);
        if (set->bottom_order && !slice.field) slice.bottom=bits.se();
    }
    // One stored sample must hold one whole picture.
    require(leads==first || (set->redundant && bits.ue()),"A stored H.264 sample doesn't hold exactly one picture.");
    if (!restart) return slice;
    if (leads==first && set->redundant) bits.ue();
    require(type==2 && reference && !slice.frame_number && slice.restart_id<=UINT16_MAX,"An H.264 keyframe is invalid.");
    slice.discards_earlier=bits.flag();
    return slice;
}
}

void read_h264_configuration(const Bytes& record,Syntax& syntax,PictureFacts& facts) {
    syntax.decoder_settings=record;
    require(record.size()>=7 && record[0]==1,"The H.264 file header is invalid.");
    syntax.length_bytes=(record[4]&3u)+1;
    require(syntax.length_bytes!=3,"The H.264 file header is invalid.");
    size_t at=6;
    const auto take=[&](unsigned kind) {
        require(record.size()-at>=2,"The H.264 file header is truncated.");
        const size_t size=size_t(record[at])<<8|record[at+1];
        at+=2;
        require(size>=4 && size<=record.size()-at && (record[at]&0x9f)==kind,"The H.264 file header is truncated.");
        syntax.parameter_sets.emplace_back(record.begin()+long(at),record.begin()+long(at+size));
        at+=size;
        return syntax.parameter_sets.back();
    };
    require((record[5]&31)==1,"This H.264 file changes its settings part way through, or keeps them outside the file header. "
                              "Use a master with one set of settings.");
    const auto sequence=take(SequenceSet);
    require(std::equal(sequence.begin()+1,sequence.begin()+4,record.begin()+1),"The H.264 file header disagrees with its own settings.");
    read_sequence_set(sequence,syntax,facts);
    require(at<record.size() && record[at],"The H.264 file header has no picture settings.");
    for (unsigned count=record[at++];count;--count) {
        read_picture_set(take(PictureSet),syntax);
    }
}

CodedPicture read_h264_picture(const File& file,Span sample,const Syntax& syntax,PictureDetails& details) {
    CodedPicture picture;
    std::optional<SliceHeader> slice;
    bool opening=true,intra=true;
    each_unit(file,sample,syntax.length_bytes,[&](Span place,const Bytes& unit) {
        require(!(unit[0]&0x80),"An H.264 unit is damaged.");
        const unsigned type=unit[0]&31u;
        if (type==SequenceEnd || type==StreamEnd) {
            require(slice && place.size==1,"The end of an H.264 stream is damaged.");
            const auto ending=type==StreamEnd ? Ending::Stream : Ending::Sequence;
            require(details.ending<ending,"A stored H.264 sample goes on after the end of its stream.");
            details.ending=ending;
            return;
        }
        require(details.ending==Ending::None,"A stored H.264 sample goes on after the end of its stream.");
        if (opening) picture.delimited=type==Message || type==SequenceSet || type==PictureSet || type==Delimiter;
        opening=false;
        if (type==Slice || type==RestartSlice) {
            require(!slice || picture.restart==(type==RestartSlice),"A stored H.264 sample mixes two kinds of picture.");
            picture.restart=type==RestartSlice;
            const auto header=read_slice(unit,syntax,!slice,intra,&details.slices);
            require(!slice || header==*slice,"A stored H.264 sample holds more than one picture.");
            slice=header;
            picture.reference|=(unit[0]&0x60)!=0;
            return;
        }
        require(type==Message || type==SequenceSet || type==PictureSet || type==Delimiter || type==Filler,
                "This H.264 file uses a feature that Hot/Splice doesn't support (unit type "+std::to_string(type)+").");
        // A message after the slices would belong to the next picture.
        require(!slice || type==Filler,"A stored H.264 sample holds more than one picture.");
        if (type==Delimiter || type==Filler) return;
        const auto whole=whole_unit(file,place);
        if (type==Message)
            each_message(std::span(whole).subspan(1),[&](uint32_t kind,const Bytes& data) { read_message(kind,data,syntax,picture,details.display_settings); });
        else require(std::ranges::find(syntax.parameter_sets,whole)!=syntax.parameter_sets.end(),
                     "This H.264 file changes its settings part way through. Use a master with one set of settings.");
    });
    require(slice.has_value(),"A stored H.264 sample holds no picture.");
    picture.entry=picture.restart || (picture.entry && intra);
    picture.restart_id=uint16_t(slice->restart_id);
    picture.discards_earlier=slice->discards_earlier;
    picture.order_low=slice->order_low;
    picture.bottom=slice->bottom;
    picture.frame_number=slice->frame_number;
    return picture;
}

namespace {
// Where the next start code is, or the end of the data.
size_t next_start(const Bytes& data,size_t at) {
    while (at+3<=data.size()) {
        const auto* one=static_cast<const uint8_t*>(std::memchr(data.data()+at+2,1,data.size()-at-2));
        if (!one) break;
        const auto place=size_t(one-data.data());
        if (!data[place-1] && !data[place-2]) return place-2;
        at=place-1;
    }
    return data.size();
}

// The slices of one frame, or of one field. Slices start at these blocks.
struct IntraField {
    SliceHeader header;
    std::vector<uint32_t> starts;
};

struct IntraPicture {
    CodedPicture coded;
    PictureDetails details;
    std::vector<IntraField> fields;
    Ending ending{}; // the stream ends after this picture
};

IntraPicture read_intra_picture(const Bytes& data,Syntax& syntax,PictureFacts& facts,bool first) {
    IntraPicture found;
    auto& picture=found.coded;
    auto at=next_start(data,0);
    require(at<data.size() && std::all_of(data.begin(),data.begin()+long(at),[](uint8_t byte) { return !byte; }),"An AVC-Intra picture doesn't begin with a start code.");
    bool sequence_set=false,picture_set=false;
    for (bool opening=true;at<data.size();opening=false) {
        const auto begin=at+3,next=next_start(data,begin);
        auto end=next;
        while (end>begin && !data[end-1]) --end; // padding
        const unsigned type=begin<end ? data[begin]&31u : 0;
        const auto ending=type==StreamEnd ? Ending::Stream : type==SequenceEnd ? Ending::Sequence : Ending::None;
        require((ending!=Ending::None ? end-begin==1 : end-begin>=2) && !(data[begin]&0x80),"An AVC-Intra unit is damaged.");
        at=next;
        require(found.ending==Ending::None || found.ending<ending,"A stored AVC-Intra unit goes on after the end of its stream.");
        // The check for missing slices comes later, and makes sure that the picture is whole.
        if (ending!=Ending::None) {
            require(!found.fields.empty(),"An AVC-Intra stream ends before its picture.");
            found.ending=ending;
            continue;
        }
        const bool slice=type==Slice || type==RestartSlice;
        const Bytes unit(data.begin()+long(begin),data.begin()+long(slice ? std::min(end,begin+64) : end));
        if (opening) picture.delimited=type==Message || type==SequenceSet || type==PictureSet || type==Delimiter;
        if (type==Delimiter || type==Filler) continue;
        if (type==SequenceSet || type==PictureSet) {
            if (found.fields.empty()) {
                if (type==SequenceSet) sequence_set=true;
                else picture_set=true;
                picture.settings=sequence_set && picture_set;
            }
            const bool known=std::ranges::find(syntax.parameter_sets,unit)!=syntax.parameter_sets.end();
            if (known) continue;
            mxf::supported(first && found.fields.empty() && (type==SequenceSet)==syntax.parameter_sets.empty(),"The AVC-Intra settings change part way through.");
            syntax.parameter_sets.push_back(unit);
            append32(syntax.decoder_settings,uint32_t(unit.size()));
            syntax.decoder_settings.insert(syntax.decoder_settings.end(),unit.begin(),unit.end());
            if (type==SequenceSet) read_sequence_set(unit,syntax,facts,true);
            else read_picture_set(unit,syntax);
            continue;
        }
        if (type==Message) {
            const auto previous=found.details.display_settings.size();
            each_message(std::span(unit).subspan(1),[&](uint32_t kind,const Bytes& message) { read_message(kind,message,syntax,picture,found.details.display_settings); });
            mxf::supported(found.fields.empty() || found.details.display_settings.size()==previous,
                           "The AVC-Intra display settings arrive after picture data. Export the file again.");
            continue;
        }
        mxf::supported(slice,"The AVC-Intra pictures use a feature that Hot/Splice doesn't support (unit type "+std::to_string(type)+").");
        mxf::supported(!syntax.picture_sets.empty(),"The first AVC-Intra picture doesn't hold the decoder settings (SPS and PPS). Export the file with them.");
        const auto start=Bits(unescape(std::span(unit).subspan(1))).ue();
        if (!start) found.fields.emplace_back();
        require(!found.fields.empty() && found.fields.size()<=2,"A stored AVC-Intra unit doesn't hold exactly one picture.");
        auto& field=found.fields.back();
        bool intra=true;
        const auto header=read_slice(unit,syntax,field.starts.empty(),intra);
        // Only the second field may leave out the restart mark. It belongs to the first.
        mxf::supported(intra && (unit[0]&0x60) && (type==RestartSlice || (found.fields.size()==2 && !header.frame_number)),
                        "The AVC pictures depend on each other. Only AVC-Intra, where every picture stands alone, is supported.");
        require(field.starts.empty() ? !start : start>field.starts.back() && header==field.header,"The slices of an AVC-Intra picture are out of order.");
        field.header=header;
        field.starts.push_back(start);
    }
    require(!found.fields.empty(),"A stored AVC-Intra unit holds no picture.");
    const auto& top=found.fields.front().header;
    mxf::supported(found.fields.size()==(top.field ? 2 : 1),"An AVC-Intra field is stored apart from its frame.");
    require(found.fields.size()==1 || (found.fields[1].header.field && found.fields[1].header.bottom_field!=top.bottom_field),
            "The two fields of an AVC-Intra picture don't belong together.");
    picture.type='I';
    picture.restart=picture.entry=picture.reference=true;
    picture.restart_id=uint16_t(top.restart_id);
    picture.discards_earlier=top.discards_earlier;
    picture.order_low=top.order_low;
    picture.bottom=top.bottom;
    return found;
}
}

std::shared_ptr<Stream> read_avc_intra(const File& file,Track& track,std::string_view name,const Callbacks& callbacks,hotsplice_phase phase) {
    constexpr uint64_t largest=32*1024*1024;
    auto stream=std::make_shared<Stream>();
    stream->syntax.name=name;
    auto& facts=track.picture;
    std::vector<IntraField> layout;
    const auto same_layout=[&](const std::vector<IntraField>& fields) {
        return std::ranges::equal(fields,layout,[](const IntraField& a,const IntraField& b) {
            return a.starts==b.starts && a.header.field==b.header.field && a.header.bottom_field==b.header.bottom_field;
        });
    };
    bool every_start=true,timing=false;
    for (size_t i=0;i<track.frames.size();++i) {
        callbacks.check();
        const auto span=track.frames[i];
        require(span.size>8 && span.size<=largest,"An AVC-Intra picture has an invalid size.");
        auto found=read_intra_picture(file.read(span.offset,size_t(span.size)),stream->syntax,facts,!i);
        const bool ended=found.ending!=Ending::None;
        mxf::supported(!ended || i+1==track.frames.size(),"The AVC-Intra stream ends before the last picture.");
        stream->ended=ended;
        if (!i) layout=found.fields;
        // These encoders cut every picture the same way, so a missing slice shows.
        require(same_layout(found.fields),"An AVC-Intra picture is incomplete, or is divided differently from the first one.");
        auto& picture=found.coded;
        const auto top_first=[](const IntraField& field) { return field.header.field ? !field.header.bottom_field : field.header.bottom>=0; };
        const auto scan=!stream->syntax.fields ? PictureScan::Progressive : top_first(found.fields.front()) ? PictureScan::TopFieldFirst : PictureScan::BottomFieldFirst;
        require(!i || scan==facts.scan,"The AVC-Intra field order changes part way through.");
        facts.scan=scan;
        if (auto& settings=found.details.display_settings;!settings.empty()) {
            auto& all=stream->display_settings;
            auto place=std::ranges::find(all,settings);
            if (place==all.end()) {
                mxf::supported(all.size()<4096,"The AVC-Intra display settings keep changing.");
                place=all.insert(all.end(),std::move(settings));
            }
            picture.display_settings=uint16_t(place-all.begin());
        }
        timing|=(picture.carried&BufferTiming)!=0;
        every_start&=(picture.carried&BufferStart)!=0;
        stream->pictures.push_back(picture);
        stream->shown.push_back(uint32_t(i));
        stream->cuts.push_back(uint32_t(i));
        callbacks.update(phase,i+1,track.frames.size());
    }
    // Buffer times count from the last picture that starts a buffer. When each one does, any two pictures can meet.
    stream->buffer_timing=timing && !every_start;
    stream->sync.assign(stream->pictures.size(),true);
    stream->ends=stream->cuts;
    facts.codec=PictureCodec::AvcIntra;
    track.width=facts.width;
    track.height=facts.height;
    return stream;
}

void check_intra_settings(const Track& master,std::span<const PictureEdit> edits) {
    for (const auto& edit:edits) {
        const auto& fix=*edit.donor->tracks[Video].coded;
        constexpr auto display="The AVC-Intra pictures carry different display settings. Match the master's settings and export the fix again.";
        const auto prefix=[](const Stream& stream,uint64_t first) {
            return std::any_of(stream.pictures.begin(),stream.pictures.begin()+long(first),
                               [](const CodedPicture& picture) { return picture.display_settings!=0; });
        };
        if (prefix(*master.coded,edit.stored.first) || prefix(fix,edit.stored.donor_first)) {
            require(edit.stored.first==edit.stored.donor_first,display);
            for (uint64_t i=0;i<edit.stored.first;++i)
                require(master.coded->display_settings[master.coded->pictures[i].display_settings]==
                        fix.display_settings[fix.pictures[i].display_settings],display);
        }
        for (auto i=edit.stored.first;i<edit.stored.end;++i) {
            const auto& before=master.coded->pictures[i];
            const auto& after=fix.pictures[edit.stored.donor_first+i-edit.stored.first];
            require(!before.settings || after.settings,
                    "The master stores its decoder settings (SPS and PPS) with frame "+std::to_string(i)+
                    ", and the fix doesn't. Export the fix with AVC-Intra headers in every picture.");
            require(master.coded->display_settings[before.display_settings]==fix.display_settings[after.display_settings],
                    display);
        }
    }
}
}
