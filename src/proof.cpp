// SPDX-License-Identifier: GPL-3.0-only
// Keep this file independent. It must not use Movie, Track, Wave, AudioSplice or the writer's maps.
#include "proof.hpp"
#include "engine.hpp"
#ifdef HOTSPLICE_MXF_WRITE
#include "mxf_verify.hpp"
#endif
#include <algorithm>
#include <cstring>
#include <map>

namespace patch {
namespace {

constexpr size_t block_bytes=1024*1024;

struct Extent {
    uint64_t offset,size,first,count; // file bytes, then samples
};

struct Words {
    unsigned channels{},bytes{};
    bool big_endian{};
    unsigned frame() const { return channels*bytes; }
};

struct StoredTrack {
    std::string handler;
    uint64_t samples{},ticks{},length{};
    std::vector<int64_t> delays; // display time minus decode time, for pictures
    std::vector<Extent> extents;
    BoxExtent table,descriptions,header,media_header;
    std::optional<BoxExtent> edits;
};

uint64_t number(const File& file,uint64_t at,uint64_t limit,size_t count) {
    std::array<uint8_t,8> bytes{};
    require(at<=limit && limit-at>=count,"Second check: a table is truncated.");
    file.read(at,bytes.data(),count);
    return big_endian(bytes.data(),count);
}

// A full box that holds a count and fixed-size rows.
struct Rows {
    Bytes bytes;
    uint64_t count;
    size_t width;
    Rows(const File& file,const BoxExtent& box,uint64_t skip,size_t row) : width(row) {
        count=number(file,box.body()+skip,box.end(),4);
        const auto body=box.end()-box.body()-skip-4;
        require(count<=body/row && count*row==body,"Second check: a sample table has the wrong length.");
        bytes=file.read(box.body()+skip+4,size_t(body));
    }
    uint64_t at(uint64_t row,size_t field,size_t size) const { return big_endian(bytes.data()+row*width+field,size); }
};

BoxExtent need(const File& file,const BoxExtent& parent,std::string_view type,const Callbacks& callbacks) {
    const auto box=find_box(file,parent.body(),parent.end(),type,callbacks);
    require(box.has_value(),"Second check: a required index box is missing.");
    return *box;
}

std::string tag(const File& file,uint64_t at) {
    const auto bytes=file.read(at,4);
    return {bytes.begin(),bytes.end()};
}

// Follow boxes to their end or to a zero terminator.
template<class Visit>
void each_box(const File& file,uint64_t at,uint64_t end,Visit visit) {
    while (end-at>=8 && number(file,at,end,4)) {
        const auto box=next_box(file,at,end);
        visit(box);
        at=box.end();
    }
}

bool is_pcm(std::string_view codec) {
    constexpr std::string_view codecs[]{"sowt","twos","in24","in32","fl32","lpcm"};
    return std::find(std::begin(codecs),std::end(codecs),codec)!=std::end(codecs);
}

Words sample_words(const File& file,const BoxExtent& descriptions) {
    const auto entry=descriptions.body()+8;
    const auto end=entry+number(file,entry,descriptions.end(),4);
    require(end<=descriptions.end(),"Second check: a sound description is truncated.");
    const auto codec=tag(file,entry+4);
    Words words;
    if (codec=="sowt" || codec=="twos") words.bytes=2;
    else if (codec=="in24") words.bytes=3;
    else if (codec=="in32" || codec=="fl32") words.bytes=4;
    else require(codec=="lpcm","Second check: an edited sound track is not PCM.");
    words.big_endian=codec!="sowt";
    const auto version=number(file,entry+16,end,2);
    require(version<=2,"Second check: a sound description has an unknown version.");
    words.channels=unsigned(number(file,entry+24,end,2));
    if (version==2) {
        words.channels=unsigned(number(file,entry+48,end,4));
        const auto bits=number(file,entry+56,end,4);
        require(bits==16 || bits==24 || bits==32,"Second check: a sound word has an unknown size.");
        words.bytes=unsigned(bits/8);
        words.big_endian=number(file,entry+60,end,4)&2;
    }
    const auto byte_order=[&](const BoxExtent& box) {
        if (box.type=="enda") words.big_endian=!number(file,box.body(),box.end(),2);
    };
    each_box(file,entry+(version==0 ? 36 : version==1 ? 52 : 72),end,[&](const BoxExtent& box) {
        byte_order(box);
        if (box.type=="wave") each_box(file,box.body(),box.end(),byte_order);
    });
    require(words.channels>=1 && words.channels<=32,"Second check: a sound track has an unknown channel count.");
    return words;
}

int64_t display_time(const StoredTrack& track,uint64_t sample) {
    return int64_t(sample*track.ticks)+(track.delays.empty() ? 0 : track.delays.at(sample));
}

int64_t first_time(const StoredTrack& track,uint64_t from,uint64_t until) {
    auto first=display_time(track,from);
    for (auto i=from+1;i<until;++i) first=std::min(first,display_time(track,i));
    return first;
}

// The first stored sample that is shown.
uint64_t first_shown(const File& file,const StoredTrack& track) {
    if (!track.edits) return 0;
    const auto& list=*track.edits;
    const bool wide=number(file,list.body(),list.end(),1)==1;
    const Rows entries(file,list,4,wide ? 20 : 12);
    require(entries.count==1,"Second check: an edit list has more than one entry.");
    auto start=entries.at(0,wide ? 8 : 4,wide ? 8 : 4);
    if (!track.delays.empty()) {
        const auto first=first_time(track,0,track.samples);
        require(first>=0 && uint64_t(first)<=start,"Second check: an edit list starts before the first picture.");
        start-=uint64_t(first);
    }
    require(track.ticks && start%track.ticks==0,"Second check: an edit list starts inside a sample.");
    return start/track.ticks;
}

std::vector<Extent> read_extents(const File& file,const BoxExtent& table,uint64_t samples,bool sound,const Callbacks& callbacks) {
    const auto size_box=need(file,table,"stsz",callbacks);
    auto fixed=number(file,size_box.body()+4,size_box.end(),4);
    std::optional<Rows> sizes;
    if (!fixed) sizes.emplace(file,size_box,8,4);
    require((fixed ? number(file,size_box.body()+8,size_box.end(),4) : sizes->count)==samples,
            "Second check: the size table and timing table disagree.");
    // QuickTime's own writers put 1 here for PCM. The sample description then holds the size.
    const auto descriptions=need(file,table,"stsd",callbacks);
    if (sound && fixed==1 && is_pcm(tag(file,descriptions.body()+12))) fixed=sample_words(file,descriptions).frame();
    const Rows runs(file,need(file,table,"stsc",callbacks),4,12);
    const auto short_offsets=find_box(file,table.body(),table.end(),"stco",callbacks);
    const Rows offsets(file,short_offsets ? *short_offsets : need(file,table,"co64",callbacks),4,short_offsets ? 4 : 8);
    std::vector<Extent> extents;
    extents.reserve(offsets.count);
    uint64_t sample=0;
    for (uint64_t run=0;run<runs.count;++run) {
        const auto from=runs.at(run,0,4),per_chunk=runs.at(run,4,4);
        const auto until=run+1<runs.count ? runs.at(run+1,0,4) : offsets.count+1;
        require(from==extents.size()+1 && until>from && until<=offsets.count+1,"Second check: the chunk table has a gap.");
        for (auto chunk=from;chunk<until;++chunk) {
            require(per_chunk<=samples-sample,"Second check: the chunk table holds too many samples.");
            uint64_t bytes=fixed*per_chunk;
            if (!fixed)
                for (uint64_t i=0;i<per_chunk;++i) bytes+=sizes->at(sample+i,0,4);
            extents.push_back({offsets.at(chunk-1,0,offsets.width),bytes,sample,per_chunk});
            sample+=per_chunk;
        }
    }
    require(sample==samples && extents.size()==offsets.count,"Second check: the chunk table does not cover every sample.");
    return extents;
}

struct StoredMovie {
    const File& file;
    std::vector<BoxExtent> boxes;
    std::vector<BoxExtent> media;
    std::vector<StoredTrack> tracks;

