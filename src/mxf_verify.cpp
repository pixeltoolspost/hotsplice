// SPDX-License-Identifier: GPL-3.0-only
// Do not include mxf.hpp here. This file must stay independent of the writer.
#include "mxf_verify.hpp"
#include "engine.hpp"
#include "internal.hpp"

#include <algorithm>
#include <map>
#include <optional>
#include <set>

namespace patch {
namespace {
using Key = std::array<uint8_t,16>;

uint64_t be(const uint8_t* bytes,size_t count) {
    uint64_t value=0;
    while (count--) value=value<<8 | *bytes++;
    return value;
}

uint64_t field_at(const Bytes& bytes,size_t offset,size_t count) {
    require(offset<=bytes.size() && count<=bytes.size()-offset,"MXF check: a structure is truncated.");
    return be(bytes.data()+offset,count);
}

struct Item {
    Key key{};
    uint64_t at{},value{},end{};
    uint64_t size() const { return end-value; }
    // Bytes 8 to 14 select the SMPTE structure. Byte 7 is a registry version.
    bool is(std::array<uint8_t,7> kind) const { return std::equal(kind.begin(),kind.end(),key.begin()+8); }
    bool partition() const { return is({0x0d,1,2,1,1,2,4}) || is({0x0d,1,2,1,1,3,4}) || is({0x0d,1,2,1,1,4,4}); }
    bool rip() const { return is({0x0d,1,2,1,1,0x11,1}); }
    bool index() const { return is({0x0d,1,2,1,1,0x10,1}); }
    bool filler() const { return is({3,1,2,0x10,1,0,0}); }
    bool local_set() const { return key[4]==2 && key[5]==0x53 && is({0x0d,1,1,1,1,1,key[14]}); }
    bool essence(uint8_t kind) const {
        const bool registered=key[8]==0x0d && key[9]==1,avid=key[8]==0x0e && key[9]==4;
        return be(key.data(),4)==0x060e2b34 && key[4]==1 && key[5]==2 && (registered || avid) && key[10]==3 && key[11]==1 && key[12]==kind;
    }
    bool picture() const { return essence(0x15); }
    bool sound() const { return essence(0x16); }
    uint64_t header() const { return value-at; }
};

Item item_at(const File& file,uint64_t at) {
    Item item;
    item.at=at;
    std::array<uint8_t,17> head{};
    file.read(at,head.data(),head.size());
    // Avid's private list of metadata offsets and its root set have their own keys.
    require(be(head.data(),4)==0x060e2b34 || (be(head.data(),8)==0x9613b38a87348746 && be(head.data()+8,8)==0xf10296f056e04d2a) ||
            (be(head.data(),8)==0x8053080036210804 && be(head.data()+8,8)==0xb3b398a51c9011d4),
            "MXF check: a KLV key is missing.");
    std::copy_n(head.begin(),16,item.key.begin());
    uint64_t size=head[16];
    item.value=at+17;
    if (size>=0x80) {
        const size_t width=size-0x80;
        require(width>=1 && width<=8,"MXF check: a BER length is invalid.");
        std::array<uint8_t,8> length{};
        file.read(item.value,length.data(),width);
        size=be(length.data(),width);
        item.value+=width;
    }
    require(item.value<=file.size() && size<=file.size()-item.value,"MXF check: a KLV runs past the end.");
    item.end=item.value+size;
    return item;
}

void same_bytes(const File& expected,uint64_t from,const File& actual,uint64_t at,uint64_t size,
                const char* message,const Callbacks& callbacks) {
    Bytes a(size_t(std::min<uint64_t>(size,1024*1024))),b(a.size());
    while (size) {
        callbacks.check();
        const auto count=size_t(std::min<uint64_t>(size,a.size()));
        expected.read(from,a.data(),count);
        actual.read(at,b.data(),count);
        require(std::equal(a.begin(),a.begin()+count,b.begin()),message);
        from+=count;
        at+=count;
        size-=count;
    }
}

std::map<uint16_t,Bytes> set_fields(const File& file,const Item& item) {
    require(item.size()<=16*1024*1024,"MXF check: a metadata set is too large.");
    const auto bytes=file.read(item.value,size_t(item.size()));
    std::map<uint16_t,Bytes> fields;
    for (size_t at=0;at<bytes.size();) {
        const auto tag=uint16_t(field_at(bytes,at,2));
        const auto size=size_t(field_at(bytes,at+2,2));
        at+=4;
        require(size<=bytes.size()-at,"MXF check: a metadata property is truncated.");
        require(fields.emplace(tag,Bytes(bytes.begin()+at,bytes.begin()+at+size)).second,
                "MXF check: a metadata property is repeated.");
        at+=size;
    }
    return fields;
}

uint64_t property(const std::map<uint16_t,Bytes>& fields,uint16_t tag,size_t size) {
    const auto found=fields.find(tag);
    require(found!=fields.end() && found->second.size()==size,"MXF check: a required property is absent.");
    return be(found->second.data(),size);
}

struct Pack {
    size_t item;
    uint32_t kag,index_sid,body_sid;
    uint64_t current,previous,footer,header_bytes,index_bytes,body_offset;
};

struct Stream {
    uint32_t sid{};
    size_t partition{},first{},last{}; // items
    uint64_t from{},base{};            // file offset of its first byte, stream offset of that byte
};

// Every KLV in file order. Fill is recorded as the gap before the next item.
struct Walk {
    const File& file;
    std::vector<Item> items;
    std::vector<uint64_t> gaps;
    std::vector<Pack> packs;
    std::vector<Stream> streams;
    std::map<uint32_t,uint64_t> lengths;

