// SPDX-License-Identifier: GPL-3.0-only
// Plans the complete new file before any output exists. Nothing here writes.
#include "mxf.hpp"
#include "codecs/h26x.hpp"

#include <algorithm>
#include <map>
#include <optional>

namespace patch::mxf {
namespace {
uint64_t value_at(const Bytes& bytes,size_t at,size_t size) {
    require(at<=bytes.size() && size<=bytes.size()-at,"Truncated MXF structure.");
    uint64_t value=0;
    for (size_t i=0;i<size;++i) value=value<<8 | bytes[at+i];
    return value;
}

void put(Bytes& bytes,size_t at,uint64_t value,size_t size) {
    require(at<=bytes.size() && size<=bytes.size()-at && (size==8 || value<(uint64_t{1}<<(8*size))),
            "A new MXF offset does not fit its field.");
    for (size_t i=size;i--;value>>=8) bytes[at+i]=uint8_t(value);
}

// The movie that a picture of the new file comes from, and its place there.
std::pair<const Movie*,size_t> picture_origin(const Movie& master,std::span<const PictureEdit> edits,uint64_t index) {
    const auto edit=std::ranges::upper_bound(edits,index,{},[](const PictureEdit& e) { return e.stored.end; });
    if (edit==edits.end() || !edit->stored.uses_donor(index)) return {&master,size_t(index)};
    return {edit->donor,size_t(edit->stored.donor_first+index-edit->stored.first)};
}

// An MPEG-2 index entry says which kind of picture it is and where its group starts, so it comes from the
// picture's own file. Both distances stay inside the group.
bool has_own_entries(const Movie& master) { return master.tracks[Video].picture.codec==PictureCodec::Mpeg2 && !master.mxf->constant_index; }

std::array<uint8_t,3> seek_entry(const Movie& movie,size_t place) {
    supported(place<movie.mxf->seeks.size(),"The fix has no index entry for each picture. Export it with the master's settings.");
    return movie.mxf->seeks[place];
}

struct Planner {
    const Movie& master;
    const std::span<const PictureEdit> edits;
    std::span<const uint64_t> pse;
    const Document& doc=*master.mxf;
    std::vector<uint64_t> placed=std::vector<uint64_t>(doc.klvs.size()); // new start of every KLV
    std::map<size_t,uint64_t> gaps{}; // new fill length before the KLV with this index
    std::vector<uint64_t> streams{};  // new stream offset of every section
    std::vector<std::vector<mpeg2::StoredClock>> clocks=read_clocks(); // for each edit, or nothing
    Layout layout{};

    std::pair<const Movie*,size_t> origin(uint64_t index) const { return picture_origin(master,edits,index); }
    std::vector<std::vector<mpeg2::StoredClock>> read_clocks() const {
        std::vector<std::vector<mpeg2::StoredClock>> found(edits.size());
        if (master.tracks[Video].picture.codec==PictureCodec::Mpeg2)
            for (size_t e=0;e<edits.size();++e) found[e]=mpeg2::new_clocks(master.tracks[Video],edits[e]);
        return found;
    }
    uint64_t picture(uint64_t index) const { return source(index).source.size; }
    Copy source(uint64_t index) const {
        const auto [movie,place]=origin(index);
        return {&movie->file,movie->tracks[Video].frames.at(place),{},0};
    }

    bool own_entries() const { return has_own_entries(master); }
    std::array<uint8_t,3> seek(uint64_t index) const {
        const auto [movie,place]=origin(index);
        return seek_entry(*movie,place);
    }