    StoredMovie(const File& input,const Callbacks& callbacks) : file(input) {
        std::optional<BoxExtent> index;
        for (uint64_t at=0;at<file.size();) {
            boxes.push_back(next_box(file,at,file.size(),true));
            const auto& box=boxes.back();
            if (box.type=="mdat") media.push_back(box);
            if (box.type=="moov") {
                require(!index,"Second check: the movie has two indexes.");
                index=box;
            }
            at=box.end();
        }
        require(index && !media.empty(),"Second check: the movie has no index or media.");
        for (auto at=index->body();index->end()-at>=8;) {
            const auto box=next_box(file,at,index->end());
            if (box.type=="trak") tracks.push_back(read_track(box,callbacks));
            at=box.end();
        }
    }

    StoredTrack read_track(const BoxExtent& track,const Callbacks& callbacks) const {
        StoredTrack result;
        const auto body=need(file,track,"mdia",callbacks);
        result.handler=tag(file,need(file,body,"hdlr",callbacks).body()+8);
        const auto table=need(file,need(file,body,"minf",callbacks),"stbl",callbacks);
        const Rows timing(file,need(file,table,"stts",callbacks),4,8);
        for (uint64_t i=0;i<timing.count;++i) {
            result.samples+=timing.at(i,0,4);
            result.length+=timing.at(i,0,4)*timing.at(i,4,4);
        }
        result.header=need(file,track,"tkhd",callbacks);
        result.media_header=need(file,body,"mdhd",callbacks);
        if (timing.count) result.ticks=timing.at(0,4,4);
        if (const auto edits=find_box(file,track.body(),track.end(),"edts",callbacks))
            result.edits=find_box(file,edits->body(),edits->end(),"elst",callbacks);
        result.extents=read_extents(file,table,result.samples,result.handler=="soun",callbacks);
        if (const auto delays=find_box(file,table.body(),table.end(),"ctts",callbacks); delays && result.handler=="vide") {
            const Rows runs(file,*delays,4,8);
            // QuickTime stores these signed whatever the version. An MP4 does so only in version 1.
            const bool is_signed=number(file,delays->body(),delays->end(),1)==1 || tag(file,4)!="ftyp" || tag(file,8)=="qt  ";
            for (uint64_t i=0;i<runs.count;++i) {
                const auto count=runs.at(i,0,4),stored=runs.at(i,4,4);
                require(count<=result.samples-result.delays.size(),"Second check: the display time table is too long.");
                result.delays.insert(result.delays.end(),size_t(count),is_signed ? int64_t(int32_t(uint32_t(stored))) : int64_t(stored));
            }
            require(result.delays.size()==result.samples,"Second check: the display time table is too short.");
        }
        result.table=table;
        result.descriptions=need(file,table,"stsd",callbacks);
        return result;
    }