    Walk(const File& input,const Callbacks& callbacks) : file(input) {
        uint64_t gap=0;
        for (uint64_t at=0;at<file.size();) {
            callbacks.check();
            const auto item=item_at(file,at);
            if (item.filler()) gap+=item.end-item.at;
            else {
                if (item.partition()) {
                    const auto pack=file.read(item.value,size_t(std::min<uint64_t>(item.size(),88)));
                    packs.push_back({items.size(),uint32_t(field_at(pack,4,4)),uint32_t(field_at(pack,48,4)),
                                     uint32_t(field_at(pack,60,4)),field_at(pack,8,8),field_at(pack,16,8),
                                     field_at(pack,24,8),field_at(pack,32,8),field_at(pack,40,8),field_at(pack,52,8)});
                }
                items.push_back(item);
                gaps.push_back(gap);
                gap=0;
            }
            at=item.end;
        }
        require(!packs.empty() && !gap && items.back().rip() && packs.front().item==0,
                "MXF check: the file does not run from a header partition to a random index pack.");
        for (size_t p=0;p<packs.size();++p) find_stream(p);
    }

    size_t partition_end(size_t p) const { return p+1<packs.size() ? packs[p+1].item : items.size()-1; }

    void find_stream(size_t p) {
        const auto& pack=packs[p];
        const auto last=partition_end(p);
        auto item=pack.item+1;
        const auto pass=[&](uint64_t bytes) {
            if (!bytes) return;
            require(item<last,"MXF check: a declared region is missing.");
            const auto end=items[item].at+bytes;
            while (item<last && items[item].at<end) ++item;
            require(items[item].at>=end && items[item].at-gaps[item]<=end,
                    "MXF check: a declared region ends inside a KLV.");
        };
        pass(pack.header_bytes);
        pass(pack.index_bytes);
        if (!pack.body_sid) {
            require(item==last,"MXF check: a partition holds undeclared data.");
            return;
        }
        auto& length=lengths[pack.body_sid];
        const auto end=items[last].at,from=item<last ? items[item].at : end;
        require(pack.body_offset==length,"MXF check: a body offset differs from the stored stream.");
        streams.push_back({pack.body_sid,p,item,last,from,length});
        length+=end-from;
    }

    uint32_t picture_sid() const {
        for (const auto& stream:streams)
            for (auto i=stream.first;i<stream.last;++i)
                if (items[i].picture()) return stream.sid;
        throw std::runtime_error("MXF check: there is no picture stream.");
    }
};

struct Table {
    uint64_t start{},duration{},step{},slices{};
    Bytes deltas,entries;
};

struct Unit { size_t first,last; uint64_t offset; };

// The programme as its own index, partitions and element order describe it.
struct Programme {
    const Walk& walk;
    uint32_t sid;
    std::vector<Unit> units;
    std::vector<Span> pictures;
    std::vector<size_t> picture_items;
    std::vector<Table> tables;
    bool clip=false,trailing=false;