    void emit(Copy copy) {
        if (!copy.size()) return;
        require(copy.size()<=uint64_t(INT64_MAX)-layout.size,"output size overflow");
        layout.size+=copy.size();
        auto& copies=layout.copies;
        if (copy.file && !copies.empty() && copies.back().file==copy.file &&
            copies.back().source.offset+copies.back().source.size==copy.source.offset)
            copies.back().source.size+=copy.source.size;
        else copies.push_back(std::move(copy));
    }
    // A new picture is the fix's, except for the timecode inside it. That is the master's.
    void emit_picture(uint64_t index) {
        const auto copy=source(index);
        for (size_t e=0;e<edits.size();++e) {
            if (!edits[e].stored.uses_donor(index) || clocks[e].empty()) continue;
            const auto& clock=clocks[e][size_t(index-edits[e].stored.first)];
            const auto after=clock.at+clock.value.size();
            require(clock.at && after<copy.source.size,"The new pictures have no place for the master's timecode.");
            emit({copy.file,{copy.source.offset,clock.at},{},0});
            emit({nullptr,{},Bytes(clock.value.begin(),clock.value.end()),0});
            emit({copy.file,{copy.source.offset+after,copy.source.size-after},{},0});
            return;
        }
        emit(copy);
    }
    void keep(uint64_t first,uint64_t end) {
        for (auto position=std::ranges::lower_bound(pse,first); position!=pse.end() && *position<end; ++position) {
            emit({&master.file,{first,*position-first},{},0});
            emit({nullptr,{},Bytes{2},0}); // UK DPP PSE result: Not tested
            first=*position+1;
        }
        emit({&master.file,{first,end-first},{},0});
    }

    // Pictures keep their stored lengths, so every other byte stays where it was.
    void fixed() {
        uint64_t next=0;
        for (const auto& edit:edits) for (auto i=edit.stored.first;i<edit.stored.end;++i) {
            const auto old=master.tracks[Video].frames.at(size_t(i));
            require(old.offset>=next,"MXF pictures are out of order.");
            keep(next,old.offset);
            emit_picture(i);
            next=old.offset+old.size;
        }
        keep(next,master.file.size());
    }

    static uint64_t smallest_gap(uint64_t from,uint64_t residue,uint32_t kag) {
        constexpr uint64_t smallest_fill=20; // key and four-byte length
        const auto gap=(residue+kag-from%kag)%kag;
        return gap && gap<smallest_fill ? gap+kag*((smallest_fill-gap+kag-1)/kag) : gap;
    }

    void place() {
        const auto& klvs=doc.klvs;
        uint64_t at=0,old_base=0,new_base=0,pictures=0;
        uint32_t kag=1;
        size_t partition=0;
        for (size_t k=0;k<klvs.size();) {
            const auto run=k;
            const auto old_start=klvs[k].start;
            while (k<klvs.size() && is_fill(klvs[k].key)) ++k;
            require(k<klvs.size(),"The MXF ends with fill.");
            const auto old_gap=klvs[k].start-old_start;
            const auto old_from=old_start-old_base,new_from=at-new_base;
            auto gap=old_gap;
            if (doc.aligned && kag>1 && old_from%kag!=new_from%kag) {
                const auto residue=(klvs[k].start-old_base)%kag;
                const auto minimum=smallest_gap(old_from,residue,kag);
                gap=smallest_gap(new_from,residue,kag)+(old_gap>minimum ? old_gap-minimum : 0);
                gaps[k]=gap;
            }
            for (auto fill=run,position=size_t(0);fill<k;++fill,++position) placed[fill]=at;
            at+=gap;
            placed[k]=at;
            const auto& klv=klvs[k];
            const auto header=klv.value.offset-klv.start;
            auto size=klv.value.size;
            if (is_picture(klv.key)) {
                size=picture(pictures++);
                const auto room=header==17 ? 0 : header-17;
                require(room ? room>=8 || size<(uint64_t{1}<<(8*room)) : size==klv.value.size,
                        "The replacement picture does not fit the MXF length field.");
            }
            if (is_partition(klv.key)) {
                old_base=klv.start;
                new_base=at;
                kag=doc.partitions.at(partition++).kag;
            }
            at+=header+size;
            ++k;
        }
        std::map<uint32_t,uint64_t> lengths;
        for (const auto& section:doc.sections) {
            auto& length=lengths[section.sid];
            streams.push_back(length);
            length+=placed[section.last]-first_byte(section);
            if (section.sid==doc.body_sid) stream_bytes=length;
        }
    }
    uint64_t stream_bytes{};
    uint64_t first_byte(const Section& section) const { return placed[section.first]; }

    uint64_t moved_partition(uint64_t old) const {
        const auto found=std::ranges::find_if(doc.partitions,[old](const Partition& p) { return p.pack.start==old; });
        require(found!=doc.partitions.end(),"An MXF partition pointer has no target.");
        const auto klv=std::ranges::lower_bound(doc.klvs,old,{},&Klv::start);
        return placed[size_t(klv-doc.klvs.begin())];
    }