    std::vector<const StoredTrack*> with_handler(std::string_view handler) const {
        std::vector<const StoredTrack*> found;
        for (const auto& track:tracks)
            if (track.handler==handler) found.push_back(&track);
        return found;
    }
    const StoredTrack& picture() const {
        const auto found=with_handler("vide");
        require(found.size()==1,"Second check: the movie needs one picture track.");
        return *found.front();
    }

    // Media bytes that no track claims.
    std::vector<Span> unclaimed() const {
        std::vector<Extent> all;
        for (const auto& track:tracks)
            for (const auto& extent:track.extents)
                if (extent.size) all.push_back(extent);
        std::sort(all.begin(),all.end(),[](const Extent& a,const Extent& b) { return a.offset<b.offset; });
        std::vector<Span> gaps;
        auto extent=all.begin();
        for (const auto& box:media) {
            auto at=box.body();
            for (;extent!=all.end() && extent->offset<box.end();++extent) {
                require(extent->offset>=at && extent->size<=box.end()-extent->offset,
                        "Second check: samples overlap or leave the media.");
                if (extent->offset>at) gaps.push_back({at,extent->offset-at});
                at=extent->offset+extent->size;
            }
            if (at<box.end()) gaps.push_back({at,box.end()-at});
        }
        require(extent==all.end(),"Second check: samples overlap or leave the media.");
        return gaps;
    }
};

// Whole sample frames from one PCM source.
struct SoundSource {
    const File& file;
    Words words;
    uint64_t samples;
    std::vector<Extent> extents;
    bool d10{};

    void read_extent(const Extent& extent,uint64_t skip,uint64_t count,uint8_t* data) const {
        const auto frame=words.frame();
        if (!d10) {
            file.read(extent.offset+skip*frame,data,size_t(count*frame));
            return;
        }
        const auto packed=file.read(extent.offset+32*skip,size_t(count*32));
        for (uint64_t i=0;i<count;++i) {
            for (unsigned channel=0;channel<words.channels;++channel) {
                const auto* subframe=packed.data()+i*32+channel*4;
                require((subframe[0]&7)==channel,"Second check: a D-10 AES3 slot names another channel.");
                for (unsigned byte=0;byte<words.bytes;++byte) {
                    const auto at=3-words.bytes+byte;
                    *data++=uint8_t((subframe[at]>>4) | (subframe[at+1]<<4));
                }
            }
        }
    }

