// SPDX-License-Identifier: GPL-3.0-only
// The parts of ITU-T H.262 that say which pictures stand alone and in which order they are shown.
#include "mpeg2.hpp"
#include "bits.hpp"
#include "h26x.hpp"
#include "../engine.hpp"
#include "../mxf.hpp"

namespace patch::mpeg2 {
namespace {
using h26x::Bits;
using mxf::supported;

enum Code : uint8_t { PictureStart=0, FirstSlice=1, LastSlice=0xaf, UserData=0xb2, SequenceStart=0xb3, Extension=0xb5, SequenceEnd=0xb7, GroupStart=0xb8 };
enum ExtensionKind : uint32_t { SequenceExtension=1, SequenceDisplay=2, Matrices=3, PictureDisplay=7, PictureCoding=8 };
constexpr uint64_t max_picture=64*1024*1024;

struct Header {
    std::optional<Bytes> sequence; // the settings that every copy of the sequence header has to repeat
    bool group{},closed{},broken{};
    bool ended{}; // the stream ends after this picture
    uint32_t place{}; // display position in its group
    char type{};
    bool frame_shown_whole{},top_first{};
    uint8_t carried{};
    Bytes display_settings;
    StoredClock clock;
};

struct Sequence {
    uint32_t width{},height{},rate{},chroma{},profile{},bit_rate{},buffer{};
    bool progressive{};
};

// How many labels a clock has counted since midnight. At more than 30 fps each label names two frames.
// Nothing for a label that the clock never shows, or with any flag set but drop-frame.
std::optional<uint32_t> count_labels(const StoredClock& clock,uint32_t rate_code) {
    constexpr std::array<uint32_t,9> labels{0,24,24,25,30,30,25,30,30};
    const auto per_second=labels.at(rate_code);
    const auto& v=clock.value;
    const auto digits=[](unsigned byte,unsigned tens) { return (byte>>4&tens)*10+(byte&15); };
    const unsigned minute=uint8_t(v[2]<<1 | v[3]>>7),hour=uint8_t(v[3]<<1 | v[4]>>7);
    for (const unsigned byte:{unsigned(v[0]),unsigned(v[1]),minute,hour}) if ((byte&15)>9) return {};
    if (!per_second || v[0]&0x80 || v[1]&0x80 || minute&0x80 || hour&0xc0) return {};
    const bool drop=v[0]&0x40;
    const auto frames=digits(v[0],3),seconds=digits(v[1],7),minutes=digits(minute,7),hours=digits(hour,3);
    if (frames>=per_second || seconds>=60 || minutes>=60 || hours>=24) return {};
    if (drop && ((rate_code!=4 && rate_code!=7) || (!seconds && frames<2 && minutes%10))) return {};
    const auto passed=hours*60+minutes;
    return (passed*60+seconds)*per_second+frames-(drop ? 2*(passed-passed/10) : 0);
}

// The one form of SMPTE 328M timecode that is supported: one "time code 1" with no user data, and nothing else.
std::optional<StoredClock> read_clock(std::span<const uint8_t> data) {
    constexpr std::array<uint8_t,3> start{0,1,3};
    constexpr std::array<uint8_t,4> end{0,0x20,0,0x10};
    if (data.size()!=12 || !std::ranges::equal(data.first(3),start) || !std::ranges::equal(data.last(4),end) ||
        !(data[5]&0x80) || (data[7]&0x7f)!=0x40) return {};
    StoredClock clock;
    std::ranges::copy(data.subspan(3,5),clock.value.begin());
    return clock;
}

// Encoders sign their streams with plain text. Captions, clocks and anything else are the program's.
void read_user_data(std::span<const uint8_t> data,Header& header) {
    while (!data.empty() && !data.back()) data=data.first(data.size()-1);
    const auto starts=[&](std::string_view tag) { return data.size()>=tag.size() && std::equal(tag.begin(),tag.end(),data.begin()); };
    if (starts("DTG1")) { // active picture area
        append32(header.display_settings,UserData);
        append32(header.display_settings,uint32_t(data.size()));
        header.display_settings.insert(header.display_settings.end(),data.begin(),data.end());
    } else if (starts("GA94")) header.carried|=h26x::BroadcastData;
    // SMPTE 328M: a header of 1, then data 3 or 4, a timecode. Reader takes the supported form.
    else if (data.size()>2 && !data[0] && data[1]==1 && (data[2]==3 || data[2]==4)) header.carried|=h26x::PictureClock;
    else if (!std::ranges::all_of(data,[](uint8_t c) { return c>=32 && c<127; })) header.carried|=h26x::Unrecognized;
}

Sequence read_sequence(const Bytes& start,Bytes& settings) {
    Bits bits(start);
    Sequence sequence;
    sequence.width=bits.read(12);
    sequence.height=bits.read(12);
    const auto aspect=bits.read(4);
    sequence.rate=bits.read(4);
    sequence.bit_rate=bits.read(18);
    bits.read(1);
    sequence.buffer=bits.read(10);
    const auto constrained=bits.read(1);
    // The weighting matrices may differ from one copy to the next. H.262 6.1.1.6.
    for (int matrix=0;matrix<2;++matrix) if (bits.flag()) for (int i=0;i<64;++i) bits.read(8);
    for (const auto value:{aspect,sequence.rate,constrained}) append32(settings,value);
    return sequence;
}

void read_sequence_extension(const Bytes& data,Sequence& sequence,Bytes& settings,bool d10) {
    Bits bits(data);
    bits.read(4);
    sequence.profile=bits.read(8);
    sequence.progressive=bits.flag();
    sequence.chroma=bits.read(2);
    sequence.width|=bits.read(2)<<12;
    sequence.height|=bits.read(2)<<12;
    sequence.bit_rate|=bits.read(12)<<18;
    bits.read(1);
    sequence.buffer|=bits.read(8)<<10;
    const auto low_delay=bits.flag();
    supported(!low_delay || d10,"The MPEG-2 pictures use the low delay mode.");
    supported(!bits.read(2) && !bits.read(5),"The MPEG-2 frame rate is coded with an extension.");
    supported(sequence.chroma==1 || sequence.chroma==2,"MPEG-2 pictures have to be 4:2:0 or 4:2:2.");
    for (const auto value:{sequence.width,sequence.height,sequence.profile,uint32_t(sequence.progressive),sequence.chroma,sequence.bit_rate,sequence.buffer,uint32_t(low_delay)})
        append32(settings,value);
}

void read_picture_coding(const Bytes& data,Header& header) {
    Bits bits(data);
    bits.read(22); // extension kind, motion ranges and DC precision
    supported(bits.read(2)==3,"The MPEG-2 pictures are coded as separate fields. Hot/Splice needs whole frames.");
    header.top_first=bits.flag();
    bits.read(5);
    supported(!bits.flag(),"The MPEG-2 pictures ask for repeated fields. Hot/Splice doesn't support that.");
    bits.read(1);
    header.frame_shown_whole=bits.flag();
}

// One stored picture is a row of units, each behind a start code. Exactly one picture with all of its rows has to be there.
class Reader {
public:
    Reader(const Bytes& bytes,bool d10) : bytes_(bytes),d10_(d10) {}