    Programme(const Walk& source,const Callbacks& callbacks) : walk(source),sid(source.picture_sid()) {
        std::optional<Key> leader;
        for (const auto& stream:walk.streams) {
            if (stream.sid!=sid) continue;
            for (auto i=stream.first;i<stream.last;++i) {
                const auto& item=walk.items[i];
                if (!leader) leader=item.key;
                if (item.key==*leader) units.push_back({i,i,stream.base+(item.at-stream.from)});
                units.back().last=i+1;
                if (item.picture()) picture_items.push_back(i);
            }
        }
        require(picture_items.size()==units.size(),"MXF check: an edit unit does not hold one picture.");
        read_tables();
        clip=units.size()==1 && walk.items[units.front().first].key[14]==0x0d;
        const auto total=tables.back().start+tables.back().duration;
        if (!clip && units.size()==1 && total>1 && tables.front().step!=walk.lengths.at(sid)) clip=true;
        if (clip) split();
        else {
            for (const auto i:picture_items) pictures.push_back({walk.items[i].value,walk.items[i].size()});
            check_seeks(callbacks);
        }
    }

    void read_tables() {
        for (const auto& item:walk.items) {
            if (!item.index()) continue;
            const auto fields=set_fields(walk.file,item);
            if (property(fields,0x3f07,4)!=sid) continue;
            Table table;
            table.start=property(fields,0x3f0c,8);
            table.duration=property(fields,0x3f0d,8);
            if (fields.contains(0x3f05)) table.step=property(fields,0x3f05,4);
            if (fields.contains(0x3f08)) table.slices=property(fields,0x3f08,1);
            if (fields.contains(0x3f09)) table.deltas=fields.at(0x3f09);
            if (fields.contains(0x3f0a)) table.entries=fields.at(0x3f0a);
            const auto twin=std::find_if(tables.begin(),tables.end(),[&](const Table& t) { return t.start==table.start; });
            if (twin==tables.end()) tables.push_back(std::move(table));
            else require(twin->duration==table.duration && twin->step==table.step && twin->slices==table.slices &&
                         twin->deltas==table.deltas && twin->entries==table.entries,
                         "MXF check: two copies of the index disagree.");
        }
        require(!tables.empty(),"MXF check: the index is missing.");
        std::sort(tables.begin(),tables.end(),[](const Table& a,const Table& b) { return a.start<b.start; });
        uint64_t next=0;
        for (const auto& table:tables) {
            require(table.start==next,"MXF check: the index has a gap or overlap.");
            next+=table.duration;
        }
    }

    bool padding(uint64_t at,uint64_t end) const {
        if (at>=end || end-at>1024*1024) return false;
        const auto bytes=walk.file.read(at,size_t(end-at));
        return std::all_of(bytes.begin(),bytes.end(),[](uint8_t byte) { return !byte; });
    }

    void split() {
        const auto& item=walk.items[picture_items.front()];
        uint64_t previous=0;
        if (const auto step=tables.front().step) {
            require(item.size()%step==0,"MXF check: the clip index disagrees with its picture data.");
            for (;previous<item.size();previous+=step) pictures.push_back({item.value+previous,step});
        } else {
            std::vector<uint64_t> offsets;
            for (const auto& table:tables)
                for (uint64_t i=0;i<table.duration;++i)
                    offsets.push_back(field_at(table.entries,size_t(8+i*(11+4*table.slices)+3),8));
            // Zeros after the last indexed picture are Media Composer's padding. No picture is all zeros.
            if (offsets.back()!=item.size() && !padding(item.value+offsets.back(),item.value+item.size()))
                offsets.push_back(item.size());
            for (size_t i=0;i+1<offsets.size();++i) {
                require(offsets[i]==previous && offsets[i+1]>offsets[i] && offsets[i+1]<=item.size(),
                        "MXF check: the clip index disagrees with its picture data.");
                previous=offsets[i+1];
                pictures.push_back({item.value+offsets[i],offsets[i+1]-offsets[i]});
            }
        }
    }