    void read(uint64_t first,uint64_t count,uint8_t* data) const {
        require(first<=samples && count<=samples-first,"Second check: the fix does not cover the replaced samples.");
        auto extent=std::upper_bound(extents.begin(),extents.end(),first,
            [](uint64_t sample,const Extent& item) { return sample<item.first; });
        require(!count || extent!=extents.begin(),"Second check: missing audio extent.");
        if (!count) return;
        for (--extent;count;++extent) {
            require(extent!=extents.end() && first>=extent->first && first-extent->first<extent->count,
                    "Second check: a source does not cover the requested samples.");
            const auto skip=first-extent->first,take=std::min(count,extent->count-skip);
            read_extent(*extent,skip,take,data);
            data+=take*words.frame();
            first+=take;
            count-=take;
        }
    }
};

SoundSource wave_source(const File& file) {
    const auto head=tag(file,0);
    const bool motorola=head=="RIFX",large=head=="RF64" || head=="BW64";
    const auto integer=[&](uint64_t at,size_t size) {
        auto bytes=file.read(at,size);
        if (!motorola) std::reverse(bytes.begin(),bytes.end());
        return big_endian(bytes.data(),size);
    };
    SoundSource source{file,{},0,{}};
    source.words.big_endian=motorola;
    uint64_t large_size=0,data=0,size=0;
    for (uint64_t at=12;file.size()-at>=8;) {
        const auto type=tag(file,at);
        auto length=integer(at+4,4);
        if (large && type=="ds64") large_size=integer(at+16,8);
        if (large && type=="data" && length==UINT32_MAX) length=large_size;
        if (type=="fmt ") {
            source.words.channels=unsigned(integer(at+10,2));
            source.words.bytes=unsigned(integer(at+22,2)/8);
        }
        if (type=="data") {
            data=at+8;
            size=length;
        }
        // Another oversized chunk can only follow the media, because the engine already read this file.
        if (data && source.words.bytes) break;
        require(length<=file.size()-at-8,"Second check: a WAVE chunk is truncated.");
        at+=8+length+(length&1);
        if (at>file.size()) break;
    }
    const auto width=source.words.frame();
    require(data && width && source.words.channels<=32 && source.words.bytes<=4 && size<=file.size()-data,
            "Second check: the WAVE file has no usable sound.");
    source.samples=size/width;
    source.extents.push_back({data,size,0,source.samples});
    return source;
}

SoundSource track_source(const File& file,const StoredTrack& track) {
    const auto words=sample_words(file,track.descriptions);
    require(!first_shown(file,track) && std::all_of(track.extents.begin(),track.extents.end(),[&](const Extent& extent) {
        return extent.size==extent.count*words.frame();
    }),"Second check: a sound track is not plain PCM from its start.");
    return {file,words,track.samples,track.extents};
}

#ifdef HOTSPLICE_MXF_WRITE
SoundSource mxf_source(const File& file,const StoredSound& stored) {
    const auto channels=stored.channels;
    require(channels && channels<=32 && stored.frame_bytes && stored.frame_bytes%channels==0 && stored.frame_bytes/channels<=4 &&
            !stored.runs.empty(),"Second check: an MXF sound track is not plain PCM.");
    SoundSource source{file,{channels,stored.frame_bytes/channels,false},stored.samples,{},stored.d10};
    for (const auto& run:stored.runs) source.extents.push_back({run.offset,run.size,run.first,run.count});
    return source;
}
#endif

SoundSource sound_source(const File& file,unsigned track,const Callbacks& callbacks) {
#ifdef HOTSPLICE_MXF_WRITE
    if (number(file,0,file.size(),4)==0x060e2b34) return mxf_source(file,stored_mxf_sounds(file,callbacks).at(track));
#endif
    if (file.size()>=12 && tag(file,8)=="WAVE") return wave_source(file);
    const StoredMovie movie(file,callbacks);
    return track_source(file,*movie.with_handler("soun").at(track));
}

int64_t integer_word(const uint8_t* bytes,const Words& words) {
    int64_t value=0;
    for (unsigned i=0;i<words.bytes;++i) value=value*256+bytes[words.big_endian ? i : words.bytes-1-i];
    const auto half=int64_t{1}<<(words.bytes*8-1);
    return value<half ? value : value-2*half;
}

// A blend is right when it is the nearest integer to (master*(n-w)+donor*w)/n, with ties to even.
bool blended(int64_t actual,int64_t master,int64_t donor,uint64_t weight,uint64_t steps) {
    const auto n=int64_t(steps),w=int64_t(weight);
    const auto twice_error=2*((actual-master)*(n-w)+(actual-donor)*w);
    return std::abs(twice_error)<n || (std::abs(twice_error)==n && actual%2==0);
}

struct ActiveSound {
    const SoundRequest* request;
    const SoundSource* source;
    Bytes data;
};

using Sources = std::map<std::pair<const File*,unsigned>,SoundSource>;

Sources read_sources(const std::vector<SoundRequest>& sounds,const Callbacks& callbacks) {
    Sources sources;
    for (const auto& sound:sounds) {
        const std::pair key(sound.donor,sound.donor_track);
        if (!sources.contains(key)) sources.emplace(key,sound_source(*sound.donor,sound.donor_track,callbacks));
    }
    return sources;
}

std::vector<ActiveSound> on_track(const std::vector<SoundRequest>& sounds,const Sources& sources,unsigned track) {
    std::vector<ActiveSound> active;
    for (const auto& sound:sounds)
        if (sound.track==track) active.push_back({&sound,&sources.at({sound.donor,sound.donor_track}),{}});
    return active;
}

void check_edited_sound(const SoundSource& before,const SoundSource& after,
                        std::vector<ActiveSound>& active,const Callbacks& callbacks) {
    const auto words=before.words;
    const auto width=words.frame();
    for (const auto& sound:active)
        require(sound.request->channel<words.channels && sound.request->donor_channel<sound.source->words.channels &&
                sound.source->words.bytes==words.bytes && sound.request->first<sound.request->end &&
                sound.request->end<=before.samples,"Second check: a sound fix does not fit its track.");
    const uint64_t frames=block_bytes/128;
    Bytes original(frames*width),actual(original.size()),expected;
    for (size_t e=0;e<before.extents.size();++e) {
        const auto& a=before.extents[e];
        const auto& b=after.extents[e];
        for (uint64_t done=0;done<a.count;) {
            callbacks.check();
            const auto count=std::min(frames,a.count-done),first=a.first+done;
            const auto bytes=size_t(count*width);
            before.read_extent(a,done,count,original.data());
            after.read_extent(b,done,count,actual.data());
            expected.assign(original.begin(),original.begin()+long(bytes));
            for (auto& sound:active) {
                const auto& r=*sound.request;
                const auto from=std::max(first,r.first),end=std::min(first+count,r.end);
                if (from>=end) continue;
                const auto& source=sound.source->words;
                sound.data.resize(size_t(frames*source.frame()));
                sound.source->read(r.donor_first+from-r.first,end-from,sound.data.data());
                for (auto sample=from;sample<end;++sample) {
                    const auto at=size_t((sample-first)*width+r.channel*words.bytes);
                    const auto* donor=sound.data.data()+(sample-from)*source.frame()+r.donor_channel*words.bytes;
                    const auto after_start=sample-r.first,before_end=r.end-1-sample;
                    const bool in=after_start<r.fade_in,out=before_end<r.fade_out;
                    if (in || out) {
                        require(blended(integer_word(actual.data()+at,words),integer_word(original.data()+at,words),
                                        integer_word(donor,source),in ? after_start : before_end,(in ? r.fade_in : r.fade_out)-1),
                                "Second check: a faded sample differs from the requested blend.");
                        std::copy_n(actual.data()+at,words.bytes,expected.data()+at);
                    } else if (source.big_endian==words.big_endian) std::copy_n(donor,words.bytes,expected.data()+at);
                    else std::reverse_copy(donor,donor+words.bytes,expected.data()+at);
                }
            }
            if (std::memcmp(expected.data(),actual.data(),bytes)!=0) {
                const auto wrong=size_t(std::mismatch(expected.begin(),expected.end(),actual.begin()).first-expected.begin());
                throw std::runtime_error("Second check: sound differs from the request at sample "+
                    std::to_string(first+wrong/width)+", channel "+std::to_string(wrong%width/words.bytes+1)+".");
            }
            done+=count;
        }
    }
}

Range stored_range(const StoredTrack& master,uint64_t offset,const File& donor,Range shown,const Callbacks& callbacks) {
    const StoredMovie movie(donor,callbacks);
    const auto& source=movie.picture();
    const auto donor_offset=first_shown(donor,source);
    require(shown.first<shown.end && offset<=master.samples && shown.end<=master.samples-offset &&
            donor_offset<=source.samples && shown.donor_first<=source.samples-donor_offset &&
            shown.end-shown.first<=source.samples-donor_offset-shown.donor_first,
            "Second check: a picture fix does not fit its files.");
    return {shown.first+offset,shown.end+offset,shown.donor_first+donor_offset};
}

// A picture fix writes brand, media, index and file metadata with nothing between them.
void check_new_layout(const StoredMovie& master,const StoredMovie& output) {
    std::vector<std::string> kept,metadata,written;
    for (const auto& box:master.boxes) {
        if (box.type=="meta" || box.type=="uuid") metadata.push_back(box.type);
        else if (box.type!="free" && box.type!="wide" && box.type!="skip" &&
                 // The new movie holds all of its media in one box.
                 (box.type!="mdat" || std::find(kept.begin(),kept.end(),"mdat")==kept.end())) kept.push_back(box.type);
    }
    std::ranges::sort(metadata);
    kept.insert(kept.end(),metadata.begin(),metadata.end());
    for (const auto& box:output.boxes) written.push_back(box.type);
    require(kept==written && output.unclaimed().empty(),"Second check: the new movie holds data that its index does not use.");
}

// A sound fix leaves every box and every byte outside the samples where it was.
void check_same_layout(const StoredMovie& master,const StoredMovie& output,const Callbacks& callbacks) {
    constexpr std::string_view detail="Second check: data outside the sound samples moved or changed.";
    require(master.file.size()==output.file.size() && std::equal(master.boxes.begin(),master.boxes.end(),
            output.boxes.begin(),output.boxes.end(),[](const BoxExtent& a,const BoxExtent& b) {
                return a.type==b.type && a.offset==b.offset && a.size==b.size && a.header==b.header;
            }),detail);
    for (const auto& box:master.boxes)
        if (box.type!="mdat") same_bytes(master.file,box.offset,output.file,box.offset,box.size,callbacks,detail);
    for (const auto gap:master.unclaimed()) same_bytes(master.file,gap.offset,output.file,gap.offset,gap.size,callbacks,detail);
}
}

namespace {
// The picture tables that a replacement has to rebuild.
struct CodedTables {
    const File& file;
    const StoredTrack& track;
    std::vector<Span> samples;
    std::vector<bool> sync;
    Bytes dependencies,configuration,decoding;
    bool lists_sync{},h265{};