    Header read(std::optional<Sequence>& sequence) {
        size_t next=0;
        require(find(0)==0,"An MPEG-2 picture doesn't begin with a start code.");
        for (auto at=size_t(0);at!=bytes_.size();at=next) {
            next=find(at+4);
            unit(bytes_[at+3],at+4,next,sequence);
        }
        require(coding_ && row_ && row_==rows(*sequence),"An MPEG-2 picture is incomplete.");
        return std::move(header_);
    }

private:
    const Bytes& bytes_;
    const bool d10_;
    Header header_;
    bool picture_{},coding_{},sequence_open_{},stream_sequence_{};
    unsigned row_{};

    // The next start code, or the end.
    size_t find(size_t from) const {
        const auto size=bytes_.size();
        for (auto at=from+2;at<size;) {
            if (bytes_[at]>1) at+=3;
            else if (bytes_[at]==1 && !bytes_[at-1] && !bytes_[at-2]) {
                require(at+1<size,"An MPEG-2 picture is truncated.");
                return at-2;
            } else ++at;
        }
        return size;
    }

    static unsigned rows(const Sequence& sequence) {
        return sequence.progressive ? (sequence.height+15)/16 : (sequence.height+31)/32*2;
    }

    Bytes part(size_t from,size_t end) const { return {bytes_.begin()+long(from),bytes_.begin()+long(end)}; }