    Bytes read(const Klv& klv) const { return master.file.read(klv.start,size_t(klv.end()-klv.start)); }

    Bytes partition(const Klv& klv,size_t index) const {
        auto bytes=read(klv);
        const auto value=size_t(klv.value.offset-klv.start);
        const auto& pack=doc.partitions.at(index);
        put(bytes,value+8,moved_partition(pack.current),8);
        put(bytes,value+16,moved_partition(pack.previous),8);
        if (pack.footer) put(bytes,value+24,moved_partition(pack.footer),8);
        for (size_t i=0;i<doc.sections.size();++i)
            if (doc.sections[i].partition==index) put(bytes,value+52,streams[i],8);
        return bytes;
    }

    Bytes random_index(const Klv& klv) const {
        auto bytes=read(klv);
        const auto value=size_t(klv.value.offset-klv.start);
        for (size_t i=0;i<doc.partitions.size();++i)
            put(bytes,value+12*i+4,moved_partition(value_at(bytes,value+12*i+4,8)),8);
        return bytes;
    }

    uint64_t package_stream(size_t unit) const {
        const auto first=doc.packages[unit].first;
        size_t section=0;
        for (size_t i=0;i<doc.sections.size();++i)
            if (doc.sections[i].sid==doc.body_sid && doc.sections[i].first<=first) section=i;
        return streams[section]+placed[first]-first_byte(doc.sections[section]);
    }

    // The new offset, within its content package, of an element at an old offset.
    uint64_t moved_element(size_t unit,uint64_t old) const {
        const auto first=doc.packages[unit].first;
        const auto start=doc.klvs[first].start;
        const auto found=std::ranges::lower_bound(doc.klvs,start+old,{},&Klv::start);
        require(found!=doc.klvs.end() && found->start==start+old && !is_fill(found->key),
                "An MXF index slice does not start at an element.");
        return placed[size_t(found-doc.klvs.begin())]-placed[first];
    }

    Bytes index(const Klv& klv) const {
        auto bytes=read(klv);
        std::map<uint16_t,std::pair<size_t,size_t>> fields;
        for (auto at=size_t(klv.value.offset-klv.start);at<bytes.size();) {
            const auto tag=uint16_t(value_at(bytes,at,2));
            const auto size=size_t(value_at(bytes,at+2,2));
            fields[tag]={at+4,size};
            at+=4+size;
        }
        const auto integer=[&](uint16_t tag) {
            const auto found=fields.find(tag);
            return found==fields.end() ? 0 : value_at(bytes,found->second.first,found->second.second);
        };
        if (integer(0x3f07)!=doc.body_sid) return bytes;
        require(!integer(0x3f05) && fields.contains(0x3f0a),"A constant MXF index cannot hold pictures of a new length.");
        struct Delta { size_t slice; uint64_t bytes; };
        std::vector<Delta> deltas;
        if (const auto found=fields.find(0x3f09);found!=fields.end())
            for (size_t i=0;i<value_at(bytes,found->second.first,4);++i)
                deltas.push_back({size_t(value_at(bytes,found->second.first+8+6*i+1,1)),
                                  value_at(bytes,found->second.first+8+6*i+2,4)});
        const auto start=integer(0x3f0c),slices=integer(0x3f08);
        const auto entries=fields.at(0x3f0a).first;
        const auto count=value_at(bytes,entries,4),stride=value_at(bytes,entries+4,4);
        for (uint64_t i=0;i<count;++i) {
            const auto entry=size_t(entries+8+i*stride);
            const auto unit=size_t(start+i);
            if (unit==doc.packages.size()) {
                put(bytes,entry+3,stream_bytes,8);
                continue;
            }
            put(bytes,entry+3,package_stream(unit),8);
            if (own_entries()) std::ranges::copy(seek(unit),bytes.begin()+long(entry));
            std::vector<uint64_t> before{0},after{0};
            for (size_t s=0;s<slices;++s) {
                before.push_back(value_at(bytes,entry+11+4*s,4));
                after.push_back(moved_element(unit,before.back()));
                put(bytes,entry+11+4*s,after.back(),4);
            }
            for (const auto& delta:deltas)
                supported(moved_element(unit,before.at(delta.slice)+delta.bytes)==after.at(delta.slice)+delta.bytes,
                          "The MXF index cannot describe pictures of a new length.");
        }
        return bytes;
    }