    CodedTables(const StoredMovie& movie,const Callbacks& callbacks) : file(movie.file),track(movie.picture()) {
        const auto sizes=need(file,track.table,"stsz",callbacks);
        const auto fixed=number(file,sizes.body()+4,sizes.end(),4);
        const auto listed=fixed ? Bytes{} : file.read(sizes.body()+12,size_t(track.samples*4));
        for (const auto& extent:track.extents) {
            auto at=extent.offset;
            for (auto i=extent.first;i<extent.first+extent.count;++i) {
                const auto size=fixed ? fixed : big_endian(listed.data()+i*4,4);
                samples.push_back({at,size});
                at+=size;
            }
        }
        const auto keys=find_box(file,track.table.body(),track.table.end(),"stss",callbacks);
        lists_sync=keys.has_value();
        sync.assign(track.samples,!lists_sync);
        if (keys) {
            const Rows rows(file,*keys,4,4);
            for (uint64_t i=0;i<rows.count;++i) {
                const auto sample=rows.at(i,0,4);
                require(sample && sample<=track.samples,"Second check: the keyframe table names a missing picture.");
                sync[size_t(sample-1)]=true;
            }
        }
        if (const auto box=find_box(file,track.table.body(),track.table.end(),"sdtp",callbacks)) {
            dependencies=file.read(box->body()+4,size_t(box->end()-box->body()-4));
            require(dependencies.size()==track.samples,"Second check: the dependency table has the wrong length.");
        }
        const auto entry=track.descriptions.body()+8;
        const auto end=entry+number(file,entry,track.descriptions.end(),4);
        require(end<=track.descriptions.end(),"Second check: the picture description is truncated.");
        each_box(file,entry+86,end,[&](const BoxExtent& box) {
            if (box.type!="avcC" && box.type!="hvcC") return;
            configuration=file.read(box.body(),size_t(box.end()-box.body()));
            h265=box.type=="hvcC";
        });
        require(configuration.size()>=(h265 ? 23u : 7u),"Second check: the picture settings are missing.");
        decoding=h265 ? without_encoder_notes() : configuration;
    }