    void unit(uint8_t code,size_t from,size_t end,std::optional<Sequence>& sequence) {
        require(!header_.ended,"A stored MPEG-2 unit goes on after the end of its stream.");
        if (code>=FirstSlice && code<=LastSlice) {
            require(coding_ && sequence && code-row_<=1 && end-from>=2,"An MPEG-2 picture has missing or misplaced rows.");
            row_=code;
            return;
        }
        if (code==SequenceEnd) {
            require(std::all_of(bytes_.begin()+long(from),bytes_.begin()+long(end),[](uint8_t byte) { return !byte; }),"An MPEG-2 stream has data after its end.");
            header_.ended=true; // read() checks that every row came first
            return;
        }
        require(!row_,"A stored MPEG-2 unit holds more than one picture.");
        if (code!=Extension) require(!sequence_open_,"An MPEG-2 sequence header is incomplete.");
        switch (code) {
        case SequenceStart: {
            require(!header_.sequence && !header_.group && !picture_,"The MPEG-2 headers are out of order.");
            sequence=read_sequence(part(from,end),header_.sequence.emplace());
            sequence_open_=stream_sequence_=true;
            return;
        }
        case GroupStart: {
            require(!header_.group && !picture_,"The MPEG-2 headers are out of order.");
            const auto data=part(from,end);
            Bits bits(data);
            bits.read(25); // the encoder's own timecode
            header_.group=true;
            header_.closed=bits.flag();
            header_.broken=bits.flag();
            return;
        }
        case PictureStart: {
            require(!picture_,"A stored MPEG-2 unit holds more than one picture.");
            const auto data=part(from,end);
            Bits bits(data);
            header_.place=bits.read(10);
            const auto type=bits.read(3);
            require(type>=1 && type<=3,"An MPEG-2 picture has an unknown kind.");
            header_.type="?IPB"[type];
            bits.read(16);
            bits.read(type==1 ? 0 : type==2 ? 4 : 8);
            supported(!bits.flag(),"The MPEG-2 pictures carry extra header information.");
            picture_=true;
            return;
        }
        case Extension: return extension(from,end,sequence);
        case UserData: {
            const auto data=std::span(bytes_).subspan(from,end-from);
            const auto clock=read_clock(data);
            // It belongs right in front of the first row.
            if (!clock || !coding_ || header_.clock.at || end+3>=bytes_.size() || bytes_[end+3]!=FirstSlice) return read_user_data(data,header_);
            header_.clock=*clock;
            header_.clock.at=uint32_t(from+3);
            return;
        }
        default: throw mxf::Unsupported("The MPEG-2 pictures use a kind of data that Hot/Splice doesn't support.");
        }
    }