    void variable() {
        place();
        size_t partitions=0;
        uint64_t pictures=0;
        const auto& klvs=doc.klvs;
        for (size_t k=0;k<klvs.size();) {
            const auto run=k;
            while (is_fill(klvs[k].key)) ++k;
            if (const auto gap=gaps.find(k);gap!=gaps.end()) {
                if (gap->second) {
                    Copy fill;
                    const auto key=fill_template();
                    fill.built.assign(key.begin(),key.end());
                    const auto small=gap->second-20<(1u<<24);
                    const size_t width=small ? 3 : 7;
                    fill.built.push_back(uint8_t(0x80+width));
                    fill.built.resize(17+width);
                    fill.zeros=gap->second-fill.built.size();
                    put(fill.built,17,fill.zeros,width);
                    emit(std::move(fill));
                }
            } else keep(klvs[run].start,klvs[k].start);
            require(layout.size==placed[k],"The MXF layout plan is inconsistent.");
            const auto& klv=klvs[k];
            if (is_picture(klv.key)) {
                auto header=master.file.read(klv.start,size_t(klv.value.offset-klv.start));
                const auto size=picture(pictures);
                if (header.size()>17) put(header,17,size,header.size()-17);
                emit({nullptr,{},std::move(header),0});
                emit_picture(pictures++);
            } else if (is_partition(klv.key)) emit({nullptr,{},partition(klv,partitions++),0});
            else if (is_random_index(klv.key)) emit({nullptr,{},random_index(klv),0});
            else if (is_index(klv.key)) emit({nullptr,{},index(klv),0});
            else keep(klv.start,klv.end());
            ++k;
        }
    }

    UL fill_template() const {
        const auto found=std::ranges::find_if(doc.klvs,[](const Klv& klv) { return is_fill(klv.key); });
        require(found!=doc.klvs.end(),"The MXF has no fill to copy.");
        return found->key;
    }
};
}

void check_section_starts(const Movie& master,std::span<const PictureEdit> edits) {
    const auto& doc=*master.mxf;
    for (const auto& section:doc.sections) {
        if (section.sid!=doc.body_sid) continue;
        const auto unit=std::ranges::lower_bound(doc.packages,section.first,{},&Package::first);
        if (unit==doc.packages.end() || unit->first!=section.first) continue;
        const auto index=size_t(unit-doc.packages.begin());
        const auto [movie,place]=picture_origin(master,edits,index);
        const auto starts=[](const Movie& from,size_t at) { return from.tracks[Video].coded->pictures.at(at).starts_group; };
        supported(!starts(master,index) || starts(*movie,place),"A section of this MXF starts at frame "+std::to_string(index)+
                  ", and the fix has no picture group there. Match the master's GOP length and export the fix again.");
    }
}

bool check_layout(const Movie& master,std::span<const PictureEdit> edits) {
    const auto& doc=*master.mxf;
    const auto& old=master.tracks[Video].frames;
    const bool own_entries=has_own_entries(master);
    bool rewritten=false;
    for (const auto& edit:edits) for (auto i=edit.stored.first;i<edit.stored.end && !rewritten;++i) {
        const auto [movie,place]=picture_origin(master,edits,i);
        rewritten=movie->tracks[Video].frames.at(place).size!=old.at(size_t(i)).size ||
                  (own_entries && seek_entry(*movie,place)!=doc.seeks.at(size_t(i)));
    }
    if (!rewritten) return false;
    supported(!doc.clip_wrapped,"A clip-wrapped MXF needs replacement pictures with the same stored length.");
    supported(!doc.has_object_directory && !doc.avid_labels,"This MXF lists metadata offsets and needs replacement pictures with the same stored length.");
    supported(!doc.constant_index,"This MXF index needs replacement pictures with the same stored length.");
    supported(doc.aligned || !doc.has_fill,"This MXF fill layout needs replacement pictures with the same stored length.");
    return true;
}

Layout plan_layout(const Movie& master,std::span<const PictureEdit> edits,std::span<const uint64_t> pse) {
    Planner planner{master,edits,pse};
    if (!check_layout(master,edits)) {
        planner.fixed();
        require(planner.layout.size==master.file.size(),"The MXF layout plan is inconsistent.");
        return std::move(planner.layout);
    }
    planner.variable();
    return std::move(planner.layout);
}

}