    // An H.265 header may also hold the encoder's description of itself (message type 5).
    Bytes without_encoder_notes() const {
        Bytes kept(configuration.begin(),configuration.begin()+22);
        const auto field=[&](size_t at,size_t width) {
            require(at+width<=configuration.size(),"Second check: the picture settings are truncated.");
            return size_t(big_endian(configuration.data()+at,unsigned(width)));
        };
        size_t at=23;
        for (unsigned list=0;list<configuration[22];++list) {
            const auto units=field(at+1,2);
            at+=3;
            for (size_t unit=0;unit<units;++unit) {
                const auto size=field(at,2);
                require(size>2 && at+2+size<=configuration.size(),"Second check: the picture settings are truncated.");
                const auto* bytes=configuration.data()+at+2;
                if ((bytes[0]>>1)<39 || bytes[2]!=5) kept.insert(kept.end(),bytes-2,bytes+size);
                at+=2+size;
            }
        }
        return kept;
    }

    // Whether a player that jumps to this sample shows the right pictures. Read from the coded units alone.
    bool can_open(uint64_t sample) const {
        const size_t width=(configuration[h265 ? 21 : 4]&3u)+1;
        const auto payload=[&](uint64_t at,uint64_t size) {
            Bytes bytes;
            unsigned zeros=0;
            for (const auto byte:file.read(at,size_t(size))) {
                if (zeros>=2 && byte==3) {
                    zeros=0;
                    continue;
                }
                zeros=byte ? 0 : zeros+1;
                bytes.push_back(byte);
            }
            return bytes;
        };
        bool slices=false,recovers=false;
        for (auto at=samples.at(sample).offset,end=at+samples[sample].size;at<end;) {
            const auto size=number(file,at,end,width);
            const auto unit=at+width;
            require(size && size<=end-unit,"Second check: a coded picture is truncated.");
            const auto first=number(file,unit,end,1);
            at=unit+size;
            if (h265) {
                const auto type=first>>1;
                if (type<32) return type>=18 && type<=21;
                continue;
            }
            const auto type=first&31;
            if (type==5) return true;
            if (type==6) recovers|=recovery_point(payload(unit+1,size-1));
            if (type!=1) continue;
            const auto header=payload(unit+1,std::min<uint64_t>(size-1,16));
            size_t place=0;
            coded_number(header,place);
            if (coded_number(header,place)%5!=2) return false;
            slices=true;
        }
        return slices && recovers;
    }

    static bool bit(const Bytes& bytes,size_t place) {
        require(place/8<bytes.size(),"Second check: a coded picture is truncated.");
        return bytes[place/8]>>(7-place%8)&1;
    }

    static uint64_t coded_number(const Bytes& bytes,size_t& place) {
        unsigned zeros=0;
        while (!bit(bytes,place++)) require(++zeros<32,"Second check: a coded number is invalid.");
        uint64_t value=1;
        while (zeros--) value=value*2+bit(bytes,place++);
        return value-1;
    }

    // An H.264 message of type 6 that promises exact pictures from this one on.
    static bool recovery_point(const Bytes& messages) {
        size_t at=0;
        const auto take=[&] {
            uint64_t total=0;
            uint8_t byte=0;
            do {
                require(at<messages.size(),"Second check: a message in the pictures is truncated.");
                byte=messages[at++];
                total+=byte;
            } while (byte==255);
            return total;
        };
        while (at+1<messages.size()) {
            const auto type=take(),size=take();
            require(size<=messages.size()-at,"Second check: a message in the pictures is truncated.");
            if (type==6) {
                auto place=at*8;
                if (!coded_number(messages,place) && bit(messages,place)) return true;
            }
            at+=size_t(size);
        }
        return false;
    }

    // The first coded slice decides what kind of picture the sample holds.
    bool starts_clean(uint64_t sample) const {
        const size_t width=(configuration[h265 ? 21 : 4]&3u)+1;
        for (auto at=samples.at(sample).offset,end=at+samples[sample].size;at<end;) {
            const auto size=number(file,at,end,width);
            const auto first=number(file,at+width,end,1);
            if (h265) {
                const auto type=first>>1;
                if (type<32) return (type>=18 && type<=20) && sync[sample];
            } else if (const auto type=first&31;type>=1 && type<=5) return type==5 && sync[sample];
            at+=width+size;
        }
        return false;
    }

    // Everything stored before this point is shown before everything stored after it.
    bool divides(uint64_t point) const {
        auto latest=INT64_MIN,earliest=INT64_MAX;
        for (uint64_t i=0;i<track.samples;++i) {
            const auto time=display_time(track,i);
            if (i<point) latest=std::max(latest,time);
            else earliest=std::min(earliest,time);
        }
        return latest<earliest;
    }