    void extension(size_t from,size_t end,std::optional<Sequence>& sequence) {
        require(from<end,"An MPEG-2 header is truncated.");
        const auto kind=uint32_t(bytes_[from]>>4);
        const auto data=part(from,end);
        if (sequence_open_) {
            supported(kind==SequenceExtension,"The pictures are MPEG-1.");
            read_sequence_extension(data,*sequence,*header_.sequence,d10_);
            sequence_open_=false;
        } else if (!picture_) {
            supported(stream_sequence_ && kind==SequenceDisplay && !header_.group,"The MPEG-2 sequence uses an unsupported extension.");
            auto settings=data;
            while (!settings.empty() && !settings.back()) settings.pop_back();
            header_.sequence->insert(header_.sequence->end(),settings.begin(),settings.end());
        } else if (!coding_) {
            require(kind==PictureCoding,"An MPEG-2 picture has no coding header.");
            read_picture_coding(data,header_);
            coding_=true;
        } else {
            supported(kind==Matrices || kind==PictureDisplay,"The MPEG-2 pictures use an unsupported extension.");
            if (kind==Matrices) return;
            append32(header_.display_settings,Extension);
            append32(header_.display_settings,uint32_t(data.size()));
            header_.display_settings.insert(header_.display_settings.end(),data.begin(),data.end());
        }
    }
};

struct Group { size_t first{},end{}; bool leading{}; };

// The places in one group have to count every picture once, and each one's neighbors have to be stored before it.
Group read_group(const std::vector<Header>& headers,size_t first,std::vector<uint32_t>& shown) {
    constexpr auto wrong="The MPEG-2 pictures are missing or stored in the wrong order.";
    Group group{first,first+1};
    while (group.end<headers.size() && !headers[group.end].group) ++group.end;
    require(headers[first].type=='I',"A group of MPEG-2 pictures doesn't start with a whole picture.");
    std::vector<bool> used(group.end-first);
    int64_t earlier=-1,latest=-1;
    for (auto i=first;i<group.end;++i) {
        const auto place=int64_t(headers[i].place);
        require(size_t(place)<used.size() && !used[size_t(place)],wrong);
        used[size_t(place)]=true;
        shown[i]=uint32_t(first+size_t(place));
        if (headers[i].type=='B') {
            require(place<latest && (place>earlier || earlier<0),wrong);
            group.leading|=earlier<0;
        } else {
            require(place>latest,wrong);
            earlier=latest;
            latest=place;
        }
    }
    return group;
}

// One index entry is a display position's distance to its stored picture, then a stored picture's distance to the
// whole picture where decoding starts, and its kind.
void check_index(const std::vector<Header>& headers,const std::vector<Group>& groups,std::span<const std::array<uint8_t,3>> index,h26x::Stream& stream) {
    constexpr uint8_t jump=0x80,sequence=0x40,predicted=0x30;
    if (index.empty()) {
        supported(std::ranges::all_of(headers,[](const Header& header) { return header.type=='I'; }),"The MXF index has no entry for each MPEG-2 picture.");
        stream.sync.assign(headers.size(),true);
        return;
    }
    require(index.size()==headers.size(),"The MXF index doesn't cover every MPEG-2 picture.");
    for (size_t g=0;g<groups.size();++g) {
        const auto& group=groups[g];
        const auto earliest=group.leading && !headers[group.first].closed && g ? groups[g-1].first : group.first;
        for (auto i=group.first;i<group.end;++i) {
            const auto shown=stream.shown[i];
            require(int64_t(i)-int64_t(shown)==int8_t(index[shown][0]),"The MXF index gives another display order than the MPEG-2 pictures.");
            const auto start=int64_t(i)+int8_t(index[i][1]);
            const auto flags=index[i][2];
            const bool whole=headers[i].type=='I',leading=headers[i].type=='B' && stream.shown[i]<stream.shown[group.first];
            require(whole ? start==int64_t(i) : start>=int64_t(leading ? earliest : group.first) && start<int64_t(i) && headers[size_t(start)].type=='I',
                    "The MXF index sends players to the wrong MPEG-2 picture.");
            require(whole==!(flags&predicted),"The MXF index gives an MPEG-2 picture another kind.");
            stream.sync.push_back(flags&jump);
            if (((flags&jump) && !whole) || ((flags&sequence) && !headers[i].sequence)) stream.wrong_entries.push_back(uint32_t(i));
        }
    }
}

// What a player still holds after it takes a picture out and reads until the next one. Below zero, the picture came too late.
double take_picture(const Track& track,double held,uint64_t size) {
    const auto& stream=*track.coded;
    held-=8*double(size);
    return held<0 ? held : std::min(double(stream.buffer_bits),held+double(stream.bits_per_second)*track.delta/track.scale);
}
}

void read_pictures(const File& file,Track& track,std::span<const std::array<uint8_t,3>> index,const Limits& limits,
                   const Callbacks& callbacks,hotsplice_phase phase,unsigned d10) {
    auto stream=std::make_shared<h26x::Stream>();
    constexpr std::string_view imx[]{"D-10 / IMX 50","D-10 / IMX 40","D-10 / IMX 30"};
    stream->syntax.name=d10 ? imx[(d10-1)/2] : "MPEG-2";
    std::vector<Header> headers;
    headers.reserve(track.frames.size());
    std::optional<Sequence> sequence;
    std::optional<bool> top_first;
    for (size_t i=0;i<track.frames.size();++i) {
        callbacks.check();
        const auto span=track.frames[i];
        require(span.size>8 && span.size<=max_picture,"An MPEG-2 picture has an invalid size.");
        const auto bytes=file.read(span.offset,size_t(span.size));
        auto header=Reader(bytes,d10!=0).read(sequence);
        if (d10) {
            const bool pal=d10%2!=0;
            require(header.sequence && header.group && header.type=='I' && !header.place && !header.broken &&
                    sequence->profile==0x85 && sequence->chroma==2 && !sequence->progressive &&
                    sequence->width==720 && sequence->height==(pal ? 608u : 512u) &&
                    sequence->bit_rate==(50-(d10-1)/2*10)*2500u && header.top_first && !header.frame_shown_whole,
                    "D-10 needs self-contained 4:2:2 Main Level pictures with the labelled raster, bitrate and top field first.");
        }
        if (!i) {
            require(header.sequence && header.group,"The first MPEG-2 picture has no sequence header.");
            stream->syntax.decoder_settings=*header.sequence;
        }
        supported(!header.sequence || *header.sequence==stream->syntax.decoder_settings,"The MPEG-2 settings change part way through.");
        if (!header.frame_shown_whole) {
            require(!sequence->progressive,"The MPEG-2 pictures disagree about their scan.");
            supported(top_first.value_or(header.top_first)==header.top_first,"The MPEG-2 field order changes part way through.");
            top_first=header.top_first;
        }
        supported(d10 || !header.ended || i+1==track.frames.size(),"The MPEG-2 stream ends before the last picture.");
        stream->ended=!d10 && header.ended;
        if (header.clock.at) {
            if (count_labels(header.clock,sequence->rate)) {
                stream->clocks.resize(track.frames.size());
                stream->clocks[i]=header.clock;
            } else header.carried|=h26x::PictureClock;
        }
        h26x::CodedPicture picture;
        picture.type=header.type;
        picture.delimited=true;
        picture.carried=header.carried;
        if (!header.display_settings.empty()) {
            auto& all=stream->display_settings;
            auto found=std::ranges::find(all,header.display_settings);
            if (found==all.end()) {
                supported(all.size()<4096,"The MPEG-2 display settings keep changing.");
                found=all.insert(all.end(),header.display_settings);
            }
            picture.display_settings=uint16_t(found-all.begin());
        }
        stream->pictures.push_back(picture);
        headers.push_back(std::move(header));
        callbacks.update(phase,i+1,track.frames.size());
    }
    stream->shown.resize(headers.size());
    std::vector<Group> groups;
    for (size_t first=0;first<headers.size();first=groups.back().end) groups.push_back(read_group(headers,first,stream->shown));
    check_index(headers,groups,index,*stream);
    supported(!groups.front().leading || headers.front().closed,"The first pictures need others from before the start of the file.");
    for (const auto& group:groups) {
        const auto& first=headers[group.first];
        const auto at=uint32_t(group.first);
        const bool alone=(!group.leading || first.closed) && first.sequence.has_value();
        stream->ends.push_back(at);
        stream->pictures[at].starts_group=true;
        stream->pictures[at].restart=alone;
        stream->pictures[at].broken=first.broken && group.leading && !first.closed;
        if (alone && stream->sync[at]) stream->cuts.push_back(at);
    }
    stream->group_limits=limits;
    stream->rate_code=sequence->rate;
    stream->bits_per_second=uint64_t(sequence->bit_rate)*400;
    stream->buffer_bits=uint64_t(sequence->buffer)*16*1024;
    constexpr std::array<std::array<uint32_t,2>,9> rates{{{0,1},{24000,1001},{24,1},{25,1},{30000,1001},{30,1},{50,1},{60000,1001},{60,1}}};
    require(sequence->rate && sequence->rate<rates.size() &&
            uint64_t(rates[sequence->rate][0])*track.delta==uint64_t(rates[sequence->rate][1])*track.scale,"The MXF and its MPEG-2 pictures give different frame rates.");
    require(sequence->width && sequence->height && sequence->width<=4096 && sequence->height<=4096,"The MPEG-2 picture size is invalid.");
    auto& picture=track.picture;
    picture.codec=PictureCodec::Mpeg2;
    picture.width=track.width=uint16_t(sequence->width);
    picture.height=track.height=uint16_t(sequence->height);
    picture.depth=8;
    picture.chroma=sequence->chroma==1 ? PictureChroma::Yuv420 : PictureChroma::Yuv422;
    picture.scan=!top_first ? PictureScan::Progressive : *top_first ? PictureScan::TopFieldFirst : PictureScan::BottomFieldFirst;
    stream->syntax.profile=sequence->profile>>4&7;
    stream->syntax.level=sequence->profile&15;
    if (sequence->profile&0x80) stream->syntax.profile=0; // an escape value: 4:2:2 at this level
    track.coded=stream;
    if (d10 || !stream->bits_per_second || !stream->buffer_bits) return;
    auto held=double(stream->buffer_bits);
    for (const auto& frame:track.frames) {
        held=take_picture(track,held,frame.size);
        if (held<0) {
            stream->held.clear();
            return;
        }
        stream->held.push_back(held);
    }
}

namespace {
// The kinds of picture in a run, with group starts marked.
std::string pattern(const h26x::Stream& stream,uint64_t first,uint64_t end) {
    std::string text;
    for (auto i=first;i<end;++i) {
        if (stream.pictures[i].starts_group) text+='|';
        text+=stream.pictures[i].type;
    }
    return text;
}

// Whether the groups really are alike. Some writers say so when they aren't. The last group may be cut short.
bool equal_groups(const h26x::Stream& stream) {
    const auto& starts=stream.ends;
    const auto count=stream.pictures.size();
    const auto first=pattern(stream,0,starts.size()>1 ? starts[1] : count);
    for (size_t i=1;i<starts.size();++i) {
        const bool last=i+1==starts.size();
        const auto text=pattern(stream,starts[i],last ? count : starts[i+1]);
        if (text!=first && !(last && text.size()<first.size())) return false;
    }
    return true;
}

void check_limits(const h26x::Stream& master,const h26x::Stream& fix,Range range) {
    const auto& limits=master.group_limits;
    const auto end=range.donor_first+range.end-range.first;
    if (limits.equal_groups && equal_groups(master))
        require(pattern(master,range.first,range.end)==pattern(fix,range.donor_first,end),
                "The master says that all of its picture groups have the same layout, and the fix's differ. Match the master's GOP length and B-frame setting.");
    uint64_t length=0;
    uint32_t between=0;
    for (auto i=range.donor_first;i<end;++i) {
        const auto& picture=fix.pictures[i];
        if (picture.starts_group) length=0;
        between=picture.type=='B' ? between+1 : 0;
        require(!picture.starts_group || picture.restart || !limits.closed_groups,
                "The master says that all of its picture groups are closed, and some of the fix's are open. Export the fix with closed GOPs.");
        require(!limits.longest_group || ++length<=limits.longest_group,
                "The fix's picture groups are longer than the master allows. Match the master's GOP length.");
        require(!limits.most_between || between<=limits.most_between,"The fix uses more B-frames in a row than the master allows. Match the master's B-frame setting.");
        require(!picture.broken,"The fix has a broken join between two picture groups. Export it again in one piece.");
    }
}

bool has_clock(const h26x::Stream& stream,uint64_t stored) { return !stream.clocks.empty() && stream.clocks[size_t(stored)].at; }

// The stored picture that is shown at a frame. Shown places stay inside their group, so it is never far.
size_t stored_at(const h26x::Stream& stream,uint64_t frame) {
    auto first=size_t(frame);
    while (!stream.pictures[first].starts_group) --first;
    while (stream.shown[first]!=frame) ++first;
    return first;
}

// Copying the master's timecode by shown frame is right only if it counts shown frames, through the range and the frame
// on each side. Vegas starts again at zero in every group. Then the new groups have to start where the old ones did.
void check_clocks(const h26x::Stream& master,const h26x::Stream& fix,Range range) {
    uint64_t with=0,fixed=0;
    for (auto i=range.first;i<range.end;++i) with+=has_clock(master,i);
    for (auto i=range.donor_first;i<range.donor_first+range.end-range.first;++i) fixed+=has_clock(fix,i);
    if (!with && !fixed) return;
    const auto count=range.end-range.first;
    constexpr auto advice=" Export the fix with the application and settings that made the master.";
    require(with!=0,std::string("The fix's pictures hold their own timecode, and the master's pictures have none.")+advice);
    require(with==count,"Only some of the master's pictures in this range hold a timecode, so Hot/Splice can't give the new ones theirs.");
    require(fixed==count,std::string("The master's pictures hold their own timecode, and some or all of the fix's pictures have none.")+advice);
    constexpr auto jumps="The timecode inside the master's pictures doesn't count its frames in order here, so Hot/Splice can't tell which one a new picture needs.";
    const bool pairs=master.rate_code>5;
    const auto first=range.first ? range.first-1 : 0,end=std::min<uint64_t>(range.end+1,master.pictures.size());
    std::optional<uint32_t> before;
    std::optional<bool> second; // of the two frames that share a label
    bool restarts=false;
    for (auto frame=first;frame<end;++frame) {
        const auto stored=stored_at(master,frame);
        require(has_clock(master,stored),jumps);
        const auto& clock=master.clocks[stored];
        const auto now=*count_labels(clock,master.rate_code);
        if (before) {
            // Drop-frame clocks count fewer labels in a day.
            const auto per_second=master.rate_code==3 || master.rate_code==6 ? 25U : master.rate_code<3 ? 24U : 30U;
            const auto day=clock.value[0]&0x40 ? 2589408U : 86400U*per_second;
            const bool next=now==(*before+1)%day,same=now==*before;
            if (pairs && same && second!=true) second=true;
            else if (next && (!pairs || second!=false)) second=false;
            else {
                require(!now && master.pictures[size_t(frame)].starts_group,jumps);
                second=false;
                restarts=true;
            }
        }
        before=now;
    }
    for (uint64_t i=0;restarts && i<count;++i)
        require(master.pictures[size_t(range.first+i)].starts_group==fix.pictures[size_t(range.donor_first+i)].starts_group,
                "The timecode inside the master's pictures starts again in every picture group, so the fix needs its groups at the same frames. "
                "Match the master's GOP length.");
}
}

bool holds_clocks(const Track& master,std::span<const PictureEdit> edits) {
    return master.coded && std::ranges::any_of(edits,[&](const auto& edit) { return has_clock(*master.coded,edit.stored.first); });
}

std::vector<StoredClock> new_clocks(const Track& master,const PictureEdit& edit) {
    const auto& range=edit.stored;
    const auto& before=*master.coded;
    const auto& fix=*edit.donor->tracks[Video].coded;
    std::vector<StoredClock> clocks;
    if (!has_clock(before,range.first)) return clocks;
    for (auto i=range.donor_first;i<range.donor_first+range.end-range.first;++i) {
        auto clock=fix.clocks.at(size_t(i));
        clock.value=before.clocks.at(stored_at(before,fix.shown[size_t(i)]-range.donor_first+range.first)).value;
        clocks.push_back(clock);
    }
    return clocks;
}

void check_edits(const Track& master,std::span<const PictureEdit> edits) {
    const auto& stream=*master.coded;
    if (edits.empty()) return;
    for (const auto& edit:edits) {
        const auto& fix=*edit.donor->tracks[Video].coded;
        check_limits(stream,fix,edit.stored);
        check_clocks(stream,fix,edit.stored);
    }
    // The master says nothing about its buffer, or breaks its own limits.
    if (stream.held.empty()) return;
    auto held=double(stream.buffer_bits);
    for (size_t e=0;e<edits.size();++e) {
        const auto& range=edits[e].stored;
        const auto& fix=edits[e].donor->tracks[Video].frames;
        const auto next=e+1<edits.size() ? edits[e+1].stored.first : master.frames.size();
        if (!e) held=range.first ? stream.held[range.first-1] : held;
        for (auto i=range.first;i<next;++i) {
            const bool replaced=i<range.end;
            held=take_picture(master,held,replaced ? fix[range.donor_first+i-range.first].size : master.frames[i].size);
            if (held<0) throw std::runtime_error("The new pictures hold more data than the master's bit rate can deliver in time, first at frame "+std::to_string(i)+
                                                 ". Export the fix with the master's bit rate.");
            // From here on a player holds at least as much as it does in the master, which never runs dry.
            if (i+1>=range.end && held>=stream.held[i]) {
                held=stream.held[next-1];
                break;
            }
        }
    }
}
}
