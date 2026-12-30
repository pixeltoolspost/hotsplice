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
    uint64_t samples{},ticks{};
    std::vector<Extent> extents;
    BoxExtent descriptions;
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

// The first stored sample that is shown.
uint64_t first_shown(const File& file,const StoredTrack& track) {
    if (!track.edits) return 0;
    const auto& list=*track.edits;
    const bool wide=number(file,list.body(),list.end(),1)==1;
    const Rows entries(file,list,4,wide ? 20 : 12);
    require(entries.count==1,"Second check: an edit list has more than one entry.");
    const auto start=entries.at(0,wide ? 8 : 4,wide ? 8 : 4);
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
        for (uint64_t i=0;i<timing.count;++i) result.samples+=timing.at(i,0,4);
        if (timing.count) result.ticks=timing.at(0,4,4);
        if (const auto edits=find_box(file,track.body(),track.end(),"edts",callbacks))
            result.edits=find_box(file,edits->body(),edits->end(),"elst",callbacks);
        result.extents=read_extents(file,table,result.samples,result.handler=="soun",callbacks);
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

    void read(uint64_t first,uint64_t count,uint8_t* data) const {
        require(first<=samples && count<=samples-first,"Second check: the fix does not cover the replaced samples.");
        auto extent=std::upper_bound(extents.begin(),extents.end(),first,
            [](uint64_t sample,const Extent& item) { return sample<item.first; });
        for (--extent;count;++extent) {
            const auto skip=first-extent->first,take=std::min(count,extent->count-skip);
            file.read(extent->offset+skip*words.frame(),data,size_t(take*words.frame()));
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
    SoundSource source{file,{channels,stored.frame_bytes/channels,false},stored.samples,{}};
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

void check_edited_sound(const SoundSource& before,const File& output,const std::vector<Extent>& after,
                        std::vector<ActiveSound>& active,const Callbacks& callbacks) {
    const auto& master=before.file;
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
        const auto& b=after[e];
        for (uint64_t done=0;done<a.count;) {
            callbacks.check();
            const auto count=std::min(frames,a.count-done),first=a.first+done;
            const auto bytes=size_t(count*width);
            master.read(a.offset+done*width,original.data(),bytes);
            output.read(b.offset+done*width,actual.data(),bytes);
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
        if (box.type=="meta") metadata.push_back(box.type);
        else if (box.type!="free" && box.type!="wide" && box.type!="skip" &&
                 // The new movie holds all of its media in one box.
                 (box.type!="mdat" || std::find(kept.begin(),kept.end(),"mdat")==kept.end())) kept.push_back(box.type);
    }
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
        if (!active.empty()) check_edited_sound(track_source(master,a),output,b.extents,active,callbacks);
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
                    return x.offset==y.offset && x.size==y.size && x.first==y.first;
                }),"Second check: a track differs from the master.");
        check_edited_sound(a,output,b.extents,active,callbacks);
    }
}
#endif
}