    void check_edge(uint64_t point) const {
        require(divides(point) && (point==track.samples || starts_clean(point)),
                "Second check: a replaced run doesn't start and end at clean keyframes.");
    }
};
}

namespace {
void check_lengths(const File& master,const StoredTrack& a,const File& output,const StoredTrack& b) {
    if (a.handler!="vide" && a.handler!="tmcd") return;
    const auto length=[](const File& file,const BoxExtent& header) {
        const auto field=length_field(file,header);
        return number(file,field.offset,header.end(),size_t(field.size));
    };
    const auto declared=length(output,b.media_header);
    const bool kept=declared==length(master,a.media_header);
    require(kept || declared==b.length,"Second check: a media header states the wrong length.");
    if (!a.edits) return;
    const auto shown=length(output,*b.edits);
    require(shown==length(master,*a.edits) || (!kept && b.handler=="vide" && shown==length(output,b.header)),
            "Second check: an edit list states the wrong length.");
}
}

void prove_hevc_join(const File& master,const File& output,const std::vector<PictureRequest>& pictures,const Callbacks& callbacks) {
    const StoredMovie before(master,callbacks), after(output,callbacks);
    const CodedTables original(before,callbacks), written(after,callbacks);
    require(original.h265 && written.h265 && original.configuration==written.configuration &&
            original.samples.size()==written.samples.size() && original.lists_sync==written.lists_sync &&
            original.dependencies.empty()==written.dependencies.empty() && before.tracks.size()==after.tracks.size(),
            "Second check: the H.265 picture tables differ.");
    for (size_t t=0;t<before.tracks.size();++t) check_lengths(master,before.tracks[t],output,after.tracks[t]);
    const auto origin=first_time(original.track,0,original.track.samples);
    require(origin==first_time(written.track,0,written.track.samples),"Second check: the H.265 presentation starts at a different time.");
    size_t output_sample=0;
    const auto check_run=[&](const CodedTables& source,uint64_t source_start,uint64_t count,uint64_t destination) {
        if (!count) return;
        const auto source_time=first_time(source.track,0,source.track.samples);
        require(source.h265 && original.decoding==source.decoding,"Second check: the H.265 decoder settings differ.");
        const auto width=(source.configuration[21]&3u)+1;
        const auto initial=output_sample;
        for (size_t i=0;i<source.samples.size();++i) {
            if (i%64==0) callbacks.check();
            const auto offset=display_time(source.track,i)-source_time;
            require(offset>=0 && offset%source.track.ticks==0,"Second check: an H.265 picture is off the playback grid.");
            const auto shown=uint64_t(offset/source.track.ticks);
            if (shown<source_start || shown-source_start>=count) continue;
            const auto old=source.samples[i];
            const auto now=written.samples.at(output_sample);
            require(old.size==now.size && source.sync[i]==written.sync[output_sample] &&
                    (!written.sync[output_sample] || written.can_open(output_sample)) &&
                    (written.dependencies.empty() || written.dependencies[output_sample]==(source.dependencies.empty() ? 0 : source.dependencies[i])) &&
                    display_time(written.track,output_sample)==origin+int64_t((destination+shown-source_start)*written.track.ticks),
                    "Second check: an H.265 picture changed size, order, time or keyframe flag.");
            uint64_t from=0;
            if (output_sample==initial) {
                require(source.sync[i],"Second check: the H.265 run starts without a keyframe.");
                // Read sample boundaries independently. Only the type byte of a CRA slice at
                // the start of a run may differ.
                for (uint64_t at=0;at<old.size;) {
                    const auto limit=old.offset+old.size;
                    const auto length=number(source.file,old.offset+at,limit,width);
                    at+=width;
                    require(length>=2 && length<=old.size-at,"Second check: an H.265 unit is truncated.");
                    if (number(source.file,old.offset+at,limit,1)==42) {
                        same_bytes(source.file,old.offset+from,output,now.offset+from,at-from,callbacks,
                                   "Second check: an H.265 keyframe differs from the selected source.");
                        require(number(output,now.offset+at,now.offset+now.size,1)==36,
                                "Second check: a joined H.265 keyframe does not restart.");
                        from=at+1;
                    }
                    at+=length;
                }
            }
            same_bytes(source.file,old.offset+from,output,now.offset+from,now.size-from,callbacks,
                       "Second check: an H.265 picture differs from the selected source.");
            ++output_sample;
        }
        require(output_sample-initial==count,"Second check: an H.265 run has the wrong number of pictures.");
    };
    const auto ranges=stored_pictures(master,pictures,callbacks);
    uint64_t position=0;
    for (size_t i=0;i<ranges.size();++i) {
        const auto range=ranges[i];
        require(position<=range.first,"Second check: the H.265 edits overlap.");
        check_run(original,position,range.first-position,position);
        const StoredMovie donor(*pictures[i].donor,callbacks);
        const CodedTables fix(donor,callbacks);
        check_run(fix,range.donor_first,range.end-range.first,range.first);
        position=range.end;
    }
    check_run(original,position,original.track.samples-position,position);
    require(output_sample==written.samples.size(),"Second check: the H.265 joins have the wrong picture count.");
}

void prove_coded_pictures(const File& master,const File& output,const std::vector<PictureRequest>& pictures,const Callbacks& callbacks) {
    const StoredMovie before(master,callbacks),after(output,callbacks);
    const CodedTables a(before,callbacks),b(after,callbacks);
    const auto ranges=stored_pictures(master,pictures,callbacks);
    require(a.samples.size()==b.samples.size() && a.lists_sync==b.lists_sync && a.configuration==b.configuration &&
            a.dependencies.empty()==b.dependencies.empty() && before.tracks.size()==after.tracks.size(),"Second check: the picture tables differ.");
    for (size_t t=0;t<before.tracks.size();++t) check_lengths(master,before.tracks[t],output,after.tracks[t]);
    std::vector<bool> replaced(a.samples.size(),false);
    for (size_t r=0;r<ranges.size();++r) {
        callbacks.check();
        const auto range=ranges[r];
        const StoredMovie source(*pictures[r].donor,callbacks);
        const CodedTables d(source,callbacks);
        const auto donor_end=range.donor_first+range.end-range.first;
        require(d.h265==a.h265 && d.decoding==a.decoding,"Second check: the fix's picture settings differ.");
        a.check_edge(range.first);
        a.check_edge(range.end);
        b.check_edge(range.first);
        b.check_edge(range.end);
        d.check_edge(range.donor_first);
        d.check_edge(donor_end);
        const auto shown=first_time(a.track,range.first,range.end),made=first_time(b.track,range.first,range.end),
                   wanted=first_time(d.track,range.donor_first,donor_end);
        require(shown==made,"Second check: the new pictures are shown at the wrong time.");
        for (auto i=range.first;i<range.end;++i) {
            const auto j=range.donor_first+i-range.first;
            const auto here=display_time(b.track,i)-made,there=display_time(d.track,j)-wanted;
            const auto ticks=int64_t(b.track.ticks),donor_ticks=int64_t(d.track.ticks);
            require(!replaced[i] && b.samples[i].size==d.samples[j].size && b.sync[i]==d.sync[j] &&
                    here%ticks==0 && there%donor_ticks==0 && here/ticks==there/donor_ticks &&
                    (b.dependencies.empty() || b.dependencies[i]==(d.dependencies.empty() ? 0 : d.dependencies[j])),
                    "Second check: a new picture's size, time or keyframe flag differs from the fix.");
            replaced[i]=true;
        }
    }
    for (size_t i=0;i<replaced.size();++i) {
        if (i%64==0) callbacks.check();
        require(!b.sync[i] || b.can_open(i),"Second check: the keyframe table lists a picture that needs earlier ones.");
        require(replaced[i] || (a.samples[i].size==b.samples[i].size && a.sync[i]==b.sync[i] &&
                display_time(a.track,i)==display_time(b.track,i) && (a.dependencies.empty() || a.dependencies[i]==b.dependencies[i])),
                "Second check: an untouched picture's size, time or keyframe flag changed.");
    }
}

std::vector<Range> stored_pictures(const File& master,const std::vector<PictureRequest>& pictures,const Callbacks& callbacks) {
    std::vector<Range> stored;
    if (pictures.empty()) return stored;
    const StoredMovie movie(master,callbacks);
    const auto& track=movie.picture();
    const auto offset=first_shown(master,track);
    for (const auto& picture:pictures)
        stored.push_back(stored_range(track,offset,*picture.donor,picture.displayed,callbacks));
    return stored;
}

void prove_output(const File& master,const File& output,bool new_pictures,
                  const std::vector<SoundRequest>& sounds,const Callbacks& callbacks) {
    const StoredMovie before(master,callbacks),after(output,callbacks);
    if (new_pictures) check_new_layout(before,after);
    else check_same_layout(before,after,callbacks);

    require(before.tracks.size()==after.tracks.size(),"Second check: the track count differs.");
    const auto sources=read_sources(sounds,callbacks);
    unsigned sound_track=0;
    for (size_t t=0;t<before.tracks.size();++t) {
        const auto& a=before.tracks[t];
        const auto& b=after.tracks[t];
        const bool picture=a.handler=="vide";
        require(a.handler==b.handler && a.samples==b.samples && a.extents.size()==b.extents.size(),
                "Second check: a track differs from the master.");
        uint64_t previous=0;
        for (size_t e=0;e<a.extents.size();++e) {
            const auto& x=a.extents[e];
            const auto& y=b.extents[e];
            require(x.first==y.first && x.count==y.count && (picture || x.size==y.size),"Second check: a track differs from the master.");
            // Chunks keep the master's order, so a swapped offset cannot hide behind equal pictures.
            require(!e || (x.offset>a.extents[e-1].offset)==(y.offset>previous),"Second check: a track's chunks changed order.");
            previous=y.offset;
        }
        std::vector<ActiveSound> active;
        if (a.handler=="soun") active=on_track(sounds,sources,sound_track++);
        if (!active.empty()) check_edited_sound(track_source(master,a),track_source(output,b),active,callbacks);
        else if (!picture)
            for (size_t e=0;e<a.extents.size();++e)
                same_bytes(master,a.extents[e].offset,output,b.extents[e].offset,a.extents[e].size,callbacks,
                           "Second check: an untouched track differs from the master.");
    }
    for (const auto& sound:sounds) require(sound.track<sound_track,"Second check: a sound fix names a missing track.");
}

#ifdef HOTSPLICE_MXF_WRITE
void prove_mxf_sound(const File& master,const File& output,const std::vector<SoundRequest>& sounds,const Callbacks& callbacks) {
    const auto before=stored_mxf_sounds(master,callbacks),after=stored_mxf_sounds(output,callbacks);
    require(!sounds.empty() && before.size()==after.size(),"Second check: the track count differs.");
    const auto sources=read_sources(sounds,callbacks);
    for (const auto& sound:sounds) require(sound.track<before.size(),"Second check: a sound fix names a missing track.");
    for (unsigned track=0;track<before.size();++track) {
        auto active=on_track(sounds,sources,track);
        if (active.empty()) continue;
        const auto a=mxf_source(master,before[track]),b=mxf_source(output,after[track]);
        require(a.words.channels==b.words.channels && a.words.bytes==b.words.bytes && a.samples==b.samples &&
                std::equal(a.extents.begin(),a.extents.end(),b.extents.begin(),b.extents.end(),[](const Extent& x,const Extent& y) {
                    return x.size==y.size && x.first==y.first && x.count==y.count;
                }),"Second check: a track differs from the master.");
        check_edited_sound(a,b,active,callbacks);
    }
}
#endif
}