    void check_seeks(const Callbacks& callbacks) const {
        uint64_t covered=0;
        for (const auto& table:tables) {
            const auto count=table.duration ? table.duration : units.size();
            for (uint64_t i=0;i<count;++i) {
                if (!(i&255)) callbacks.check();
                const auto entry=size_t(8+i*(11+4*table.slices));
                const auto offset=table.step ? (table.start+i)*table.step : field_at(table.entries,entry+3,8);
                if (table.start+i==units.size()) {
                    require(!table.step && offset==walk.lengths.at(sid),"MXF check: the last index entry is wrong.");
                    continue;
                }
                require(table.start+i<units.size(),"MXF check: the index runs past the last picture.");
                const auto& unit=units[size_t(table.start+i)];
                require(offset==unit.offset,"MXF check: seeking through the index misses an edit unit.");
                const auto base=walk.items[unit.first].at;
                bool picture=table.deltas.size()<=8 && walk.items[unit.first].picture();
                for (size_t d=8;d+6<=table.deltas.size();d+=6) {
                    const auto slice=field_at(table.deltas,d+1,1);
                    require(slice<=table.slices,"MXF check: an index delta names a missing slice.");
                    const auto target=base+field_at(table.deltas,d+2,4)+
                        (slice ? field_at(table.entries,entry+11+4*size_t(slice-1),4) : 0);
                    auto k=unit.first;
                    while (k<unit.last && walk.items[k].at<target) ++k;
                    require(k<unit.last && walk.items[k].at==target,"MXF check: an index delta misses its element.");
                    picture|=walk.items[k].picture();
                }
                require(picture,"MXF check: seeking through the index does not reach the picture.");
            }
            covered+=count;
        }
        require(covered>=units.size(),"MXF check: the index covers too few pictures.");
        if (tables.front().step)
            require(tables.front().step*units.size()==walk.lengths.at(sid),"MXF check: the index step disagrees with the stream.");
    }
};

void check_pointers(const Walk& walk) {
    const auto& file=walk.file;
    const auto tail=file.read(file.size()-4,4);
    const auto rip=walk.items.back();
    require(be(tail.data(),4)==rip.end-rip.at && rip.end==file.size() && rip.size()==12*walk.packs.size()+4,
            "MXF check: the random index pack does not list every partition.");
    const auto entries=file.read(rip.value,size_t(rip.size()));
    const auto footer=walk.items[walk.packs.back().item].at;
    for (size_t i=0;i<walk.packs.size();++i) {
        const auto& pack=walk.packs[i];
        const auto at=walk.items[pack.item].at;
        require(field_at(entries,12*i+4,8)==at && field_at(entries,12*i,4)==pack.body_sid && pack.current==at &&
                pack.previous==(i ? walk.items[walk.packs[i-1].item].at : 0) && (!pack.footer || pack.footer==footer),
                "MXF check: a partition pointer or stream ID disagrees with the random index pack.");
    }
}

using Properties = std::map<uint16_t,Bytes>;
struct Node { uint8_t kind; Properties fields; };

struct ProgrammeSound { std::array<uint8_t,4> number; unsigned channels{},frame_bytes{}; };

// Follows programme tracks to file tracks, one clip each, all starting at zero.
std::vector<ProgrammeSound> check_timeline(const Walk& walk,const Programme& programme) {
    std::map<Bytes,Node> nodes;
    const auto metadata_end=walk.partition_end(0);
    for (auto i=walk.packs.front().item+1;i<metadata_end;++i) {
        const auto& item=walk.items[i];
        if (!item.local_set()) continue;
        auto fields=set_fields(walk.file,item);
        const auto id=fields.find(0x3c0a);
        require(id!=fields.end(),"MXF check: a metadata set has no identity.");
        const auto key=id->second;
        nodes.emplace(key,Node{item.key[14],std::move(fields)});
    }
    const auto node=[&](const Bytes& bytes,size_t at) -> const Node& {
        require(at+16<=bytes.size(),"MXF check: a metadata reference is truncated.");
        const auto found=nodes.find(Bytes(bytes.begin()+at,bytes.begin()+at+16));
        require(found!=nodes.end(),"MXF check: a metadata reference does not resolve.");
        return found->second;
    };
    const auto get=[](const Node& n,uint16_t tag) -> const Bytes& {
        const auto found=n.fields.find(tag);
        require(found!=n.fields.end(),"MXF check: a required property is absent.");
        return found->second;
    };
    struct Clip { uint64_t id; std::array<uint8_t,4> number; Bytes definition,package; uint64_t source; bool clip; };
    const uint64_t frames=programme.pictures.size();
    const auto rate_of=[&](const Item& item) { return property(set_fields(walk.file,item),0x3f0b,8); };
    uint64_t rate=0;
    for (const auto& item:walk.items)
        if (item.index() && property(set_fields(walk.file,item),0x3f07,4)==programme.sid) { rate=rate_of(item); break; }
    const auto same=[](uint64_t a,uint64_t b) { return (a>>32)*(b&0xffffffff)==(b>>32)*(a&0xffffffff); };
    const Node* material=nullptr;
    std::map<Bytes,const Node*> sources;
    for (const auto& [id,n]:nodes) {
        (void)id;
        if (n.kind==0x36) {
            require(!material,"MXF check: there are two programme packages.");
            material=&n;
        }
        if (n.kind==0x37) sources[get(n,0x4401)]=&n;
    }
    const bool atom=walk.file.read(walk.items[walk.packs.front().item].value+64,16)[12]==0x10;
    const auto clips=[&](const Node& package,bool is_programme) {
        std::vector<Clip> result;
        const auto& list=get(package,0x4403);
        for (size_t at=8;at<list.size();at+=16) {
            const auto& track=node(list,at);
            if (track.kind!=0x3b) continue;
            const auto* part=&node(get(track,0x4803),0);
            const auto definition=get(*part,0x0201);
            const bool media=definition.size()==16 && ((definition[0]==6 && definition[10]==2 && definition[11]==2 && definition[12]<=2) ||
                (definition[0]==0x80 && definition[1]==0x7d));
            if (!media) continue;
            const auto* lead=part;
            if (lead->kind==0x0f && get(*lead,0x1001).size()==24) lead=&node(get(*lead,0x1001),8);
            if (is_programme && atom && lead->kind==0x11 && !sources.contains(get(*lead,0x1101))) {
                // Sound kept in its own file. Its bytes are not here, so only its place on the timeline can be checked.
                const auto own=property(track.fields,0x4b01,8);
                const auto units=double(property(lead->fields,0x0202,8))*double(own&0xffffffff)*double(rate>>32);
                const auto wanted=double(frames)*double(rate&0xffffffff)*double(own>>32);
                require(definition[0]==0x80 || definition[12]==2,"MXF check: a linked track is not sound.");
                require(!property(track.fields,0x4b02,8) && !property(lead->fields,0x1201,8) &&
                        std::abs(units-wanted)<=2*double(own&0xffffffff)*double(rate>>32),"MXF check: a linked track moves the sound.");
                continue;
            }
            if (part->kind==0x0f) {
                require(property(part->fields,0x0202,8)==frames,"MXF check: a timeline duration differs from the picture count.");
                const auto& components=get(*part,0x1001);
                require(components.size()==24,"MXF check: a programme track has more than one clip.");
                part=&node(components,8);
            }
            require(property(track.fields,0x4b02,8)==0 && same(property(track.fields,0x4b01,8),rate) &&
                    property(part->fields,0x0202,8)==frames,"MXF check: a track origin, rate or duration moves the media.");
            Clip clip{property(track.fields,0x4801,4),{},definition,{},0,part->kind==0x11};
            const auto& number=get(track,0x4804);
            require(number.size()==4,"MXF check: a track number is invalid.");
            std::copy(number.begin(),number.end(),clip.number.begin());
            if (clip.clip) {
                // A file package's own start only places it on its source tape.
                require(!is_programme || property(part->fields,0x1201,8)==0,"MXF check: a source clip start moves the media.");
                clip.package=get(*part,0x1101);
                clip.source=property(part->fields,0x1102,4);
            }
            result.push_back(std::move(clip));
        }
        return result;
    };
    require(material,"MXF check: the programme package is missing.");
    std::vector<ProgrammeSound> sounds;
    size_t picture_tracks=0;
    for (const auto& clip:clips(*material,true)) {
        const auto source=sources.find(clip.package);
        require(clip.clip && source!=sources.end(),"MXF check: a programme track leaves this file.");
        const auto stored=clips(*source->second,false);
        const auto target=std::find_if(stored.begin(),stored.end(),[&](const Clip& c) { return c.id==clip.source; });
        require(target!=stored.end() && target->definition==clip.definition,"MXF check: a programme track does not resolve.");
        const auto& unit=programme.units.front();
        const auto element=std::find_if(walk.items.begin()+long(unit.first),walk.items.begin()+long(unit.last),[&](const Item& item) {
            return std::equal(target->number.begin(),target->number.end(),item.key.begin()+12);
        });
        require(element!=walk.items.begin()+long(unit.last),"MXF check: a programme track has no stored element.");
        if (element->picture()) {
            ++picture_tracks;
            continue;
        }
        require(element->sound(),"MXF check: a programme track points to other data.");
        ProgrammeSound sound{target->number};
        const auto& root=node(get(*source->second,0x4701),0);
        const auto consider=[&](const Node& descriptor) {
            if ((descriptor.kind!=0x47 && descriptor.kind!=0x48) || !descriptor.fields.contains(0x3006) ||
                property(descriptor.fields,0x3006,4)!=target->id) return;
            sound.channels=unsigned(property(descriptor.fields,0x3d07,4));
            sound.frame_bytes=unsigned(property(descriptor.fields,0x3d0a,2));
        };
        if (root.kind==0x44) {
            const auto& list=get(root,0x3f01);
            for (size_t at=8;at<list.size();at+=16) consider(node(list,at));
        } else consider(root);
        sounds.push_back(sound);
    }
    require(picture_tracks==1,"MXF check: the programme does not have one picture track.");
    return sounds;
}

void check_gap(const Walk& before,const Walk& after,size_t item,const Pack& old_pack,const Pack& new_pack,
               bool moved,const Callbacks& callbacks) {
    const auto a=before.gaps[item],b=after.gaps[item];
    const auto a_at=before.items[item].at,b_at=after.items[item].at;
    if (a==b) {
        same_bytes(before.file,a_at-a,after.file,b_at-b,a,"MXF check: fill differs from the master.",callbacks);
        if (!moved) return;
    } else {
        require(moved,"MXF check: fill changed although every picture kept its length.");
        const uint64_t kag=new_pack.kag;
        require(kag>1 && a<b+2*kag+24 && b<a+2*kag+24,"MXF check: fill grew or shrank beyond one grid step.");
        if (b) {
            const auto fill=item_at(after.file,b_at-b);
            require(fill.filler() && fill.end==b_at,"MXF check: new fill is not one KLV.");
            for (auto at=fill.value;at<fill.end;) {
                const auto bytes=after.file.read(at,size_t(std::min<uint64_t>(fill.end-at,65536)));
                require(std::all_of(bytes.begin(),bytes.end(),[](uint8_t v) { return !v; }),"MXF check: new fill is not empty.");
                at+=bytes.size();
            }
        }
    }
    // An item next to fill keeps its place on the alignment grid.
    const auto old_place=(a_at-before.items[old_pack.item].at)%old_pack.kag;
    const auto new_place=(b_at-after.items[new_pack.item].at)%new_pack.kag;
    require((!a && !b) || old_place==new_place,"MXF check: an item left the alignment grid.");
}

// Compares two structures of equal size except for listed byte ranges.
void same_except(const Walk& before,const Item& a,const Walk& after,const Item& b,const std::vector<Span>& free) {
    require(a.size()==b.size() && a.size()<=16*1024*1024,"MXF check: a structure changed its size.");
    auto x=before.file.read(a.value,size_t(a.size())),y=after.file.read(b.value,size_t(b.size()));
    for (const auto span:free) {
        require(span.offset+span.size<=x.size(),"MXF check: a structure is truncated.");
        std::fill_n(x.begin()+long(span.offset),span.size,uint8_t(0));
        std::fill_n(y.begin()+long(span.offset),span.size,uint8_t(0));
    }
    require(x==y,"MXF check: a structure differs from the master beyond its offsets.");
}

std::vector<Span> index_offsets(const File& file,const Item& item,uint32_t sid) {
    const auto fields=set_fields(file,item);
    std::vector<Span> free;
    if (property(fields,0x3f07,4)!=sid || !fields.contains(0x3f0a)) return free;
    const auto bytes=file.read(item.value,size_t(item.size()));
    for (size_t at=0;at<bytes.size();) {
        const auto tag=field_at(bytes,at,2),size=field_at(bytes,at+2,2);
        at+=4;
        if (tag==0x3f0a) {
            const auto stride=field_at(bytes,at+4,4);
            require(stride>=11,"MXF check: the index entry size is invalid.");
            for (auto entry=at+8;entry+stride<=at+size;entry+=stride) free.push_back({entry+3,stride-3});
        }
        at+=size_t(size);
    }
    return free;
}
}

std::vector<StoredSound> stored_mxf_sounds(const File& file,const Callbacks& callbacks) {
    const Walk walk(file,callbacks);
    const Programme programme(walk,callbacks);
    std::vector<StoredSound> stored;
    std::map<std::array<uint8_t,4>,size_t> tracks;
    for (const auto& sound:check_timeline(walk,programme)) {
        require(tracks.emplace(sound.number,stored.size()).second,"MXF check: two sound tracks share one number.");
        stored.push_back({sound.channels,sound.frame_bytes,0,{}});
    }
    for (const auto& unit:programme.units)
        for (auto i=unit.first;i<unit.last;++i) {
            const auto& item=walk.items[i];
            std::array<uint8_t,4> number;
            std::copy_n(item.key.begin()+12,4,number.begin());
            const auto found=tracks.find(number);
            if (!item.sound() || found==tracks.end()) continue;
            auto& sound=stored[found->second];
            if (!sound.frame_bytes || !item.size()) continue;
            require(item.size()%sound.frame_bytes==0,"MXF check: a sound item ends inside a sample.");
            const auto count=item.size()/sound.frame_bytes;
            sound.runs.push_back({item.value,item.size(),sound.samples,count});
            sound.samples+=count;
        }
    return stored;
}

void verify_mxf_picture(const File& master,const File& donor,const File& output,Range range,const Callbacks& callbacks) {
    const Walk before(master,callbacks),fix(donor,callbacks),after(output,callbacks);
    const Programme original(before,callbacks),patch(fix,callbacks),delivered(after,callbacks);
    require(range.first<range.end && range.end<=original.pictures.size() && range.donor_first<=patch.pictures.size() &&
            range.end-range.first<=patch.pictures.size()-range.donor_first,"MXF check: the fix does not cover the range.");
    require(delivered.pictures.size()==original.pictures.size() && before.items.size()==after.items.size() &&
            before.packs.size()==after.packs.size() && delivered.sid==original.sid && delivered.clip==original.clip,
            "MXF check: the output has a different structure from the master.");
    bool moved=false;
    const auto expected=[&](size_t i) {
        const bool replaced=i>=range.first && i<range.end;
        return std::pair{replaced ? &donor : &master,
                         replaced ? patch.pictures[size_t(range.donor_first+i-range.first)] : original.pictures[i]};
    };
    for (size_t i=0;i<original.pictures.size();++i) {
        const auto [file,span]=expected(i);
        const auto actual=delivered.pictures[i];
        require(span.size==actual.size,"MXF check: a picture has the wrong length.");
        moved|=span.size!=original.pictures[i].size;
        same_bytes(*file,span.offset,output,actual.offset,span.size,i>=range.first && i<range.end ?
                   "MXF check: a replaced picture differs from the fix." :
                   "MXF check: bytes outside the replaced pictures differ from the master.",callbacks);
        callbacks.update(HOTSPLICE_VERIFYING,i+1,original.pictures.size());
    }
    require(!moved || !original.clip,"MXF check: a clip-wrapped picture changed its length.");
    if (!moved) require(master.size()==output.size(),"MXF check: the output length differs from the master.");
    size_t pack=0;
    for (size_t i=0;i<before.items.size();++i) {
        const auto& a=before.items[i];
        const auto& b=after.items[i];
        const auto& context=pack ? pack-1 : 0;
        check_gap(before,after,i,before.packs[context],after.packs[context],moved,callbacks);
        require(a.key==b.key && a.header()==b.header(),"MXF check: a KLV key or length field differs from the master.");
        if (!moved) require(a.at==b.at && a.end==b.end,"MXF check: a KLV moved although every picture kept its length.");
        if (a.partition()) ++pack;
        if (a.picture()) continue; // compared above
        if (moved) require(be(a.key.data(),4)==0x060e2b34,"MXF check: a list of metadata offsets would be stale.");
        if (moved && a.partition()) same_except(before,a,after,b,{{8,24},{52,8}});
        else if (moved && a.rip()) {
            std::vector<Span> free;
            for (size_t p=0;p<before.packs.size();++p) free.push_back({12*p+4,8});
            same_except(before,a,after,b,free);
        } else if (moved && a.index()) {
            const auto free=index_offsets(master,a,original.sid);
            same_except(before,a,after,b,free);
            // The three leading bytes of each entry are covered by the comparison above.
        } else {
            require(a.size()==b.size(),"MXF check: a KLV length differs from the master.");
            same_bytes(master,a.value,output,b.value,a.size(),
                       "MXF check: bytes outside the replaced pictures differ from the master.",callbacks);
        }
    }
    check_pointers(after);
    check_timeline(after,delivered);
}

void verify_mxf_sound(const File& master,const File& output,const std::vector<SoundChange>& changes,const Callbacks& callbacks) {
    require(master.size()==output.size(),"MXF check: the output length differs from the master.");
    const Walk walk(master,callbacks);
    const Programme programme(walk,callbacks);
    const auto sounds=check_timeline(walk,programme);
    std::map<std::array<uint8_t,4>,const SoundChange*> selected;
    for (const auto& change:changes) {
        const auto& sound=sounds.at(change.track);
        require(sound.channels && sound.frame_bytes && sound.frame_bytes%sound.channels==0 &&
                selected.emplace(sound.number,&change).second,"MXF check: an edited sound track is not plain PCM.");
    }
    std::map<const SoundChange*,uint64_t> positions;
    uint64_t compared=0;
    const auto unchanged=[&](uint64_t end) {
        same_bytes(master,compared,output,compared,end-compared,
                   "MXF check: bytes outside the replaced samples differ from the master.",callbacks);
        compared=end;
    };
    for (const auto& unit:programme.units)
        for (auto i=unit.first;i<unit.last;++i) {
            const auto& item=walk.items[i];
            std::array<uint8_t,4> number;
            std::copy_n(item.key.begin()+12,4,number.begin());
            const auto found=selected.find(number);
            if (!item.sound() || found==selected.end()) continue;
            const auto& change=*found->second;
            const auto& sound=sounds[change.track];
            const auto first=positions[&change],count=item.size()/sound.frame_bytes;
            positions[&change]=first+count;
            const auto from=std::max(first,change.start),end=std::min(first+count,change.end);
            if (from>=end) continue;
            unchanged(item.value+(from-first)*sound.frame_bytes);
            const auto width=sound.frame_bytes/sound.channels;
            const auto bytes=size_t((end-from)*sound.frame_bytes);
            const auto a=master.read(compared,bytes),b=output.read(compared,bytes);
            for (size_t at=0;at<bytes;at+=width) {
                const auto channel=unsigned(at/width%sound.channels);
                if (std::find(change.channels.begin(),change.channels.end(),channel)!=change.channels.end()) continue;
                require(std::equal(a.begin()+long(at),a.begin()+long(at+width),b.begin()+long(at)),
                        "MXF check: an unselected channel differs from the master.");
            }
            compared+=bytes;
        }
    unchanged(master.size());
    for (const auto& change:changes)
        require(change.start<change.end && change.end<=positions[&change],"MXF check: the edit runs past the sound track.");
}
}
