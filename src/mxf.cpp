// SPDX-License-Identifier: GPL-3.0-only
#include "mxf.hpp"
#include "engine.hpp"
#include "codecs/h26x.hpp"
#include "codecs/jpeg2000.hpp"
#include "codecs/prores.hpp"
#include "codecs/vc3.hpp"

#include <algorithm>
#include <bit>
#include <map>
#include <optional>
#include <set>
#include <span>
#include <utility>

extern "C" {
#include <libavutil/timecode.h>
}

namespace patch::mxf {
namespace {
using View = std::span<const uint8_t>;
using Fields = std::map<uint16_t,View>;

constexpr size_t max_run_in=65535;
constexpr size_t max_partitions=4096;
constexpr size_t max_klvs=16'000'000;
constexpr size_t max_elements=256;
constexpr size_t max_metadata=16*1024*1024;
constexpr size_t max_sets=4096;
constexpr size_t max_fields=256;
constexpr size_t max_primer=4096;

constexpr UL partition_prefix{0x06,0x0e,0x2b,0x34,0x02,0x05,0x01,0x01,0x0d,0x01,0x02,0x01,0x01};
constexpr UL local_prefix{0x06,0x0e,0x2b,0x34,0x02,0x53,0x01,0x01,0x0d,0x01,0x01,0x01,0x01,0x01};
constexpr UL essence_prefix{0x06,0x0e,0x2b,0x34,0x01,0x02,0x01,0x01,0x0d,0x01,0x03,0x01};
constexpr UL primer_key{0x06,0x0e,0x2b,0x34,0x02,0x05,0x01,0x01,0x0d,0x01,0x02,0x01,0x01,0x05,0x01,0};
constexpr UL rip_key{0x06,0x0e,0x2b,0x34,0x02,0x05,0x01,0x01,0x0d,0x01,0x02,0x01,0x01,0x11,0x01,0};
constexpr UL index_key{0x06,0x0e,0x2b,0x34,0x02,0x53,0x01,0x01,0x0d,0x01,0x02,0x01,0x01,0x10,0x01,0};
constexpr UL fill_key{0x06,0x0e,0x2b,0x34,0x01,0x01,0x01,0x02,0x03,0x01,0x02,0x10,0x01,0,0,0};
// Avid files list the byte offset of each metadata set under this private key.
constexpr UL object_directory{0x96,0x13,0xb3,0x8a,0x87,0x34,0x87,0x46,0xf1,0x02,0x96,0xf0,0x56,0xe0,0x4d,0x2a};
constexpr UL avid_root{0x80,0x53,0x08,0x00,0x36,0x21,0x08,0x04,0xb3,0xb3,0x98,0xa5,0x1c,0x90,0x11,0xd4};
constexpr UL avid_essence{0x06,0x0e,0x2b,0x34,0x01,0x02,0x01,0x01,0x0e,0x04,0x03,0x01};
constexpr UL op1a{0x06,0x0e,0x2b,0x34,0x04,0x01,0x01,0x01,0x0d,0x01,0x02,0x01,0x01,0x01,0x09,0};

bool prefix(View bytes,const UL& key,size_t size) {
    return bytes.size()>=size && std::equal(key.begin(),key.begin()+size,bytes.begin());
}

bool equal(View a,View b) { return std::ranges::equal(a,b); }

View slice(View bytes,size_t at,size_t size) {
    require(at<=bytes.size() && size<=bytes.size()-at,"Truncated MXF structure.");
    return bytes.subspan(at,size);
}

uint64_t number(View bytes,size_t at,size_t size) {
    uint64_t result=0;
    for (auto byte:slice(bytes,at,size)) result=(result<<8)|byte;
    return result;
}

UL label(View bytes,size_t at=0) {
    UL result;
    std::ranges::copy(slice(bytes,at,result.size()),result.begin());
    return result;
}

bool all_zero(View bytes) { return std::ranges::all_of(bytes,[](uint8_t byte){ return byte==0; }); }

bool partition_key(View key) {
    return prefix(key,partition_prefix,13) && key[13]>=2 && key[13]<=4 && key[15]==0;
}

bool essence(const UL& key) {
    return prefix(key,essence_prefix,7) && (std::equal(key.begin()+8,key.begin()+12,essence_prefix.begin()+8) ||
                                            std::equal(key.begin()+8,key.begin()+12,avid_essence.begin()+8));
}

bool fill(const UL& key) {
    auto normalized=key;
    if (normalized[7]==1) normalized[7]=2;
    return normalized==fill_key;
}

std::optional<uint64_t> header_offset(const File& file) {
    if (file.size()<16) return {};
    auto key=file.read(0,16);
    if (partition_key(key) && key[13]==2) return 0;
    // The run-in search is bounded by the MXF maximum. Ordinary MOV and WAVE
    // headers take the fast path.
    const std::string_view type(reinterpret_cast<const char*>(key.data()+4),4);
    if (type=="ftyp" || type=="moov" || type=="mdat" || type=="free" || type=="wide" ||
        (key[0]=='R' && key[1]=='I' && key[2]=='F' && key[3]=='F')) return {};
    auto head=file.read(0,size_t(std::min<uint64_t>(file.size(),max_run_in+16)));
    for (size_t at=1;at+16<=head.size();++at)
        if (head[at]==partition_prefix[0] && partition_key(View(head).subspan(at,16)) && head[at+13]==2)
            return at;
    return {};
}

Klv read_klv(const File& file,uint64_t start) {
    require(start<=file.size() && file.size()-start>=17,"Truncated MXF KLV header.");
    std::array<uint8_t,25> head{};
    const auto bytes=size_t(std::min<uint64_t>(head.size(),file.size()-start));
    file.read(start,head.data(),bytes);
    uint64_t size=head[16];
    size_t header=17;
    if (size&0x80) {
        const size_t length=size&0x7f;
        require(length && length<=8 && length<=bytes-header,"Invalid MXF BER length.");
        size=number(View(head).first(bytes),header,length);
        header+=length;
    }
    require(size<=file.size()-start-header,"MXF KLV extends beyond end of input.");
    require(prefix(head,partition_prefix,4) || prefix(head,object_directory,16) || prefix(head,avid_root,16),
            "Invalid MXF KLV key.");
    return {label(head),start,{start+header,size}};
}

struct Batch {
    View entries;
    size_t stride;
    size_t size() const { return entries.size()/stride; }
    View at(size_t index) const { return slice(entries,index*stride,stride); }
};

Batch batch(View bytes,size_t stride,size_t limit) {
    const auto count=number(bytes,0,4);
    const auto stored_stride=number(bytes,4,4);
    require((stored_stride==stride || !count) && // an empty array may state any entry size
            count<=limit && count*stride==bytes.size()-8,
            "Invalid MXF array count, stride or extent.");
    return {bytes.subspan(8),stride};
}

Partition read_partition(const File& file,const Klv& klv) {
    require(klv.value.size>=88 && klv.value.size<=88+16*max_elements,"Invalid MXF partition pack size.");
    const auto bytes=file.read(klv.value.offset,size_t(klv.value.size));
    Partition p{.pack=klv,.containers={}};
    p.major=uint16_t(number(bytes,0,2));
    p.minor=uint16_t(number(bytes,2,2));
    p.kag=std::max(uint32_t(number(bytes,4,4)),uint32_t(1)); // zero means the writer stated no grid (ST 377-1, 6.4.1)
    p.current=number(bytes,8,8);
    p.previous=number(bytes,16,8);
    p.footer=number(bytes,24,8);
    p.header_bytes=number(bytes,32,8);
    p.index_bytes=number(bytes,40,8);
    p.index_sid=uint32_t(number(bytes,48,4));
    p.body_offset=number(bytes,52,8);
    p.body_sid=uint32_t(number(bytes,60,4));
    p.pattern=label(bytes,64);
    const auto containers=batch(View(bytes).subspan(80),16,max_elements);
    for (size_t i=0;i<containers.size();++i) p.containers.push_back(label(containers.at(i)));
    require(p.header_bytes<=file.size()-klv.end() &&
            p.index_bytes<=file.size()-klv.end()-p.header_bytes,"MXF partition region extends beyond end of input.");
    return p;
}

Fields local_fields(View bytes) {
    Fields fields;
    while (!bytes.empty()) {
        require(fields.size()<max_fields,"MXF local-set field limit exceeded.");
        const auto tag=uint16_t(number(bytes,0,2));
        const auto size=size_t(number(bytes,2,2));
        require(fields.emplace(tag,slice(bytes,4,size)).second,"Duplicate MXF local tag.");
        bytes=bytes.subspan(4+size);
    }
    return fields;
}

View field(const Fields& fields,uint16_t tag,size_t size=0) {
    const auto it=fields.find(tag);
    require(it!=fields.end(),"Missing required MXF local-set field.");
    require(!size || it->second.size()==size,"Invalid MXF local-set field size.");
    return it->second;
}

uint64_t integer(const Fields& fields,uint16_t tag,size_t size) {
    return number(field(fields,tag,size),0,size);
}

struct Scan {
    Inventory inventory;
    std::vector<Partition> partitions;
    std::vector<Klv> klvs;
    std::optional<Klv> rip;
};

Scan scan(const File& file,uint64_t base,const Callbacks& callbacks) {
    Scan result;
    auto& out=result.inventory;
    out.run_in=base;
    std::map<UL,uint64_t> elements;
    for (auto pos=base;pos<file.size();) {
        callbacks.check();
        require(result.klvs.size()<max_klvs,"MXF KLV count limit exceeded.");
        const auto klv=read_klv(file,pos);
        result.klvs.push_back(klv);
        if (partition_key(klv.key)) {
            require(result.partitions.size()<max_partitions,"MXF partition count limit exceeded.");
            result.partitions.push_back(read_partition(file,klv));
        } else if (klv.key==rip_key) {
            require(!result.rip && klv.end()==file.size(),"MXF RIP must be unique and last.");
            result.rip=klv;
        } else if (klv.key==index_key) {
            ++out.index_segments;
        } else if (essence(klv.key)) {
            ++elements[klv.key];
            require(elements.size()<=max_elements,"MXF essence element count limit exceeded.");
        }
        pos=klv.end();
    }
    const auto& header=result.partitions.front();
    out.pattern_ul=header.pattern;
    out.containers=header.containers;
    out.partitions=result.partitions.size();
    out.rip=result.rip.has_value();
    auto pattern=header.pattern;
    pattern[7]=op1a[7]; // Registry version does not identify the operational pattern family.
    out.pattern="other";
    if (prefix(pattern,op1a,12)) {
        if (pattern[12]==0x10) out.pattern="OP-Atom";
        else if (pattern[12]==1 && pattern[13]==1) out.pattern="OP1a";
    }
    for (const auto& [key,count]:elements) out.elements.push_back({key,count});
    return result;
}

using Primer = std::map<uint16_t,UL>;

Primer read_primer(View bytes) {
    const auto entries=batch(bytes,18,max_primer);
    Primer primer;
    std::set<UL> labels;
    for (size_t i=0;i<entries.size();++i) {
        const auto entry=entries.at(i);
        const auto tag=uint16_t(number(entry,0,2));
        const auto ul=label(entry,2);
        require(tag && primer.emplace(tag,ul).second && labels.insert(ul).second,
                "Duplicate or invalid MXF primer mapping.");
    }
    return primer;
}

#include "mxf_labels.inc"

UL unversioned(UL value) {
    value[7]=0; // Registry version does not identify the item.
    return value;
}

void check_primer(const Primer& primer) {
    for (const auto& [tag,ul]:primer) {
        const auto known=property_labels.find(tag);
        require(known==property_labels.end() || unversioned(known->second)==unversioned(ul),
                "MXF primer mapping disagrees with a property UL.");
    }
}

struct Set {
    uint8_t kind;
    UL key;
    Bytes bytes;
    Fields fields;
};

struct Graph {
    Primer primer;
    std::map<UL,Set> sets;
    uint64_t unrecognized{};

    const Fields& resolve(View reference,uint8_t kind) const {
        const auto& found=any(reference);
        require(found.kind==kind,"Mis-typed MXF metadata reference.");
        return found.fields;
    }
    const Set& any(View reference) const {
        const auto found=sets.find(label(reference));
        require(found!=sets.end(),"Unresolved MXF metadata reference.");
        return found->second;
    }
};

void read_set(Graph& graph,const File& file,const Klv& klv) {
    require(graph.sets.size()<max_sets && klv.value.size<=max_metadata,"MXF metadata set limit exceeded.");
    if (!prefix(klv.key,partition_prefix,4) || klv.key[4]!=2 || klv.key[5]!=0x53) {
        ++graph.unrecognized;
        return;
    }
    const bool structural=unversioned(klv.key)[8]==0x0d && std::equal(klv.key.begin()+8,klv.key.begin()+14,local_prefix.begin()+8) &&
                          !klv.key[15];
    auto bytes=file.read(klv.value.offset,size_t(klv.value.size));
    auto fields=local_fields(bytes);
    if (structural)
        for (const auto& [tag,value]:fields) {
            (void)value;
            require(!property_labels.contains(tag) || graph.primer.contains(tag),"MXF primer lacks a structural property.");
        }
    const auto uid=fields.find(0x3c0a);
    // A set with no instance identity cannot be the target of a reference.
    if (uid==fields.end() && !structural) {
        ++graph.unrecognized;
        return;
    }
    const auto id=label(field(fields,0x3c0a,16));
    if (!structural) ++graph.unrecognized;
    require(!all_zero(id) && graph.sets.emplace(id,Set{structural ? klv.key[14] : uint8_t(0),unversioned(klv.key),std::move(bytes),std::move(fields)}).second,
            "Duplicate or zero MXF metadata instance UID.");
}

using Rate = std::array<uint32_t,2>;

Rate rate(View bytes) {
    const auto n=number(bytes,0,4), d=number(bytes,4,4);
    require(n && d && n<=INT32_MAX && d<=INT32_MAX,"Invalid MXF rational.");
    return {uint32_t(n),uint32_t(d)};
}

bool same_rate(Rate a,Rate b) { return uint64_t(a[0])*b[1]==uint64_t(b[0])*a[1]; }

enum class Data { Picture, Sound, Timecode, Other };

Data data_definition(View bytes) {
    constexpr UL definitions{0x06,0x0e,0x2b,0x34,0x04,0x01,0x01,0,0x01,0x03,0x02};
    const auto ul=unversioned(label(bytes));
    if (prefix(ul,definitions,11)) {
        if (ul[11]==2 && ul[12]==1) return Data::Picture;
        if (ul[11]==2 && ul[12]==2) return Data::Sound;
        if (ul[11]==1 && ul[12]==1) return Data::Timecode;
        return Data::Other;
    }
    // AAF identifiers written by older applications for the same three kinds.
    constexpr UL picture{0x80,0x7d,0x00,0x60,0x08,0x14,0x3e,0x6f,0x6f,0x3c,0x8c,0xe1,0x6c,0xef,0x11,0xd2};
    constexpr UL sound{0x80,0x7d,0x00,0x60,0x08,0x14,0x3e,0x6f,0x78,0xe1,0xeb,0xe1,0x6c,0xef,0x11,0xd2};
    constexpr UL timecode{0x80,0x7f,0x00,0x60,0x08,0x14,0x3e,0x6f,0x7f,0x27,0x5e,0x81,0x77,0xe5,0x11,0xd2};
    if (equal(bytes,picture)) return Data::Picture;
    if (equal(bytes,sound)) return Data::Sound;
    return equal(bytes,timecode) ? Data::Timecode : Data::Other;
}

struct TimelineTrack {
    uint32_t id{},number{};
    Data data{};
    Rate edit_rate{};
    uint64_t origin{},duration{};
    const Set* component{}; // null for a sequence with several components
    std::string name;
};

std::string utf16_text(View bytes) {
    std::string text;
    for (size_t at=0;at+1<bytes.size();at+=2) {
        const auto unit=number(bytes,at,2);
        if (!unit) break;
        if (unit<0x20 || unit>0x7e) return {}; // Names are display text only.
        text+=char(unit);
    }
    return text;
}

std::vector<TimelineTrack> timeline(const Graph& graph,const Fields& package) {
    std::vector<TimelineTrack> result;
    std::set<uint32_t> ids;
    const auto references=batch(field(package,0x4403),16,max_sets);
    for (size_t i=0;i<references.size();++i) {
        const auto& set=graph.any(references.at(i));
        if (set.kind==0x39 || set.kind==0x3a) continue; // event and static metadata tracks
        require(set.kind==0x3b,"Mis-typed MXF track reference.");
        const auto& track=set.fields;
        TimelineTrack entry;
        entry.id=uint32_t(integer(track,0x4801,4));
        entry.number=uint32_t(integer(track,0x4804,4));
        require(ids.insert(entry.id).second,"Duplicate MXF track ID.");
        entry.edit_rate=rate(field(track,0x4b01,8));
        entry.origin=integer(track,0x4b02,8);
        if (track.contains(0x4802)) entry.name=utf16_text(field(track,0x4802));
        const auto* segment=&graph.any(field(track,0x4803,16));
        entry.data=data_definition(field(segment->fields,0x0201,16));
        entry.duration=segment->fields.contains(0x0202) ? integer(segment->fields,0x0202,8) : UINT64_MAX;
        if (segment->kind==0x0f) {
            const auto components=batch(field(segment->fields,0x1001),16,max_sets);
            if (components.size()==1) {
                const auto& component=graph.any(components.at(0));
                require(data_definition(field(component.fields,0x0201,16))==entry.data &&
                        (!component.fields.contains(0x0202) || integer(component.fields,0x0202,8)==entry.duration),
                        "MXF track, sequence or component duration/type mismatch.");
                entry.component=&component;
            }
        } else entry.component=segment;
        result.push_back(std::move(entry));
    }
    return result;
}

struct Regions {
    std::vector<Section> sections;
    std::vector<size_t> metadata_first,metadata_last;
};

bool closed(const Partition& p) { return p.pack.key[14]==2 || p.pack.key[14]==4; }

std::set<UL> container_families(const Partition& partition) {
    std::set<UL> families;
    for (const auto& container:partition.containers) families.insert(unversioned(container));
    return families;
}

void validate_partitions(const File& file,const Scan& scan) {
    const auto& parts=scan.partitions;
    const auto& header=parts.front();
    const auto& footer=parts.back();
    supported(header.pack.start==0,"The file has extra data before its MXF header (a run-in).");
    supported(scan.inventory.pattern!="other","Only self-contained OP1a and OP-Atom files with one clip are supported.");
    supported(parts.size()>=2 && footer.pack.key[13]==4,"Incomplete MXF: a closed footer is required.");
    supported(scan.rip.has_value(),"This MXF has no list of its partitions (RIP) at the end, and Hot/Splice needs one.");
    supported(header.pack.key[14]==4 && footer.pack.key[14]==4,"The file was not finalized. It has an open or incomplete partition.");
    std::map<uint32_t,uint64_t> streams;
    for (size_t i=0;i<parts.size();++i) {
        const auto& p=parts[i];
        require(p.pack.key[13]==(i ? i+1==parts.size() ? 4 : 3 : 2),"Invalid MXF partition order.");
        supported(p.pack.key[14]!=0x11,"This MXF has a generic stream partition, which Hot/Splice cannot repair.");
        supported(closed(p),"The file was not finalized. It has an open or incomplete partition.");
        supported(p.major==1 && (p.minor==2 || p.minor==3),"Unsupported MXF partition version.");
        require(unversioned(p.pattern)==unversioned(header.pattern) && container_families(p)==container_families(header),
                "MXF partition labels disagree.");
        require(p.current==p.pack.start && p.previous==(i ? parts[i-1].current : 0) &&
                (p.footer==footer.pack.start || (!p.footer && i+1<parts.size() && p.pack.key[14]!=4) || !p.footer),
                "MXF partition offsets or chain disagree.");
        require(!p.index_bytes || p.index_sid,"MXF partition index region and IndexSID disagree.");
    }
    require(scan.rip->value.size==12*parts.size()+4,"MXF RIP size does not match partition count.");
    const auto rip=file.read(scan.rip->value.offset,size_t(scan.rip->value.size));
    for (size_t i=0;i<parts.size();++i)
        require(number(rip,12*i,4)==parts[i].body_sid && number(rip,12*i+4,8)==parts[i].current,
                "MXF RIP offset or BodySID disagrees with partition.");
    require(number(rip,rip.size()-4,4)==scan.rip->end()-scan.rip->start,"MXF RIP trailing size disagrees.");
}

// Splits every partition into its declared metadata, index and essence regions.
Regions partition_regions(const Scan& scan) {
    Regions result;
    std::map<uint32_t,uint64_t> streams;
    const auto& klvs=scan.klvs;
    const auto index_at=[&](uint64_t offset) {
        const auto found=std::ranges::lower_bound(klvs,offset,{},&Klv::start);
        require(found!=klvs.end() && found->start==offset,"MXF partition region ends inside a KLV.");
        return size_t(found-klvs.begin());
    };
    for (size_t i=0;i<scan.partitions.size();++i) {
        const auto& p=scan.partitions[i];
        const auto end=i+1<scan.partitions.size() ? scan.partitions[i+1].pack.start : scan.rip->start;
        const auto last=index_at(end);
        auto at=index_at(p.pack.start)+1;
        const auto skip=[&] { while (at<last && fill(klvs[at].key)) ++at; };
        const auto region=[&](uint64_t bytes) {
            skip();
            require(at<last && bytes<=end-klvs[at].start,"MXF partition region extends outside its partition.");
            const auto first=at;
            at=index_at(klvs[at].start+bytes);
            return first;
        };
        result.metadata_first.push_back(at);
        if (p.header_bytes) result.metadata_first.back()=region(p.header_bytes);
        result.metadata_last.push_back(p.header_bytes ? at : result.metadata_first.back());
        if (p.index_bytes) {
            const auto first=region(p.index_bytes);
            for (auto k=first;k<at;++k)
                require(klvs[k].key==index_key || fill(klvs[k].key),"Unsupported MXF index region KLV.");
        }
        skip();
        const auto start=at<last ? klvs[at].start : end;
        auto& stream=streams[p.body_sid];
        if (!p.body_sid) {
            require(at==last && !p.body_offset,"Unaccounted MXF data outside a declared stream.");
            continue;
        }
        require(p.body_offset==stream,"MXF partition BodyOffset disagrees with its stream.");
        for (auto k=at;k<last;++k)
            require(klvs[k].key!=index_key,"MXF index segment lies outside a declared index region.");
        result.sections.push_back({i,at,last,p.body_sid,start,end,stream});
        stream+=end-start;
    }
    return result;
}

Graph read_metadata(const File& file,const Scan& scan,const Regions& regions) {
    Graph graph;
    const auto first=regions.metadata_first.front(),last=regions.metadata_last.front();
    require(first<last && scan.klvs[first].key==primer_key && scan.klvs[first].value.size<=8+18*max_primer,
            "Missing or invalid MXF header primer.");
    require(scan.partitions.front().header_bytes<=max_metadata,"Invalid MXF header metadata region.");
    graph.primer=read_primer(file.read(scan.klvs[first].value.offset,size_t(scan.klvs[first].value.size)));
    // Cinema picture labels need a package-specific refusal even when the primer has the Interop variant.
    // This is only a refusal: ordinary files still go through the unchanged strict primer check.
    constexpr UL jpeg2000{0x06,0x0e,0x2b,0x34,0x04,0x01,0x01,0,0x04,0x01,0x02,0x02,0x03,0x01};
    const auto coding_tag=graph.primer.find(0x3201);
    if (coding_tag!=graph.primer.end() && unversioned(coding_tag->second)==unversioned(property_labels.at(0x3201))) {
        for (auto k=first+1;k<last;++k) {
            const auto& item=scan.klvs[k];
            const auto kind=item.key[14];
            if (!prefix(unversioned(item.key),unversioned(local_prefix),14) ||
                (kind!=0x27 && kind!=0x28 && kind!=0x29 && kind!=0x51) || item.value.size>max_metadata) continue;
            try {
                const auto bytes=file.read(item.value.offset,size_t(item.value.size));
                std::optional<UL> found;
                size_t at=0, count=0;
                while (at<bytes.size()) {
                    require(++count<=max_fields,"Too many MXF local fields.");
                    const auto tag=number(bytes,at,2), length=number(bytes,at+2,2);
                    at+=4;
                    const auto value=slice(bytes,at,size_t(length));
                    if (tag==0x3201) {
                        require(!found && length==16,"Invalid MXF picture coding label.");
                        found=unversioned(label(value));
                    }
                    at+=size_t(length);
                }
                if (!found) continue;
                const auto coding=*found;
                supported(!prefix(coding,jpeg2000,14) || coding[14]!=1 || coding[15]<3 || coding[15]>0x10,
                          "This JPEG 2000 is made for a cinema package (DCP), which lists a checksum for each file. Hot/Splice can't repair one.");
            } catch (const Unsupported&) { throw; }
              catch (const std::system_error&) { throw; }
              catch (const std::exception&) { /* The ordinary metadata checks report malformed sets. */ }
        }
    }
    check_primer(graph.primer);
    std::vector<size_t> originals;
    for (auto k=first;k<last;++k)
        if (!fill(scan.klvs[k].key)) {
            originals.push_back(k);
            if (k!=first) read_set(graph,file,scan.klvs[k]);
        }
    // Every repeated copy must say what the header says, or readers can disagree.
    for (size_t i=1;i<scan.partitions.size();++i) {
        size_t matched=0;
        for (auto k=regions.metadata_first[i];k<regions.metadata_last[i];++k) {
            const auto& copy=scan.klvs[k];
            if (fill(copy.key)) continue;
            supported(matched<originals.size(),"Repeated MXF metadata differs from the header.");
            const auto& original=scan.klvs[originals[matched++]];
            supported(copy.key==original.key && copy.value.size==original.value.size && copy.value.size<=max_metadata &&
                      file.read(copy.value.offset,size_t(copy.value.size))==
                          file.read(original.value.offset,size_t(original.value.size)),
                      "Repeated MXF metadata differs from the header.");
        }
        supported(!matched || matched==originals.size(),"Repeated MXF metadata differs from the header.");
    }
    return graph;
}

constexpr std::array<uint8_t,4> d10_picture_number{5,1,1,0},d10_sound_number{6,1,0x10,0};
bool d10_element(const UL& key,const std::array<uint8_t,4>& track) {
    return essence(key) && key[8]==0x0d && key[9]==1 && std::equal(track.begin(),track.end(),key.begin()+12);
}
bool picture_key(const UL& key) { return (essence(key) && key[12]==0x15) || d10_element(key,d10_picture_number); }
bool sound_key(const UL& key) { return (essence(key) && key[12]==0x16) || d10_element(key,d10_sound_number); }
bool data_key(const UL& key) { return essence(key) && key[12]==0x17; }
bool system_item(const UL& key) {
    return prefix(key,partition_prefix,5) && std::equal(key.begin()+8,key.begin()+12,essence_prefix.begin()+8) &&
           (key[12]==4 || key[12]==0x14);
}

uint32_t find_picture_stream(const Scan& scan,const Regions& regions) {
    uint32_t sid=0;
    for (const auto& section:regions.sections)
        for (auto k=section.first;k<section.last;++k)
            if (picture_key(scan.klvs[k].key)) {
                supported(!sid || sid==section.sid,"MXF picture occurs in more than one essence stream.");
                sid=section.sid;
            }
    supported(sid!=0,"The MXF has no supported picture essence.");
    return sid;
}

constexpr UL package_set{0x06,0x0e,0x2b,0x34,0x02,0x43,0x01,0,0x0d,0x01,0x03,0x01,0x04,0x01,0x02}; // then an item count

// A package metadata set counts its items in the last byte of its key, so one element can have several keys. Sony cameras
// add a recording mark to the first frame's set.
bool same_element(const UL& a,const UL& b) {
    return a==b || (prefix(unversioned(a),package_set,15) && prefix(unversioned(b),package_set,15));
}

// A content package is every KLV from one leading element to the next. All must repeat one element order.
void read_packages(Scan& scan,const Regions& regions,uint32_t sid,Document& out) {
    std::vector<UL> order;
    for (const auto& section:regions.sections) {
        if (section.sid!=sid) continue;
        auto element=order.size();
        for (auto k=section.first;k<section.last;++k) {
            const auto& klv=scan.klvs[k];
            if (fill(klv.key)) continue;
            supported(essence(klv.key) ? picture_key(klv.key) || sound_key(klv.key) || data_key(klv.key) : system_item(klv.key),
                      "Unsupported MXF item in the picture stream.");
            const bool leads=order.empty() || same_element(klv.key,order.front());
            if (leads) {
                require(out.packages.empty() || element==order.size(),"MXF content packages differ in their elements.");
                out.packages.push_back({k,section.stream+(klv.start-section.start)});
                element=0;
            }
            require(!out.packages.empty() && (section.first!=k || leads),"MXF partition divides a content package.");
            if (out.packages.size()==1) {
                require(element==0 || std::ranges::find(order,klv.key)==order.end(),"MXF content package repeats an element.");
                order.push_back(klv.key);
                require(order.size()<=max_elements,"MXF essence element count limit exceeded.");
            } else require(element<order.size() && same_element(order[element],klv.key),"MXF content packages differ in their elements.");
            ++element;
        }
        require(element==order.size(),"MXF partition divides a content package.");
        out.stream_bytes=section.stream+(section.end-section.start);
    }
    require(std::ranges::count_if(order,picture_key)==1,"MXF content package needs exactly one picture element.");
    out.elements=std::move(order);
}

struct Delta { uint8_t slice; uint32_t bytes; };
struct Segment {
    uint64_t start{},duration{};
    uint32_t step{};
    std::vector<Delta> deltas;
    unsigned slices{};
    Bytes entries;
};

Segment read_segment(const File& file,const Klv& klv,uint32_t sid,uint32_t index_sid,Rate edit_rate) {
    require(klv.value.size<=max_metadata,"MXF index segment size limit exceeded.");
    const auto bytes=file.read(klv.value.offset,size_t(klv.value.size));
    const auto fields=local_fields(bytes);
    Segment result;
    require(same_rate(rate(field(fields,0x3f0b,8)),edit_rate) && integer(fields,0x3f07,4)==sid &&
            integer(fields,0x3f06,4)==index_sid,"MXF index edit rate or SID disagrees with the picture stream.");
    result.start=integer(fields,0x3f0c,8);
    result.duration=integer(fields,0x3f0d,8);
    result.step=fields.contains(0x3f05) ? uint32_t(integer(fields,0x3f05,4)) : 0;
    result.slices=fields.contains(0x3f08) ? unsigned(integer(fields,0x3f08,1)) : 0;
    supported(!fields.contains(0x3f0e) || !integer(fields,0x3f0e,1),"Unsupported MXF index position table.");
    if (fields.contains(0x3f09)) {
        const auto deltas=batch(field(fields,0x3f09),6,max_elements);
        for (size_t i=0;i<deltas.size();++i) {
            const auto entry=deltas.at(i);
            supported(entry[0]==0 || entry[0]==0xff,"The index reorders pictures.");
            require(entry[1]<=result.slices,"Invalid MXF index delta slice.");
            result.deltas.push_back({entry[1],uint32_t(number(entry,2,4))});
        }
    }
    if (fields.contains(0x3f0a)) {
        const auto entries=batch(field(fields,0x3f0a),11+4*result.slices,max_klvs);
        result.entries=Bytes(entries.entries.begin(),entries.entries.end());
        supported(entries.size()==result.duration || !entries.size(),"The MXF index doesn't have one entry for each picture.");
    }
    require(result.step ? result.entries.empty() && !result.slices : result.duration && !result.entries.empty(),
            "Invalid MXF index segment mode or duration.");
    return result;
}

bool same_segment(const Segment& a,const Segment& b) {
    return a.start==b.start && a.duration==b.duration && a.step==b.step && a.slices==b.slices && a.entries==b.entries &&
           std::ranges::equal(a.deltas,b.deltas,[](Delta x,Delta y) { return x.slice==y.slice && x.bytes==y.bytes; });
}

std::vector<Segment> read_index(const File& file,const Callbacks& callbacks,const Scan& scan,uint32_t sid,
                                uint32_t index_sid,Rate edit_rate) {
    std::vector<Segment> segments;
    for (const auto& klv:scan.klvs) {
        if (klv.key!=index_key) continue;
        callbacks.check();
        const auto bytes=file.read(klv.value.offset,size_t(std::min<uint64_t>(klv.value.size,max_metadata)));
        const auto fields=local_fields(bytes);
        if (integer(fields,0x3f06,4)!=index_sid && integer(fields,0x3f07,4)!=sid) continue;
        auto segment=read_segment(file,klv,sid,index_sid,edit_rate);
        const auto repeated=std::ranges::find_if(segments,[&](const Segment& other) { return other.start==segment.start; });
        if (repeated==segments.end()) segments.push_back(std::move(segment));
        else require(same_segment(*repeated,segment),"Repeated MXF index segments disagree.");
    }
    supported(!segments.empty(),"The MXF has no index for its picture stream.");
    std::ranges::sort(segments,{},&Segment::start);
    uint64_t next=0;
    for (const auto& segment:segments) {
        require(segment.start==next && bool(segment.step)==bool(segments.front().step) &&
                segment.step==segments.front().step,"MXF index segments overlap, leave a gap or change mode.");
        require(segment.duration<=max_klvs-next,"MXF index duration exceeds the edit-unit limit.");
        next+=segment.duration;
        require(segment.duration || segments.size()==1,"An open-ended MXF index needs a single segment.");
    }
    return segments;
}

struct IndexEntry { uint64_t offset; View slices; std::array<uint8_t,3> seek{}; };

IndexEntry index_entry(const Segment& segment,uint64_t unit) {
    if (segment.step) return {unit*segment.step,{},{}};
    const auto stride=11+4*segment.slices;
    const auto entry=View(segment.entries).subspan(size_t(unit-segment.start)*stride,stride);
    return {number(entry,3,8),entry.subspan(11),{entry[0],entry[1],entry[2]}};
}

void check_frame_index(const Callbacks& callbacks,const Scan& scan,const std::vector<Segment>& segments,Document& out) {
    const auto units=out.packages.size();
    const auto covered=segments.back().start+segments.back().duration;
    out.trailing_entry=covered==units+1;
    require(!covered || covered==units || out.trailing_entry,"MXF index does not cover every picture edit unit.");
    supported(!out.trailing_entry || !segments.front().step,"Unsupported MXF constant index duration.");
    if (segments.front().step)
        require(uint64_t(segments.front().step)*units==out.stream_bytes,
                "MXF constant index byte count disagrees with essence.");
    for (const auto& segment:segments) {
        const auto end=segment.duration ? segment.start+segment.duration : units;
        for (auto i=segment.start;i<end;++i) {
            if (!(i&255)) callbacks.check();
            const auto entry=index_entry(segment,i);
            if (i==units) {
                require(entry.offset==out.stream_bytes,"The final MXF index entry disagrees with the stream length.");
                continue;
            }
            if (!segment.step) out.seeks.push_back(entry.seek);
            const auto& package=out.packages[size_t(i)];
            require(entry.offset==package.stream,"MXF index offset disagrees with essence.");
            const auto start=scan.klvs[package.first].start;
            const auto last=i+1<units ? out.packages[size_t(i)+1].first : scan.klvs.size();
            bool picture=segment.deltas.empty() && picture_key(scan.klvs[package.first].key);
            uint64_t previous=0;
            for (unsigned s=0;s<segment.slices;++s) {
                const auto value=number(entry.slices,4*s,4);
                require(value>=previous,"MXF index slice offsets are out of order.");
                previous=value;
            }
            for (const auto& delta:segment.deltas) {
                const auto target=start+(delta.slice ? number(entry.slices,4*(delta.slice-1),4) : 0)+delta.bytes;
                size_t seen=0;
                auto k=package.first;
                for (;k<last && seen<out.elements.size() && scan.klvs[k].start<target;++k) seen+=!fill(scan.klvs[k].key);
                require(k<last && seen<out.elements.size() && scan.klvs[k].start==target && !fill(scan.klvs[k].key),
                        "MXF index delta disagrees with an essence element.");
                picture|=picture_key(scan.klvs[k].key);
            }
            require(picture,"MXF index does not address the picture element.");
        }
    }
}

constexpr auto reordered="The MXF index says that these pictures depend on each other.";

// Clip wrapping stores every picture in one KLV. Index offsets count from its value.
void split_clip(const File& file,const Scan& scan,const std::vector<Segment>& segments,uint64_t duration,Document& out) {
    supported(out.packages.size()==1 && out.elements.size()==1,"MXF clip wrapping needs a single picture KLV.");
    const auto value=scan.klvs[out.packages.front().first].value;
    for (const auto& segment:segments)
        supported(!segment.slices && segment.deltas.size()<=1 && (segment.deltas.empty() || !segment.deltas.front().bytes),
                  "Unsupported MXF clip index layout.");
    const auto covered=segments.back().start+segments.back().duration;
    if (const auto step=segments.front().step) {
        require(value.size%step==0 && (!covered || covered==value.size/step),"MXF clip index disagrees with the picture length.");
        for (uint64_t at=0;at<value.size;at+=step) out.pictures.push_back({value.offset+at,step});
        return;
    }
    std::vector<uint64_t> offsets;
    for (const auto& segment:segments)
        for (auto i=segment.start;i<segment.start+segment.duration;++i) {
            const auto entry=index_entry(segment,i);
            supported(!entry.seek[0] && !entry.seek[1],reordered);
            offsets.push_back(entry.offset);
        }
    // Media Composer can fill the KLV with zeros after the last picture. Its last index entry marks where they start.
    constexpr uint64_t max_padding=1024*1024;
    const auto padding=value.size-std::min(offsets.back(),value.size);
    const bool padded=offsets.size()==duration+1 && padding && padding<=max_padding && [&] {
        const auto bytes=file.read(value.offset+offsets.back(),size_t(padding));
        return std::all_of(bytes.begin(),bytes.end(),[](uint8_t byte) { return !byte; });
    }();
    if (padded) out.clip_padding=padding;
    out.trailing_entry=offsets.back()==value.size || padded;
    if (!out.trailing_entry) offsets.push_back(value.size);
    require(offsets.front()==0,"MXF clip index does not start with the first picture.");
    for (size_t i=0;i+1<offsets.size();++i) {
        require(offsets[i]<offsets[i+1] && offsets[i+1]<=value.size,"MXF clip index offsets are out of order.");
        out.pictures.push_back({value.offset+offsets[i],offsets[i+1]-offsets[i]});
    }
}

struct Descriptors {
    const Set* picture{};
    std::map<uint32_t,const Set*> sound; // by linked track
};

const Set* linked_descriptor(const Graph& graph,const Set& root,uint32_t track,bool sole) {
    if (root.kind!=0x44)
        return sole || (root.fields.contains(0x3006) && integer(root.fields,0x3006,4)==track) ? &root : nullptr;
    const auto list=batch(field(root.fields,0x3f01),16,max_sets);
    const Set* found=nullptr;
    for (size_t i=0;i<list.size();++i) {
        const auto& item=graph.any(list.at(i));
        if (!item.fields.contains(0x3006) || integer(item.fields,0x3006,4)!=track) continue;
        require(!found,"Two MXF descriptors link to one track.");
        found=&item;
    }
    return found;
}

// Descriptor properties a fix must share with its master, keyed by UL so that
// dynamic local tags compare. Instance identity, duration, links and locators
// belong to each file.
constexpr UL sub_descriptors{0x06,0x0e,0x2b,0x34,0x01,0x01,0x01,0,0x06,0x01,0x01,0x04,0x06,0x10};
void append_contract(const Graph& graph,const Set& set,Bytes& contract,unsigned depth=0) {
    // What the MPEG-2 encoder happened to do with its groups. read_group_limits() keeps new groups inside it.
    constexpr UL mpeg2_groups{0x06,0x0e,0x2b,0x34,0x01,0x01,0x01,0,0x04,0x01,0x06,0x02,0x01};
    // Avid's private total of all picture bytes, unversioned like the other keys here.
    constexpr UL avid_image_size{0xa0,0x24,0,0x60,0x94,0xeb,0x75,0,0xce,0x2a,0xca,0x4f,0x51,0xab,0x11,0xd3};
    supported(depth<4,"MXF descriptors are nested too deeply.");
    std::map<UL,std::pair<uint16_t,View>> ordered;
    for (const auto& [tag,value]:set.fields) {
        const auto mapping=graph.primer.find(tag);
        require(mapping!=graph.primer.end(),"MXF descriptor property is missing from the primer.");
        if (tag==0x3c0a || tag==0x0102 || tag==0x3002 || tag==0x3006 || tag==0x2f01) continue;
        const auto ul=unversioned(mapping->second);
        if (prefix(ul,mpeg2_groups,13) && (ul[13]==2 || ul[13]==3 || (ul[13]>=6 && ul[13]<=9))) continue;
        if (ul!=avid_image_size) ordered.emplace(ul,std::pair{tag,value});
    }
    for (const auto& [ul,property]:ordered) {
        contract.insert(contract.end(),ul.begin(),ul.end());
        if (ul==sub_descriptors) {
            const auto references=batch(property.second,16,max_sets);
            Bytes children;
            append32(children,uint32_t(references.size()));
            for (size_t i=0;i<references.size();++i) {
                Bytes child;
                append_contract(graph,graph.any(references.at(i)),child,depth+1);
                append32(children,uint32_t(child.size()));
                children.insert(children.end(),child.begin(),child.end());
            }
            append32(contract,uint32_t(children.size()));
            contract.insert(contract.end(),children.begin(),children.end());
            continue;
        }
        append32(contract,uint32_t(property.second.size()));
        contract.insert(contract.end(),property.second.begin(),property.second.end());
    }
}

mpeg2::Limits read_group_limits(const Graph& graph,const Set& set) {
    constexpr UL property{0x06,0x0e,0x2b,0x34,0x01,0x01,0x01,0,0x04,0x01,0x06,0x02,0x01};
    // In registry order: one sequence, constant B-frames (3), closed groups (6), equal groups, longest group, most B-frames.
    std::array<uint64_t,16> values{};
    for (const auto& [tag,value]:set.fields) {
        const auto mapping=graph.primer.find(tag);
        require(mapping!=graph.primer.end(),"MXF descriptor property is missing from the primer.");
        const auto ul=unversioned(mapping->second);
        if (prefix(ul,property,13) && ul[13]<values.size() && value.size()<=2) values[ul[13]]=number(value,0,value.size());
    }
    return {values[6]!=0,values[2] || values[3] || values[7],uint32_t(values[8]),uint32_t(values[9])};
}

// ST 386 assigns parallel coding and frame-wrapped container labels to the six D-10 variants.
unsigned d10_coding(const UL& coding) {
    constexpr UL base{0x06,0x0e,0x2b,0x34,0x04,0x01,0x01,0,0x04,0x01,0x02,0x02,0x01,0x02,0x01};
    return prefix(unversioned(coding),base,15) && coding[15]>=1 && coding[15]<=6 ? coding[15] : 0;
}

bool d10_mapping(const UL& container,unsigned variant) {
    constexpr UL base{0x06,0x0e,0x2b,0x34,0x04,0x01,0x01,0,0x0d,0x01,0x03,0x01,0x02,0x01};
    return prefix(unversioned(container),base,14) && container[14]==variant && container[15]==1;
}

struct Codec { PictureCodec codec; uint32_t cid; std::string_view fourcc; bool is_444; };

constexpr UL mpeg_coding{0x06,0x0e,0x2b,0x34,0x04,0x01,0x01,0,0x04,0x01,0x02,0x02,0x01};

// ST 381-3 High 4:2:2 Intra. Both sized UHD modes and the Sony VBR sample use this generic label.
bool uhd_avc_intra(const UL& ul) {
    return prefix(ul,mpeg_coding,13) && ul[13]==0x32 && ul[14]==0x30 && ul[15]==1;
}

bool hd_avc_intra(const UL& ul) {
    return prefix(ul,mpeg_coding,13) && ul[13]==0x32 && (ul[14]==0x21 || ul[14]==0x31 || ul[14]==0x32);
}

bool avc_opaque_audio_candidate(const UL& ul) {
    return prefix(ul,mpeg_coding,13) && (ul[13]==0x31 || ul[13]==0x32) && !hd_avc_intra(ul);
}

Codec picture_coding(const UL& coding) {
    constexpr UL dnx{0x06,0x0e,0x2b,0x34,0x04,0x01,0x01,0,0x04,0x01,0x02,0x02,0x71};
    constexpr UL prores{0x06,0x0e,0x2b,0x34,0x04,0x01,0x01,0,0x04,0x01,0x02,0x02,0x03,0x06};
    const auto ul=unversioned(coding);
    constexpr UL avid_dnx{0x06,0x0e,0x2b,0x34,0x04,0x01,0x01,0,0x0e,0x04,0x02,0x01,0x02,0x04};
    if (prefix(ul,avid_dnx,14)) return {PictureCodec::DnxHD,0,{},false}; // the picture itself names the CID
    if (prefix(ul,dnx,13) && !ul[14] && !ul[15]) {
        const auto cid=1234u+ul[13];
        return {cid>=1270 ? PictureCodec::DnxHR : PictureCodec::DnxHD,cid,{},false};
    }
    constexpr UL avid_prores{0x06,0x0e,0x2b,0x34,0x04,0x01,0x01,0,0x0e,0x04,0x02,0x01,0x02,0x11};
    // Main and 4:2:2 profile at the high levels, as whole pictures or in groups. IMX has its own labels.
    if (d10_coding(coding)) return {PictureCodec::Mpeg2,0,{},false};
    if (prefix(ul,mpeg_coding,13) && ul[13]>=3 && ul[13]<=5 && (ul[14]==2 || ul[14]==3)) return {PictureCodec::Mpeg2,0,{},false};
    if (hd_avc_intra(ul) || uhd_avc_intra(ul)) return {PictureCodec::AvcIntra,0,{},false};
    constexpr UL jpeg2000{0x06,0x0e,0x2b,0x34,0x04,0x01,0x01,0,0x04,0x01,0x02,0x02,0x03,0x01};
    if (prefix(ul,jpeg2000,14)) {
        supported(ul[14]!=8,"High-throughput JPEG 2000 (HTJ2K) can't be repaired. An IMF package lists a checksum for each file.");
        // The other lists of a package hold a checksum of each file, so one new file would break the package.
        supported(ul[14]==1,"This JPEG 2000 is made for an IMF package, which lists a checksum for each file. Hot/Splice can't repair one.");
        supported(ul[15]<3 || ul[15]>0x10,"This JPEG 2000 is made for a cinema package (DCP), which lists a checksum for each file. Hot/Splice can't repair one.");
        return {PictureCodec::Jpeg2000,0,{},false};
    }
    supported(!avc_opaque_audio_candidate(ul),"H.264 in MXF needs to be AVC-Intra 50, 100, 200 or a supported UHD intra mode.");
    supported(!prefix(ul,mpeg_coding,13) || ul[13]>=0x20,"This MPEG-2 profile can't be repaired. Use a supported XDCAM or D-10/IMX export.");
    supported(!prefix(ul,avid_prores,14),"Avid's own form of ProRes MXF can't be repaired. Export ProRes in MXF OP1a.");
    constexpr std::string_view types[]{"apco","apcs","apcn","apch","ap4h","ap4x"};
    supported(prefix(ul,prores,14) && ul[14]>=1 && ul[14]<=std::size(types) && !ul[15],"The picture is not DNxHD, DNxHR, ProRes, XDCAM MPEG-2, D-10/IMX, AVC-Intra or JPEG 2000.");
    return {PictureCodec::ProRes,0,types[ul[14]-1],ul[14]>=5};
}

uint32_t optional_integer(const Fields& fields,uint16_t tag,size_t size,uint32_t fallback) {
    return fields.contains(tag) ? uint32_t(integer(fields,tag,size)) : fallback;
}

uint16_t picture_transfer_characteristic(const Graph& graph,const Fields& descriptor) {
    const auto property=unversioned(property_labels.at(0x3210)); // TransferCharacteristic
    constexpr UL rec709{0x06,0x0e,0x2b,0x34,0x04,0x01,0x01,0,0x04,0x01,0x01,0x01,0x01,0x02};
    constexpr UL pq{0x06,0x0e,0x2b,0x34,0x04,0x01,0x01,0,0x04,0x01,0x01,0x01,0x01,0x0a};
    constexpr UL hlg{0x06,0x0e,0x2b,0x34,0x04,0x01,0x01,0,0x04,0x01,0x01,0x01,0x01,0x0b};
    for (const auto& [tag,label_ul]:graph.primer) {
        if (unversioned(label_ul)!=property || !descriptor.contains(tag)) continue;
        const auto transfer=unversioned(label(field(descriptor,tag,16)));
        if (transfer==rec709) return 1;
        if (transfer==pq) return 16;
        if (transfer==hlg) return 18;
    }
    return 0;
}

// ST 381-3 AVCSubDescriptor properties use dynamic local tags. Match their registered ULs.
struct AvcDescriptor {
    std::map<unsigned,uint32_t> values;

    uint32_t get(unsigned property,uint32_t fallback=0) const {
        const auto it=values.find(property);
        return it==values.end() ? fallback : it->second;
    }
};

AvcDescriptor read_avc_descriptor(const Graph& graph,const Fields& picture) {
    constexpr UL avc_property{0x06,0x0e,0x2b,0x34,0x01,0x01,0x01,0,0x04,0x01,0x06,0x06,0x01};
    AvcDescriptor out;
    bool found=false;
    for (const auto& [tag,value]:picture) {
        const auto ul=unversioned(graph.primer.at(tag));
        if (ul!=sub_descriptors) continue;
        const auto references=batch(value,16,max_sets);
        for (size_t i=0;i<references.size();++i) {
            const auto& child=graph.any(references.at(i));
            if (child.kind!=0x6e) continue;
            require(!found,"The UHD AVC MXF declares more than one AVC subdescriptor.");
            found=true;
            for (const auto& [child_tag,bytes]:child.fields) {
                const auto key=unversioned(graph.primer.at(child_tag));
                if (!prefix(key,avc_property,13) || key[14] || key[15]) continue;
                const auto property=key[13];
                if (property<3 || property>0x11) continue;
                const auto size=property==8 || property==9 ? 2u : property==0x0b ? 4u : 1u;
                require(bytes.size()==size && out.values.emplace(property,uint32_t(number(bytes,0,size))).second,
                        "The UHD AVC subdescriptor has an invalid or duplicated field.");
            }
        }
    }
    require(found,"The UHD AVC MXF needs an AVC subdescriptor.");
    return out;
}

void check_uhd_avc_color(const Graph& graph,const Fields& picture,const h26x::Stream& stream,bool sony_sdr) {
    const auto& syntax=stream.syntax;
    std::map<UL,View> properties;
    for (const auto& [tag,value]:picture)
        require(properties.emplace(unversioned(graph.primer.at(tag)),value).second,
                "The UHD AVC descriptor repeats a picture property.");
    const auto color_property=[&](uint16_t tag) { return properties.find(unversioned(property_labels.at(tag))); };
    constexpr UL color_label{0x06,0x0e,0x2b,0x34,0x04,0x01,0x01,0,0x04,0x01,0x01,0x01};
    const auto has_color=[&](uint16_t tag,unsigned family,unsigned code) {
        const auto property=color_property(tag);
        if (property==properties.end()) return false;
        require(property->second.size()==16,"Invalid UHD AVC colour label size.");
        const auto ul=unversioned(label(property->second));
        return prefix(ul,color_label,12) && ul[12]==family && ul[13]==code && !ul[14] && !ul[15];
    };
    require(!syntax.full_range && integer(picture,0x3304,4)==64 && integer(picture,0x3305,4)==940 &&
            integer(picture,0x3306,4)==897,"The UHD AVC pictures and MXF descriptor need matching limited range.");
    if (sony_sdr && !syntax.video_signal) {
        // This Sony mode omits video-signal VUI, leaving the default limited range.
        // Only the descriptor specifies BT.709 transfer, and neither side specifies primaries or matrix.
        require(has_color(0x3210,1,2) && color_property(0x3219)==properties.end() && color_property(0x321a)==properties.end(),
                "The Sony XAVC-I colour description differs from the supported SDR mode.");
    } else {
        const auto transfer=syntax.transfer_characteristics;
        const bool bt709=syntax.color_primaries==1;
        require((bt709 || syntax.color_primaries==9) && has_color(0x3219,3,bt709 ? 3 : 4),
                "UHD AVC colour primaries differ between the pictures and MXF descriptor.");
        require(syntax.matrix_coefficients==(bt709 ? 1u : 9u) && has_color(0x321a,2,bt709 ? 2 : 6),
                "UHD AVC matrix coefficients differ between the pictures and MXF descriptor.");
        require((transfer==1 && (has_color(0x3210,1,2) || has_color(0x3210,1,4))) ||
                (!bt709 && ((transfer==14 && has_color(0x3210,1,9)) || (transfer==16 && has_color(0x3210,1,10)) ||
                            (transfer==18 && has_color(0x3210,1,11)))),
                "UHD AVC transfer characteristics differ between the pictures and MXF descriptor.");
    }
    constexpr UL mastering{0x06,0x0e,0x2b,0x34,0x01,0x01,0x01,0,0x04,0x20,0x04,0x01,0x01};
    std::array<View,4> mastering_fields{};
    constexpr std::array<size_t,4> mastering_sizes{12,4,4,4};
    for (const auto& [ul,value]:properties) {
        if (!prefix(ul,mastering,13)) continue;
        require(ul[13]>=1 && ul[13]<=4 && !ul[14] && !ul[15],"Unknown UHD AVC mastering display property.");
        const auto index=ul[13]-1;
        require(mastering_fields[index].empty() && value.size()==mastering_sizes[index],
                "Invalid or duplicated UHD AVC mastering display property.");
        mastering_fields[index]=value;
    }
    const bool hdr=syntax.transfer_characteristics==16 || syntax.transfer_characteristics==18;
    const bool has_mastering=std::ranges::any_of(mastering_fields,[](View value) { return !value.empty(); });
    bool first_mastering=false;
    for (size_t index=0;index<stream.display_settings.size();++index) {
        const View settings=stream.display_settings[index];
        bool seen_mastering=false,seen_light=false,seen_transfer=false;
        for (size_t at=0;at<settings.size();) {
            const auto type=number(settings,at,4);
            const auto size=size_t(number(settings,at+4,4));
            const auto payload=slice(settings,at+8,size);
            at+=8+size;
            if (type==137) {
                // MXF writes RGB and AVC writes GBR. Both use the same units for chromaticity and luminance.
                require(hdr && !seen_mastering && size==24 &&
                        mastering_fields[0].size()==12 && equal(mastering_fields[0].first(4),payload.subspan(8,4)) &&
                        equal(mastering_fields[0].subspan(4),payload.first(8)) &&
                        equal(mastering_fields[1],payload.subspan(12,4)) && equal(mastering_fields[2],payload.subspan(16,4)) &&
                        equal(mastering_fields[3],payload.subspan(20,4)) && number(payload,16,4)>number(payload,20,4),
                        "UHD AVC mastering display metadata differs between the pictures and MXF descriptor.");
                seen_mastering=true;
            } else if (type==144) {
                require(hdr && !seen_light && size==4 && number(payload,0,2)>=number(payload,2,2),
                        "Invalid UHD AVC content light levels.");
                seen_light=true;
            } else if (type==147) {
                require(!seen_transfer && size==1 && payload.front()==syntax.transfer_characteristics,
                        "An alternate UHD AVC transfer message disagrees with the picture transfer.");
                seen_transfer=true;
            } else supported(type!=148,"UHD AVC with ambient viewing metadata can't be repaired.");
        }
        if (index==stream.pictures.front().display_settings) first_mastering=seen_mastering;
    }
    require(!has_mastering || first_mastering,"The UHD AVC MXF mastering display metadata needs a matching first-picture message.");
}

std::string_view check_uhd_avc(const Graph& graph,const Set& descriptor,const Track& video,Rate edit_rate) {
    constexpr Rate rates[]{{24000,1001},{25,1},{30000,1001},{50,1},{60000,1001}};
    const auto& picture=descriptor.fields;
    const auto& stream=*video.coded;
    const auto& syntax=stream.syntax;
    supported(descriptor.kind==0x28 && integer(picture,0x320c,1)==0 &&
              integer(picture,0x3202,4)==video.height && integer(picture,0x3203,4)==video.width &&
              video.height==2160 && (video.width==3840 || video.width==4096) &&
              syntax.coded_width==video.width && syntax.coded_height==video.height && !syntax.fields && !syntax.buffer_model &&
              syntax.profile==122 && syntax.constraint_flags==0x10 && video.picture.depth==10 &&
              video.picture.chroma==PictureChroma::Yuv422,
              "UHD AVC needs progressive 2160-line High 4:2:2 Intra pictures at 10 bits.");
    const auto rate=std::ranges::find_if(rates,[&](Rate candidate) { return same_rate(candidate,edit_rate); });
    supported(rate!=std::end(rates),"Unsupported UHD AVC frame rate.");
    edit_rate=*rate;
    require(syntax.fixed_frame_rate && syntax.tick_units &&
            uint64_t(syntax.time_scale)*edit_rate[1]==2*uint64_t(syntax.tick_units)*edit_rate[0],
            "The UHD AVC picture timing disagrees with the MXF frame rate.");
    require(std::ranges::all_of(stream.pictures,[](const auto& frame) { return frame.settings; }),
            "Every UHD AVC picture needs its SPS and PPS before the slices.");
    supported(std::ranges::none_of(stream.pictures,[](const auto& frame) {
        return frame.carried&(h26x::BroadcastData|h26x::Unrecognized);
    }),"UHD AVC with unqualified data inside the pictures can't be repaired.");
    const auto avc=read_avc_descriptor(graph,picture);
    require(avc.get(0x0a)==syntax.profile && avc.get(0x0c,syntax.constraint_flags)==syntax.constraint_flags &&
            avc.get(4,1)==1 && avc.get(8,1)==1 && !avc.get(9),
            "The UHD AVC subdescriptor disagrees with the intra picture profile.");
    // ITU-T H.264 Annex A limits for progressive High 4:2:2 at levels 5.1 and 5.2.
    const auto blocks=uint64_t(video.width/16)*(video.height/16);
    const auto max_blocks_per_second=syntax.level==51 ? 983040u : 2073600u;
    require((syntax.level==51 || syntax.level==52) && avc.get(0x0d)==syntax.level &&
            blocks*edit_rate[0]<=uint64_t(max_blocks_per_second)*edit_rate[1],
            "The UHD AVC level disagrees with the pictures, MXF descriptor or frame rate.");
    const auto maximum_rate=avc.get(0x0b);
    const auto at_rate=[&](Span frame,uint32_t bits_per_second) {
        return frame.size*8*edit_rate[0]<=uint64_t(bits_per_second)*edit_rate[1];
    };
    constexpr uint32_t level_nal_bitrate=240000*4800;
    require(std::ranges::all_of(video.frames,[&](Span frame) {
        return at_rate(frame,level_nal_bitrate) && (!maximum_rate || at_rate(frame,maximum_rate));
    }),"The UHD AVC picture sizes exceed the declared bitrate or level.");

    // The coding UL is shared. Identify the sized modes from every essence element.
    const auto fixed_size=[&](uint64_t bytes) {
        return std::ranges::all_of(video.frames,[&](Span frame) { return frame.size==bytes; });
    };
    const bool class300=fixed_size(1260032);
    const bool class480=fixed_size(2009600);
    // The observed Sony 250 Mb/s mode declares 1,250,304 bytes per 25 Hz edit unit as its maximum.
    const bool sony_vbr=video.width==4096 && same_rate(edit_rate,{25,1}) && maximum_rate==250060800;
    supported(class300 || class480 || sony_vbr,"The UHD AVC picture sizes and descriptor do not identify a supported class.");
    check_uhd_avc_color(graph,picture,stream,sony_vbr && !class300 && !class480);
    return class300 ? "AVC-Intra 300" : class480 ? "AVC-Intra 480" : "AVC-Intra (XAVC-I 250 Mb/s)";
}

void read_picture_timeline(const Fields& descriptor,Rate edit_rate,Document& out) {
    if (descriptor.contains(0x3002))
        require(integer(descriptor,0x3002,8)==out.pictures.size(),"MXF descriptor container duration disagrees.");
    require(same_rate(rate(field(descriptor,0x3001,8)),edit_rate),"MXF descriptor sample rate disagrees with the picture track.");
    auto& video=out.video;
    video.kind=Video;
    video.scale=edit_rate[0];
    video.delta=edit_rate[1];
    video.samples=uint32_t(out.pictures.size());
    video.duration=video.display_duration=out.pictures.size()*uint64_t(video.delta);
    video.frames=std::move(out.pictures);
    out.pictures.clear();
}

void read_opaque_picture(const Scan& scan,const Regions& regions,const Set& descriptor,const UL& picture,
                         uint32_t sid,Rate edit_rate,Document& out) {
    const auto container=unversioned(label(field(descriptor.fields,0x3004,16)));
    constexpr UL avc_mapping{0x06,0x0e,0x2b,0x34,0x04,0x01,0x01,0,0x0d,0x01,0x03,0x01,0x02,0x10};
    supported(out.facts.pattern=="OP1a" && !out.clip_wrapped && prefix(container,avc_mapping,14) &&
              container[14]>=0x60 && container[14]<0x70 && container[15]==1 &&
              prefix(unversioned(picture),unversioned(essence_prefix),12) && picture[14]==5 &&
              (descriptor.kind==0x28 || descriptor.kind==0x29 || descriptor.kind==0x51),
              "Sound-only AVC repair requires frame-wrapped AVC in MXF OP1a.");
    require(std::ranges::any_of(scan.partitions.front().containers,[&](const UL& ul) { return unversioned(ul)==container; }),
            "The MXF partition does not declare the AVC picture mapping.");
    supported(std::ranges::all_of(scan.partitions,[](const Partition& p) { return p.pack.key[14]==4; }) &&
              std::ranges::all_of(regions.sections,[sid](const Section& section) { return section.sid==sid; }),
              "Sound-only AVC repair requires complete partitions and one essence stream.");
    require(std::ranges::all_of(out.pictures,[](Span frame) { return frame.size!=0; }),"An MXF picture element is empty.");
    out.opaque_picture=true;
    read_picture_timeline(descriptor.fields,edit_rate,out);
}

void read_picture(const File& file,const Callbacks& callbacks,hotsplice_phase phase,const Graph& graph,
                  const Set& descriptor,Rate edit_rate,Document& out) {
    supported(descriptor.kind==0x28 || descriptor.kind==0x29 || descriptor.kind==0x51,"Unsupported MXF picture descriptor.");
    const auto& d=descriptor.fields;
    auto& facts=out.facts;
    auto& video=out.video;
    facts.coding_ul=label(field(d,0x3201,16));
    facts.picture_transfer_characteristic=picture_transfer_characteristic(graph,d);
    const auto coding=picture_coding(facts.coding_ul);
    const bool uhd_avc=uhd_avc_intra(unversioned(facts.coding_ul));
    const auto container=label(field(d,0x3004,16));
    constexpr UL mapping{0x06,0x0e,0x2b,0x34,0x04,0x01,0x01,0,0x0d,0x01,0x03,0x01,0x02};
    const bool mpeg=coding.codec==PictureCodec::Mpeg2,avc=coding.codec==PictureCodec::AvcIntra,
        jpeg=coding.codec==PictureCodec::Jpeg2000,coded=mpeg || avc || jpeg,prores=coding.codec==PictureCodec::ProRes;
    supported(out.d10 ? d10_mapping(container,out.d10) : out.avid_labels ? !prores && !coded : prefix(unversioned(container),mapping,13) && (jpeg ?
              container[13]==0x0c && (container[14]==1 || container[14]==6) && !container[15] && !out.clip_wrapped : coded ?
              container[13]==(avc ? 0x10 : 4) && container[14]>=0x60 && container[14]<0x70 &&
              (!uhd_avc || container[14]==0x60) && container[15]==1 && !out.clip_wrapped :
              container[13]==(prores ? 0x1c : 0x11) && container[14]==(out.clip_wrapped ? 2 : 1)),"Unsupported MXF picture mapping or wrapping.");
    supported(mpeg || std::ranges::all_of(out.seeks,[](const auto& seek) { return !seek[0] && !seek[1]; }),reordered);
    read_picture_timeline(d,edit_rate,out);
    const auto layout=integer(d,0x320c,1);
    supported(layout==0 || layout==1 || layout==3 || layout==4,"Unsupported MXF picture frame layout.");
    if (out.d10) {
        const auto pal=out.d10%2!=0;
        const auto mbps=50-(out.d10-1)/2*10;
        const auto frame_bytes=uint64_t(mbps)*125000*(pal ? 1 : 1001)/(pal ? 25 : 30000);
        require(layout==1 && integer(d,0x3202,4)==(pal ? 304u : 256u) && integer(d,0x3203,4)==720 &&
                optional_integer(d,0x3212,1,1)==1 && same_rate(edit_rate,pal ? Rate{25,1} : Rate{30000,1001}),
                "D-10 picture descriptor has the wrong raster, field order or rate.");
        require(std::ranges::all_of(video.frames,[&](Span frame) { return frame.size==frame_bytes; }),
                "D-10 picture does not have the fixed size required by its bitrate and rate.");
    }
    if (mpeg) mpeg2::read_pictures(file,video,out.seeks,read_group_limits(graph,descriptor),callbacks,phase,out.d10);
    if (avc) {
        const auto type=unversioned(facts.coding_ul)[14];
        auto stream=h26x::read_avc_intra(file,video,uhd_avc ? "UHD AVC-Intra" :
                                        type==0x21 ? "AVC-Intra 50" : type==0x31 ? "AVC-Intra 100" : "AVC-Intra 200",callbacks,phase);
        video.coded=stream;
        if (uhd_avc) stream->syntax.name=check_uhd_avc(graph,descriptor,video,edit_rate);
        else require(video.width<=2048 && video.height<=1080 && video.picture.depth==10 &&
                     video.picture.chroma==(type==0x21 ? PictureChroma::Yuv420 : PictureChroma::Yuv422),
                     "The AVC-Intra class in the MXF disagrees with its pictures.");
        supported(video.picture.scan!=PictureScan::BottomFieldFirst && optional_integer(d,0x3212,1,1)==1,"The AVC-Intra pictures have the bottom field first.");
    }
    supported(!jpeg || !layout,"Interlaced JPEG 2000 can't be repaired.");
    if (jpeg) jpeg2000::read_pictures(file,video,callbacks,phase);
    if (avc || jpeg)
        for (size_t i=0;i<out.seeks.size() && i<video.frames.size();++i) {
            const auto flags=out.seeks[i][2];
            require((!uhd_avc || flags==0xc4) && !(flags&0x30) && !((flags^out.seeks.front()[2])&0x80) && (!(flags&0x40) || jpeg || video.coded->pictures[i].settings),
                    "The MXF index describes a picture wrongly.");
        }
    const auto head=file.read(video.frames.front().offset,size_t(std::min<uint64_t>(video.frames.front().size,0x40)));
    require(head.size()==0x40,"Truncated MXF picture.");
    const bool dnx=!prores && !coded;
    const bool mbaff=dnx && (head[6]&0x20);
    const bool paired=dnx && head[5]!=1;
    const bool fields=coded ? video.picture.scan!=PictureScan::Progressive : prores ? (head[20]>>2&3)!=0 : paired || mbaff;
    out.scan_label_differs=fields!=(layout==1 || layout==3);
    const auto width=coded ? video.width : prores ? number(head,16,2) : vc3::stored_width(uint32_t(number(head,0x28,4)),uint16_t(number(head,0x1a,2)));
    const auto height=coded ? video.height : prores ? number(head,18,2) :
        vc3::unit_rows(uint32_t(number(head,0x28,4)),uint16_t(number(head,0x18,2)))*(paired ? 2u : 1u);
    const bool thin=coded ? (width==1440 && height==1080) || (avc && width==960 && height==720) :
        coding.codec==PictureCodec::DnxHD && vc3::thin_raster(uint16_t(width),uint16_t(height));
    supported(!dnx || thin || vc3::supported_raster(coding.codec,uint16_t(width),uint16_t(height)),
              "Unsupported MXF DNx raster, "+std::to_string(width)+" x "+std::to_string(height)+".");
    // Some ProRes writers label interlaced pictures as full frames. Both labels are kept and must match the fix.
    require(!out.scan_label_differs || (prores && fields && layout==0),"MXF frame layout disagrees with the picture scan.");
    const auto scale=layout==1 ? 2u : 1u;
    const auto stored_width=integer(d,0x3203,4),stored_height=integer(d,0x3202,4)*scale;
    // bmx labels the sampled width of a thin raster with its display width. The label is kept and must match the fix.
    const auto sampled_width=optional_integer(d,0x3205,4,uint32_t(stored_width));
    const auto wide=thin ? width/3*4 : width;
    // bmx rounds the stored and sampled size of JPEG 2000 up to whole tiles.
    const auto tile=jpeg ? jpeg2000::tile_size(video) : jpeg2000::Tile{};
    const bool tiled=jpeg && stored_width==(width+tile.width-1)/tile.width*uint64_t(tile.width) &&
                     stored_height==(height+tile.height-1)/tile.height*uint64_t(tile.height);
    require((sampled_width==width || sampled_width==wide || (tiled && sampled_width==stored_width)) &&
            stored_width>=width && (stored_width<width+16 || (avc && stored_width==wide) || tiled) && stored_height>=height && (stored_height<height+32 || tiled),
            "MXF stored picture size disagrees with the coded picture.");
    const auto sampled=optional_integer(d,0x3204,4,uint32_t(height/scale))*scale;
    require(sampled>=height && sampled<=stored_height,"MXF sampled picture size disagrees with the coded picture.");
    require(optional_integer(d,0x3209,4,uint32_t(width))<=(thin ? wide : stored_width) &&
            optional_integer(d,0x3208,4,uint32_t(height/scale))*scale<=stored_height,"MXF display window exceeds the picture.");
    video.width=uint16_t(width);
    video.height=uint16_t(height);
    video.display_width=uint32_t(width)<<16;
    video.display_height=uint32_t(height)<<16;
    video.codec=mpeg ? "mpeg2" : avc ? "avci" : jpeg ? "jp2k" : prores ? std::string(coding.fourcc) : coding.codec==PictureCodec::DnxHR ? "AVdh" : "AVdn";
    video.picture.codec=coding.codec;
    if (coded) {
        video.field_type=static_cast<uint8_t>(video.picture.scan);
        if (descriptor.kind==0x29) video.picture.chroma=PictureChroma::Rgb444;
        else require(integer(d,0x3301,4)==video.picture.depth,"MXF component depth disagrees with the picture.");
    } else if (prores) {
        video.field_type=head[20]>>2&3;
        video.picture.chroma=coding.is_444 ? PictureChroma::Yuv444 : PictureChroma::Yuv422;
        prores::read_frames(file,video);
        constexpr Rate rates[]{{24000,1001},{24,1},{25,1},{30000,1001},{30,1},{48000,1001},{48,1},{50,1},
                               {60000,1001},{60,1},{100,1},{120000,1001},{120,1}};
        supported(std::ranges::any_of(rates,[&](Rate candidate) { return same_rate(candidate,edit_rate); }),
                  "Unsupported MXF ProRes frame rate.");
    } else {
        for (size_t i=0;i<video.frames.size();++i) {
            callbacks.check();
            const auto unit=vc3::read_sample(file,video.frames[i],coding.codec,video.width,video.height,paired);
            require((!coding.cid || unit.cid==coding.cid) && (!i || unit==video.picture),
                    "MXF DNx picture disagrees with its descriptor or the first picture.");
            video.picture=unit;
            callbacks.update(phase,i+1,video.frames.size());
        }
        supported(vc3::supported_rate(video.picture,video.scale,video.delta),"Unsupported MXF DNx frame rate.");
        video.field_type=static_cast<uint8_t>(video.picture.scan);
        supported(!mbaff || optional_integer(d,0x3212,1,1)==1,"Unsupported MXF field order.");
        const auto black=descriptor.kind==0x28 ? optional_integer(d,0x3304,4,16) : optional_integer(d,0x3407,4,16);
        video.dnx_range=black ? 1 : 2;
        if (descriptor.kind==0x28) {
            // Resolve labels 8-bit DNxHR as 12-bit, with 12-bit reference levels. Its label is kept.
            const bool relabeled=video.picture.depth==8 && video.picture.cid>=1272 && integer(d,0x3301,4)==12 &&
                                 integer(d,0x3304,4)==256 && integer(d,0x3305,4)==3760 && integer(d,0x3306,4)==3585;
            require(relabeled || integer(d,0x3301,4)==video.picture.depth,"MXF component depth disagrees with the DNx picture.");
            if (relabeled) video.dnx_container_depth=12;
        }
    }
    if (descriptor.kind!=0x29)
        require(integer(d,0x3302,4)==(video.picture.is_444() ? 1 : 2) &&
                optional_integer(d,0x3308,4,1)==(video.picture.chroma==PictureChroma::Yuv420 ? 2 : 1),
                "MXF chroma subsampling disagrees with the picture.");
    append_contract(graph,descriptor,video.description);
    constexpr std::string_view prores_names[]{"ProRes 422 Proxy","ProRes 422 LT","ProRes 422","ProRes 422 HQ","ProRes 4444","ProRes 4444 XQ"};
    facts.profile=coded ? video.coded->syntax.name : prores ? prores_names[facts.coding_ul[14]-1] : vc3::profile(video.picture);
    facts.width=video.width;
    facts.height=video.height;
    facts.depth=descriptor.kind!=0x29 ? uint32_t(integer(d,0x3301,4)) : video.picture.depth;
    facts.cid=video.picture.cid;
}

std::string pcm_format(const Set* descriptor,PcmFormat& pcm,bool atom=false,bool opaque_picture=false) {
    if (!descriptor || (descriptor->kind!=0x48 && descriptor->kind!=0x47)) return "The sound has no PCM descriptor.";
    const auto& d=descriptor->fields;
    constexpr UL uncompressed{0x06,0x0e,0x2b,0x34,0x04,0x01,0x01,0,0x04,0x02,0x02,0x01};
    if (d.contains(0x3d06)) {
        const auto coding=unversioned(label(field(d,0x3d06,16)));
        constexpr UL pcm_coding{0x06,0x0e,0x2b,0x34,0x04,0x01,0x01,0,0x04,0x02,0x02,0x01,0x01};
        const bool explicit_pcm=opaque_picture && coding==pcm_coding; // Sony declares this label on its AES3 PCM tracks.
        if (!explicit_pcm && !all_zero(coding) && (!prefix(coding,uncompressed,12) || (coding[12] && coding[12]!=0x7f)))
            return "The sound is not uncompressed little-endian PCM.";
    }
    constexpr UL mapping{0x06,0x0e,0x2b,0x34,0x04,0x01,0x01,0,0x0d,0x01,0x03,0x01,0x02,0x06};
    const auto container=unversioned(label(field(d,0x3004,16)));
    // Avid's older sound files name its own generic container here instead of the BWF mapping.
    constexpr UL avid_generic{0x06,0x0e,0x2b,0x34,0x01,0x01,0x01,0,0x4b,0x46,0x41,0x41,0x00,0x0d,0x4d,0x4f};
    if (!(atom && container==avid_generic) &&
        (!prefix(container,mapping,14) || container[14]<1 || container[14]>4)) return "The sound mapping is not BWF or AES3 PCM.";
    const auto sampling=rate(field(d,0x3d03,8));
    pcm.rate=sampling[1]==1 ? sampling[0] : 0;
    pcm.channels=unsigned(integer(d,0x3d07,4));
    pcm.bits=unsigned(integer(d,0x3d01,4));
    if (!pcm.rate || !pcm.channels || pcm.channels>32 || (pcm.bits!=16 && pcm.bits!=24 && pcm.bits!=32) ||
        integer(d,0x3d0a,2)!=pcm.frame_bytes()) return "The sound sample layout is outside 16, 24 or 32-bit packed PCM.";
    return {};
}

// ST 331 §7 and ST 382 Annex A. The eight physical slots are always stored, even when only four are valid.
void read_d10_sound(const File& file,const Callbacks& callbacks,const Scan& scan,const Document& out,
                    const Set* descriptor,size_t position,Rate edit_rate,Track& track,PcmFormat& pcm) {
    require(descriptor && descriptor->kind==0x42,"D-10 sound has no Generic Sound descriptor.");
    const auto& d=descriptor->fields;
    require(d10_mapping(label(field(d,0x3004,16)),out.d10) && same_rate(rate(field(d,0x3001,8)),edit_rate) &&
            same_rate(rate(field(d,0x3d03,8)),{48000,1}),"D-10 sound has the wrong mapping or sample rate.");
    pcm.rate=48000;
    pcm.channels=unsigned(integer(d,0x3d07,4));
    pcm.bits=unsigned(integer(d,0x3d01,4));
    supported((pcm.channels==4 || pcm.channels==8) && (pcm.bits==16 || pcm.bits==24),
              "D-10 sound needs four or eight PCM channels and 16 or 24 bits.");
    const uint8_t valid=uint8_t((1u<<pcm.channels)-1);
    if (d.contains(0x3d06)) {
        auto coding=unversioned(label(field(d,0x3d06,16)));
        constexpr UL linear{0x06,0x0e,0x2b,0x34,4,1,1,0,4,2,2,1,0,0,0,0};
        if (!all_zero(coding) && coding!=linear) {
            if (coding[12]==0x7f) coding[12]=0;
            if (coding!=linear) track.d10_uneditable=valid;
        }
    }
    track.d10_aes3=true;
    const bool pal=out.d10%2!=0;
    const unsigned counts[]{1920,1602,1601,1602,1601,1602};
    unsigned next_phase=0;
    bool zero_based=false;
    uint64_t samples=0;
    std::array<std::optional<uint64_t>,8> last_block{};
    for (const auto& package:out.packages) {
        callbacks.check();
        auto k=package.first;
        for (size_t seen=0;;++k)
            if (!fill(scan.klvs[k].key) && seen++==position) break;
        const auto bytes=scan.klvs[k].value;
        require(bytes.size>=4 && bytes.size<=4+1920*32,"Invalid D-10 AES3 element size.");
        const auto data=file.read(bytes.offset,size_t(bytes.size));
        const auto phase=unsigned(data[0]&7);
        const bool status=data[0]&0x80;
        const auto count=unsigned(data[1])+(unsigned(data[2])<<8);
        if (!samples) {
            next_phase=phase;
            // BBC bmx 1.6 numbers the same five-frame sequence from zero.
            zero_based=!pal && phase<5 && count==counts[phase+1];
            track.d10_status=status;
        }
        const auto sequence=phase+unsigned(zero_based);
        require(!(data[0]&0x78) && status==track.d10_status && data[3]==valid &&
                (pal ? phase==0 : sequence>=1 && sequence<=5 && phase==next_phase) &&
                count==counts[sequence] && bytes.size==4+count*32,
                "D-10 AES3 header, channel mask, or sample cadence disagrees with its essence.");
        next_phase=sequence%5+1-unsigned(zero_based);
        require(samples+count<=UINT32_MAX,"The D-10 sound is too long.");
        for (unsigned i=0;i<count;++i) {
            for (unsigned channel=0;channel<8;++channel) {
                const auto* word=data.data()+4+i*32+channel*4;
                require((word[0]&7)==channel,"D-10 AES3 channel number disagrees with its slot.");
                if (channel>=pcm.channels) continue;
                const uint32_t value=uint32_t(word[0]) | uint32_t(word[1])<<8 | uint32_t(word[2])<<16 | uint32_t(word[3])<<24;
                bool bad=pcm.bits==16 && (value&0xff0);
                if (status) {
                    // AES3 even parity covers the samples and V/U/C/P, excluding channel number and F.
                    bad|=(std::popcount(value>>4)%2)!=0 || (value&0x10000000);
                    auto& block=last_block[channel];
                    if (value&8) {
                        bad|=block ? samples+i-*block!=192 : samples+i>=192;
                        block=samples+i;
                    }
                    bad|=block && samples+i-*block>=192;
                    // The second C bit of each AES3 block marks non-audio.
                    bad|=block && samples+i==*block+1 && (value&0x40000000);
                }
                if (bad) track.d10_uneditable|=uint8_t(1u<<channel);
            }
        }
        track.chunks.push_back({{bytes.offset+4,bytes.size-4},uint32_t(samples),count});
        samples+=count;
    }
    if (track.d10_status)
        for (unsigned channel=0;channel<pcm.channels;++channel)
            if (!last_block[channel]) track.d10_uneditable|=uint8_t(1u<<channel);
}

void read_sounds(const File& file,const Callbacks& callbacks,const Scan& scan,const Graph& graph,const Set& root,const std::vector<TimelineTrack>& material,
                 const std::vector<TimelineTrack>& source,View source_umid,Rate edit_rate,Document& out) {
    const auto units=out.video.samples;
    std::set<uint32_t> presented;
    const auto add=[&](const TimelineTrack& file_track,const std::string& name) {
        Track track;
        track.kind=Opaque;
        track.handler_name=name;
        track.audio_handler=true;
        const auto element=std::ranges::find_if(out.elements,[&](const UL& key) {
            return sound_key(key) && number(key,12,4)==file_track.number;
        });
        require(element!=out.elements.end(),"MXF sound track has no essence element.");
        require(presented.insert(file_track.number).second,"Two MXF programme tracks use one sound element.");
        const auto position=size_t(element-out.elements.begin());
        const auto* descriptor=linked_descriptor(graph,root,file_track.id,false);
        PcmFormat pcm;
        std::string problem;
        if (out.d10) read_d10_sound(file,callbacks,scan,out,descriptor,position,edit_rate,track,pcm);
        else problem=pcm_format(descriptor,pcm,false,out.opaque_picture);
        if (problem.empty() && (!same_rate(file_track.edit_rate,edit_rate) || file_track.origin || file_track.duration!=units))
            problem="The sound timeline differs from the picture timeline.";
        uint64_t samples=0;
        if (out.d10) {
            const auto& last=track.chunks.back();
            samples=uint64_t(last.first)+last.count;
            require(problem.empty(),"The D-10 sound timeline differs from the picture timeline.");
        }
        for (size_t i=0;!out.d10 && i<out.packages.size();++i) {
            auto k=out.packages[i].first;
            for (size_t seen=0;;++k)
                if (!fill(scan.klvs[k].key) && seen++==position) break;
            const auto bytes=scan.klvs[k].value;
            uint64_t count=0;
            if (problem.empty()) {
                count=bytes.size/pcm.frame_bytes();
                // Whole samples per edit unit wander by at most one or two around the exact clock.
                const auto exact=audio_sample_boundary(i,edit_rate[1],edit_rate[0],pcm.rate);
                const auto drift=samples>exact ? samples-exact : exact-samples;
                if (bytes.size%pcm.frame_bytes() || drift>2) problem="The sound samples do not follow the picture clock.";
            }
            track.chunks.push_back({bytes,uint32_t(samples),uint32_t(count)});
            samples+=count;
        }
        if (samples>UINT32_MAX) problem="The sound is too long.";
        if (!out.d10 && problem.empty()) {
            const auto end=audio_sample_boundary(units,edit_rate[1],edit_rate[0],pcm.rate);
            if (samples>end+2 || (out.opaque_picture && end>samples+2))
                problem="The sound samples do not follow the picture clock.";
        }
        if (problem.empty()) {
            if (pcm.channels==1) pcm.labels={"C"};
            if (pcm.channels==2) pcm.labels={"L","R"};
            pcm.inferred_layout=!pcm.labels.empty();
            constexpr uint16_t peaks[]{0x3d29,0x3d2a,0x3d2b,0x3d2c,0x3d2d,0x3d2e,0x3d2f,0x3d30,0x3d31};
            track.kind=Audio;
            track.codec="pcm";
            track.pcm=pcm;
            track.scale=pcm.rate;
            track.delta=1;
            track.samples=uint32_t(samples);
            track.duration=samples;
            track.display_duration=samples;
            out.has_peak_envelope|=std::ranges::any_of(peaks,[&](uint16_t tag) { return descriptor->fields.contains(tag); });
        } else {
            for (auto& chunk:track.chunks) chunk.first=chunk.count=0;
            track.codec="sound";
        }
        out.sounds.push_back({std::move(track),file_track.number,std::move(problem)});
    };
    for (const auto& programme:material) {
        if (programme.data!=Data::Sound) continue;
        supported(programme.component && programme.component->kind==0x11,"A sound track joins several clips. Export it as one clip.");
        const auto& clip=programme.component->fields;
        supported(equal(field(clip,0x1101,32),source_umid),
                  "An MXF programme track refers to media outside this file.");
        supported(same_rate(programme.edit_rate,edit_rate) && !programme.origin && !integer(clip,0x1201,8),
                  "Unsupported MXF sound start or edit rate.");
        require(!out.opaque_picture || programme.duration==units,"MXF programme sound duration disagrees with its essence.");
        const auto id=integer(clip,0x1102,4);
        const auto file_track=std::ranges::find_if(source,[&](const TimelineTrack& t) { return t.id==id; });
        require(file_track!=source.end() && file_track->data==Data::Sound,"MXF sound reference does not resolve.");
        add(*file_track,programme.name);
    }
    for (const auto& file_track:source)
        if (file_track.data==Data::Sound && file_track.number && !presented.contains(file_track.number))
            supported(false,"An MXF sound track is absent from the programme.");
    for (const auto& key:out.elements)
        if (sound_key(key)) require(presented.contains(uint32_t(number(key,12,4))),"MXF sound element has no programme track.");
}

// Timecode may place or label a picture only while all of this holds. Anything else leaves the file
// usable by frame number, with a reason in Inventory::timecode_problem, which every use of timecode must respect.
//
// 1. The programme, or for one without a clock the tape it was cut from, has exactly one timecode
//    track: unbroken, at the picture's rate, with a frame base, drop-frame flag and start that are
//    valid for that rate. Its length limits the frames it can name (clock_covers in engine.cpp).
// 2. A content package has no system items, or it opens with one CP system metadata pack (ST 385)
//    and may follow that with one package metadata set. Nothing else in it can hide a clock.
// 3. Every pack and set has the one length its layout allows. A stamp is there exactly when the
//    pack's bit for it is set, in every package or in none. No error correction or control item is
//    advertised, and the set holds the number of items its key counts. The pack's other bits
//    (label, picture, sound, data) describe no clock and aren't checked.
// 4. Every pack states the programme's rate. Zero, no rate stated, is enough where nothing depends
//    on it: without a stamp, or up to 30 fps, where the digits alone name a frame. Above that the
//    rate decides which bit marks the second frame of a pair.
// 5. Every stamp is an ST 12-1 timecode at a rate where that names one frame, and it names the
//    frame the programme gives that picture. Above 30 fps Resolve writes a plain count instead, with
//    the tens digit cut to two bits, and stamps in that form are used too. In both forms the hour
//    may count on past 23 where the programme crosses midnight, as Resolve writes it.
// 6. No other clock, in either form, could have written the same stamps. Two frames in a row always
//    settle the standard form, because one of them has the mark for the second frame of a pair.
//
// Other timecode, such as in ancillary data or the file package's own track, isn't compared.
constexpr auto clock_ambiguous="The MXF timecode is ambiguous. Use a zero-based frame.";
constexpr auto clock_disagrees="The MXF holds two timecodes and they disagree. Use a zero-based frame.";
constexpr auto clock_unreadable="Hot/Splice can't read part of the MXF that may hold a second timecode. Use a zero-based frame.";
constexpr auto clock_unchecked="Hot/Splice can't check the MXF timecode at this frame rate. Use a zero-based frame.";

// Point 1. The offset is where the file starts on a source tape's clock. Returns why the clock is
// unusable. A package without a timecode track leaves out.clock empty.
const char* read_clock(const std::vector<TimelineTrack>& tracks,Rate edit_rate,uint64_t frames,uint64_t offset,Document& out) {
    const TimelineTrack* clock=nullptr;
    for (const auto& track:tracks) {
        if (track.data!=Data::Timecode) continue;
        if (clock || !track.component || track.component->kind!=0x14 ||
            !same_rate(track.edit_rate,edit_rate) || track.origin) return clock_ambiguous;
        clock=&track;
    }
    if (!clock) return nullptr;
    const auto& fields=clock->component->fields;
    const auto first=integer(fields,0x1501,8),base=integer(fields,0x1502,2),drop=integer(fields,0x1503,1);
    const auto nominal=(uint64_t(edit_rate[0])+edit_rate[1]/2)/edit_rate[1];
    if (!base || base>120 || base!=nominal || drop>1 ||
        (drop && (base%30 || !same_rate(edit_rate,{uint32_t(base)*1000,1001})))) return clock_ambiguous;
    const auto day=base*86400-(drop ? base/15*1296 : 0);
    if (first>=day || offset>=day-first) return clock_ambiguous;
    auto& track=out.clock;
    track.kind=Timecode;
    track.scale=edit_rate[0];
    track.delta=track.timecode_delta=edit_rate[1];
    track.nominal_fps=uint8_t(base);
    track.drop_frame=drop!=0;
    // Missing and negative lengths cannot establish coverage. A tape reference
    // starts inside the tape's timecode component and only its remainder applies.
    const auto coverage=clock->duration<=INT64_MAX && offset<clock->duration
        ? std::min(frames,clock->duration-offset) : 0;
    track.samples=uint32_t(coverage);
    track.duration=track.display_duration=coverage*edit_rate[1];
    track.codec="tmcd";
    const auto start=first+offset;
    out.timecode=uint32_t(start);
    out.timecode_frames=std::min(coverage,day-start);
    return nullptr;
}

uint64_t frames_in_day(const Track& clock) {
    const uint32_t base=clock.nominal_fps;
    return base*86400ull-(clock.drop_frame ? base/15*1296 : 0);
}

// The number a frame has when the labels that drop-frame skips are counted too.
uint64_t label_number(const Track& clock,uint64_t frame) {
    const uint32_t base=clock.nominal_fps;
    const uint32_t skipped=clock.drop_frame ? base/15 : 0;
    frame%=frames_in_day(clock);
    if (skipped) {
        const auto block=base*600-9*skipped;
        const auto remainder=frame%block;
        frame+=9*skipped*(frame/block);
        if (remainder>=skipped) frame+=skipped*((remainder-skipped)/(base*60-skipped));
    }
    return frame;
}

enum class StampForm { Pairs, Count }; // ST 12-1, or the plain count Resolve writes above 30 fps

// Whether four stamp bytes name a frame of the clock. Only the BCD digits, the drop-frame flag
// and, above 30 fps, the mark for the second frame of a pair do. The rest are colour frame and
// binary group flags.
bool names_frame(uint32_t stamp,const Track& clock,uint64_t frame,StampForm form) {
    const uint32_t base=clock.nominal_fps;
    const auto number=label_number(clock,frame);
    const auto seconds=number/base;
    const int hour=int(seconds/3600),minute=int(seconds/60%60),second=int(seconds%60),shown=int(number%base);
    const auto bcd=[](int value) { return uint32_t(value/10*16+value%10); };
    const auto expected=form==StampForm::Pairs
        ? av_timecode_get_smpte({int(clock.scale),int(clock.delta)},clock.drop_frame,hour,minute,second,shown)
        : (bcd(shown)&0x3f)<<24 | uint32_t(clock.drop_frame)<<30 | bcd(second)<<16 | bcd(minute)<<8 | bcd(hour);
    const uint32_t field_mark=base<=30 ? 0 : base==50 ? 0x00000080 : 0x00800000;
    const auto matches=[&](uint32_t value) { return !((stamp^value)&(0x3f7f7f3f | 0x40000000 | field_mark)); };
    return matches(expected) || (frame>=frames_in_day(clock) && matches((expected&~0x3fu) | bcd(hour+24)));
}

// The code a system pack states its package rate with (ST 326), or zero for a rate that has none.
uint8_t package_rate(Rate rate) {
    constexpr std::array<uint32_t,12> rates{24,25,30,48,50,60,72,75,90,96,100,120};
    for (size_t i=0;i<rates.size();++i) {
        const auto code=uint8_t(2*(i+1));
        if (same_rate(rate,{rates[i],1})) return code;
        if (same_rate(rate,{rates[i]*1000,1001})) return code+1;
    }
    return 0;
}

constexpr UL system_pack{0x06,0x0e,0x2b,0x34,0x02,0x05,0x01,0,0x0d,0x01,0x03,0x01,0x04,0x01,0x01,0};
constexpr size_t system_pack_bytes=57,umid_item_bytes=35;

// Points 2 to 6. The two require calls are damage to the package itself and refuse the file.
const char* check_system_items(const File& file,const Callbacks& callbacks,const Scan& scan,View source_umid,const Document& out) {
    const auto count=std::ranges::count_if(out.elements,system_item);
    if (!count) return nullptr;
    if (!system_item(out.elements.front())) return clock_unreadable;
    const auto& clock=out.clock;
    const uint32_t base=clock.nominal_fps;
    const bool one_frame=base<=30 || base==48 || base==50 || base==60;
    // Only these two are understood. The bytes of any other item mean nothing here.
    const bool has_pack=unversioned(out.elements[0])==system_pack;
    const bool has_set=out.elements.size()>1 && prefix(unversioned(out.elements[1]),package_set,15);
    // Each package is one frame here: a clip-wrapped picture with any other item was refused earlier.
    bool readable=has_pack && count==1+has_set;
    bool rate_known=true;
    // The clocks that could have written the stamps, by the frame each gives the first picture. The first
    // two are the programme's own. A plain count leaves out 40 frames of its tens digit, and the digits
    // of a single one may also be a standard stamp's, which are half its frame number.
    const uint64_t start=out.timecode,day=base ? frames_in_day(clock) : 0;
    const auto shown=base ? label_number(clock,start)%base : 0;
    struct Reading { uint64_t first; StampForm form; bool fits=true; } readings[]{
        {start,StampForm::Pairs},{start,StampForm::Count},{start+40,StampForm::Count},{start<40 ? start+day-40 : start-40,StampForm::Count},
        {start+2*(shown%40)-shown,StampForm::Pairs},{start-shown+shown/2,StampForm::Count},{start-shown+shown/2+40,StampForm::Count}};
    const auto programme_rate=package_rate({clock.scale,clock.delta});
    // The creation and user date and time stamps, each advertised by a bit in the first byte.
    struct Stamp { size_t at; uint8_t bit; uint64_t seen{}; } stamps[]{{23,0x20},{40,0x10}};
    uint32_t first_count=0;
    for (size_t i=0;i<out.packages.size();++i) {
        callbacks.check();
        auto k=out.packages[i].first;
        const auto& system=scan.klvs[k];
        if (has_pack && system.value.size==system_pack_bytes) {
            const auto item=file.read(system.value.offset,system_pack_bytes);
            const auto continuity=uint32_t(number(item,5,2));
            if (!i) first_count=continuity;
            require(continuity==((first_count+i)&0xffff),"MXF system item continuity count disagrees.");
            const bool stamped=item[0]&(stamps[0].bit|stamps[1].bit);
            if (item[1] ? item[1]!=programme_rate : stamped && base>30) rate_known=false;
            // Error correction and control items are advertised here and never read.
            if (item[0]&0x81) readable=false;
            for (auto& stamp:stamps) {
                const auto value=slice(item,stamp.at,17);
                const bool advertised=item[0]&stamp.bit;
                if (advertised!=!all_zero(value) || (advertised && value[0]!=0x81)) readable=false;
                else if (advertised) {
                    ++stamp.seen;
                    if (base && one_frame) for (auto& reading:readings)
                        reading.fits&=names_frame(uint32_t(number(value,1,4)),clock,reading.first+i,reading.form);
                }
            }
        } else readable=false;
        if (has_set) {
            while (fill(scan.klvs[++k].key)) {}
            const auto& package=scan.klvs[k];
            const auto items=package.key[15];
            if (package.value.size==umid_item_bytes) {
                const auto item=file.read(package.value.offset,umid_item_bytes);
                const bool umid=item[0]==0x83 && number(item,1,2)==32;
                if (umid) require(equal(slice(item,3,32),source_umid),"MXF system item source package UMID mismatch.");
                readable&=umid && items==1;
            } else readable&=!package.value.size && !items;
        }
    }
    if (!rate_known) return clock_ambiguous;
    if (!readings[0].fits && !readings[1].fits) return clock_disagrees;
    for (const auto& stamp:stamps) readable&=!stamp.seen || stamp.seen==out.packages.size();
    if (!readable) return clock_unreadable;
    if (!base || (!stamps[0].seen && !stamps[1].seen)) return nullptr;
    if (!one_frame) return clock_unchecked;
    return std::ranges::any_of(readings,[&](const Reading& other) { return other.fits && other.first!=start; }) ? clock_ambiguous : nullptr;
}

bool stream_is_aligned(const Scan& scan,const Regions& regions,uint32_t sid,bool& has_fill) {
    bool aligned=true;
    for (const auto& section:regions.sections) {
        if (section.sid!=sid) continue;
        const auto& partition=scan.partitions[section.partition];
        for (auto k=section.first;k<=section.last;++k) {
            const auto& klv=scan.klvs[k];
            if (fill(klv.key)) { has_fill=true; continue; }
            const auto& before=scan.klvs[k-1];
            if (fill(before.key) || picture_key(before.key))
                aligned&=(klv.start-partition.pack.start)%partition.kag==0;
        }
    }
    return aligned;
}

void add_retained_tracks(const Scan& scan,const Regions& regions,uint32_t sid,Document& out) {
    const auto retained=[&](std::string codec) {
        Track track;
        track.kind=Opaque;
        track.codec=std::move(codec);
        out.retained.push_back(std::move(track));
    };
    for (const auto& key:out.elements)
        if (data_key(key)) retained(key[14]==1 ? "vbi" : key[14]==2 ? "anc" : "data");
    std::set<uint32_t> streams;
    for (const auto& section:regions.sections)
        if (section.sid!=sid && streams.insert(section.sid).second) retained("stream");
    (void)scan;
}

// Equal lengths on two clocks, to within two units of the first one.
bool follows_picture(uint64_t units,Rate rate,uint64_t frames,Rate edit_rate) {
    const auto scale=double(rate[0])*edit_rate[1]/(double(rate[1])*edit_rate[0]);
    return std::abs(double(units)-double(frames)*scale)<=2;
}

struct ProgrammePackages {
    const Fields *material{},*source{},*preface{};
    View source_umid;
    uint32_t index_sid{};
    std::map<Bytes,const Fields*> all;
};

// The programme package and the file package that owns one essence stream.
ProgrammePackages read_programme(const Graph& graph,const Scan& scan,uint32_t sid) {
    const Fields *preface=nullptr,*material=nullptr;
    for (const auto& [uid,set]:graph.sets) {
        (void)uid;
        if (set.kind!=0x2f) continue;
        require(!preface,"The MXF has more than one preface.");
        preface=&set.fields;
    }
    require(preface,"Missing MXF preface.");
    require(equal(field(*preface,0x3b09,16),scan.partitions.front().pattern),"MXF preface operational pattern mismatch.");
    if (preface->contains(0x3b0b)) {
        constexpr UL encryption{0x06,0x0e,0x2b,0x34,0x04,0x01,0x01,0,0x0d,0x01,0x04,0x01,0x02};
        const auto schemes=batch(field(*preface,0x3b0b),16,max_elements);
        for (size_t i=0;i<schemes.size();++i)
            supported(!prefix(unversioned(label(schemes.at(i))),encryption,13),"The MXF is encrypted.");
    }
    const auto& content=graph.resolve(field(*preface,0x3b03,16),0x18);
    const auto packages=batch(field(content,0x1901),16,max_sets);
    const auto data=batch(field(content,0x1902),16,max_sets);
    const Fields* stream=nullptr;
    for (size_t i=0;i<data.size();++i) {
        const auto& entry=graph.resolve(data.at(i),0x23);
        if (integer(entry,0x3f07,4)!=sid) continue;
        require(!stream,"Two MXF packages claim the essence stream.");
        stream=&entry;
    }
    require(stream,"No MXF package claims the essence stream.");
    const auto source_umid=field(*stream,0x2701,32);
    const auto index_sid=uint32_t(integer(*stream,0x3f06,4));
    const Fields* source=nullptr;
    std::map<Bytes,const Fields*> umids;
    for (size_t i=0;i<packages.size();++i) {
        const auto& package=graph.any(packages.at(i));
        require(package.kind==0x36 || package.kind==0x37,"Mis-typed MXF package reference.");
        const auto umid=field(package.fields,0x4401,32);
        require(!all_zero(umid) && umids.emplace(Bytes(umid.begin(),umid.end()),&package.fields).second,"Invalid or duplicate MXF package UMID.");
        if (package.kind==0x36) {
            supported(!material,"The MXF has more than one programme package.");
            material=&package.fields;
        } else if (equal(umid,source_umid)) source=&package.fields;
    }
    require(material && source,"The MXF lacks its programme or file package.");
    return {material,source,preface,source_umid,index_sid,std::move(umids)};
}

constexpr UL dpp_framework_key{0x06,0x0e,0x2b,0x34,0x02,0x53,0x01,0,0x0d,0x0c,0x01,0x01,0x01,0x01};
constexpr UL pse_property{0x06,0x0e,0x2b,0x34,0x01,0x01,0x01,0,0x0d,0x0c,0x01,0x01,0x01,0x01,0x0d};

// AS-11 labels and frameworks are advisory. Read only metadata linked to
// the material package, using primer ULs for dynamically assigned tags.
Broadcast read_broadcast(const Graph& graph,const Fields& material,const Fields& preface,Rate picture_rate) {
    constexpr UL spec_property{0x06,0x0e,0x2b,0x34,0x01,0x01,0x01,0,0x0d,0x01,0x08,0x01,0x01,0x01};
    constexpr UL spec_label{0x06,0x0e,0x2b,0x34,0x04,0x01,0x01,0,0x0d,0x01,0x08,0x01};
    constexpr UL core{0x06,0x0e,0x2b,0x34,0x02,0x53,0x01,0,0x0d,0x01,0x07,0x01,0x0b,0x01,0x01};
    constexpr UL segmentation{0x06,0x0e,0x2b,0x34,0x02,0x53,0x01,0,0x0d,0x01,0x07,0x01,0x0b,0x02,0x01};
    constexpr UL shim_name{0x06,0x0e,0x2b,0x34,0x01,0x01,0x01,0,0x0d,0x01,0x07,0x01,0x0b,0x01,0x01,0x04};
    constexpr UL part_property{0x06,0x0e,0x2b,0x34,0x01,0x01,0x01,0,0x0d,0x01,0x07,0x01,0x0b,0x02,0x01,0x01};
    constexpr UL total_property{0x06,0x0e,0x2b,0x34,0x01,0x01,0x01,0,0x0d,0x01,0x07,0x01,0x0b,0x02,0x01,0x02};
    constexpr UL loudness_property{0x06,0x0e,0x2b,0x34,0x01,0x01,0x01,0,0x0d,0x0c,0x01,0x01,0x01,0x01,0x13};
    std::map<UL,uint16_t> tags;
    for (const auto& [tag,ul]:graph.primer) tags.emplace(unversioned(ul),tag);
    const auto get=[](const Fields& fields,uint16_t tag) -> View {
        const auto found=fields.find(tag);
        return found==fields.end() ? View{} : found->second;
    };
    const auto property=[&](const Fields& fields,const UL& ul) -> View {
        const auto found=tags.find(ul);
        return found==tags.end() ? View{} : get(fields,found->second);
    };
    const auto resolve=[&](View uid) -> const Set* {
        if (uid.size()!=16) return nullptr;
        const auto found=graph.sets.find(label(uid));
        return found==graph.sets.end() ? nullptr : &found->second;
    };
    const auto refs=[](View bytes) -> View {
        return bytes.size()>=8 && number(bytes,4,4)==16 && number(bytes,0,4)<=max_sets &&
               bytes.size()==8+16*number(bytes,0,4) ? bytes.subspan(8) : View{};
    };
    constexpr UL descriptive{0x06,0x0e,0x2b,0x34,0x04,0x01,0x01,0,0x01,0x03,0x02,0x01,0x10};
    Broadcast result;
    const auto specs=refs(property(preface,spec_property));
    for (size_t at=0;at<specs.size();at+=16) {
        const auto id=label(specs,at);
        result.specification_ids.push_back(id);
        auto family=unversioned(id);
        if (!prefix(family,spec_label,12)) continue;
        std::string_view name;
        if (family[12]==5 && family[13]==2) name="AS-11 X1";
        if (family[12]==5 && family[13]==3) name="AS-11 X2";
        if (family[12]==5 && family[13]==14) name="AS-11 X6";
        if (family[12]==5 && family[13]==8) name="AS-11 X7";
        if (family[12]==3 && family[13]==10) name="AS-11 X8";
        if (name.empty() || family[14] || family[15]) continue;
        if (!result.label.empty() && result.label!=name) result.label="AS-11 (multiple specification labels)";
        else result.label=name;
    }
    const auto tracks=refs(get(material,0x4403));
    size_t examined=0;
    for (size_t at=0;at<tracks.size() && examined<max_sets;at+=16) {
        const auto* track=resolve(tracks.subspan(at,16));
        if (!track || (track->kind!=0x3a && track->kind!=0x3b && track->kind!=0x39)) continue;
        const auto* sequence=resolve(get(track->fields,0x4803));
        if (!sequence) continue;
        const auto definition=get(sequence->fields,0x0201);
        if (definition.size()!=16 || unversioned(label(definition))!=descriptive) continue;
        const auto components=sequence->kind==0x0f ? refs(get(sequence->fields,0x1001)) : get(track->fields,0x4803);
        uint64_t position=0;
        bool positioned=track->kind==0x3b;
        if (positioned) {
            const auto origin=get(track->fields,0x4b02),edit_rate=get(track->fields,0x4b01);
            positioned=origin.size()==8 && !number(origin,0,8) && edit_rate.size()==8 &&
                       number(edit_rate,0,4)*picture_rate[1]==number(edit_rate,4,4)*picture_rate[0] &&
                       number(edit_rate,4,4)!=0;
        }
        for (size_t component=0;component<components.size() && examined<max_sets;component+=16,++examined) {
            const auto* segment=resolve(components.subspan(component,16));
            if (!segment) { positioned=false; continue; }
            const auto duration=get(segment->fields,0x0202);
            const auto length=duration.size()==8 ? number(duration,0,8) : UINT64_MAX;
            positioned=positioned && length<=INT64_MAX-position;
            const auto* framework=segment->kind==0x41 ? resolve(get(segment->fields,0x6101)) : nullptr;
            if (framework && framework->key==core) {
                result.core=true;
                const auto shim=property(framework->fields,shim_name);
                if (shim.size()<=512) result.shim=utf16_text(shim);
            }
            if (framework && framework->key==dpp_framework_key) {
                result.dpp=true;
                const auto pse=property(framework->fields,pse_property), loudness=property(framework->fields,loudness_property);
                if (pse.size()==1) result.pse=pse.front();
                if (loudness.size()==1) result.loudness=loudness.front();
            }
            if (framework && framework->key==segmentation && positioned && length) {
                const auto part=property(framework->fields,part_property),total=property(framework->fields,total_property);
                if (part.size()==2 && total.size()==2) {
                    const auto part_number=uint16_t(number(part,0,2)), part_count=uint16_t(number(total,0,2));
                    if (part_number && part_number<=part_count)
                        result.parts.push_back({position,position+length,part_number,part_count});
                }
            }
            if (positioned) position+=length;
        }
    }
    if (result.label.empty() && result.core && result.dpp &&
        (result.shim=="UK DPP HD" || result.shim.starts_with("UK DPP HD Rev.")))
        result.label="AS-11 UK DPP HD";
    if (result.label.empty() && result.core && result.dpp &&
        (result.shim=="UK DPP SD" || result.shim.starts_with("UK DPP SD Rev.")))
        result.label="AS-11 UK DPP SD";
    if (result.label.empty() && (result.core || result.dpp || !result.parts.empty()))
        result.label="AS-11";
    return result;
}

void validate(const File& file,const Callbacks& callbacks,hotsplice_phase phase,Scan& scan,Document& out,bool audio_master) {
    validate_partitions(file,scan);
    const auto regions=partition_regions(scan);
    const auto graph=read_metadata(file,scan,regions);
    auto& facts=out.facts;
    facts.unrecognized_metadata_sets=graph.unrecognized;
    const auto sid=find_picture_stream(scan,regions);

    const auto packages=read_programme(graph,scan,sid);
    const auto *material=packages.material,*source=packages.source;
    const auto source_umid=packages.source_umid;
    const auto index_sid=packages.index_sid;
    const auto& umids=packages.all;

    read_packages(scan,regions,sid,out);
    const auto picture_position=size_t(std::ranges::find_if(out.elements,picture_key)-out.elements.begin());
    const auto track_number=uint32_t(number(out.elements[picture_position],12,4));
    const auto programme=timeline(graph,*material),stored=timeline(graph,*source);
    const TimelineTrack *picture=nullptr,*file_picture=nullptr;
    for (const auto& track:stored) {
        if (track.data!=Data::Picture) continue;
        supported(!file_picture,"The MXF file package has more than one picture track.");
        file_picture=&track;
    }
    for (const auto& track:programme) {
        if (track.data!=Data::Picture) continue;
        supported(!picture,"The MXF programme has more than one picture track.");
        picture=&track;
    }
    require(picture && file_picture && file_picture->number==track_number,"MXF picture track does not resolve to its essence.");
    supported(picture->component && picture->component->kind==0x11 && file_picture->component,
              "The programme joins several clips or is empty. Export it as one clip.");
    const auto edit_rate=file_picture->edit_rate;
    supported(same_rate(picture->edit_rate,edit_rate) && !picture->origin && !file_picture->origin,
              "Unsupported MXF edit rate or nonzero track origin.");
    const auto& clip=picture->component->fields;
    require(equal(field(clip,0x1101,32),source_umid) && integer(clip,0x1102,4)==file_picture->id,
            "MXF material picture reference does not resolve to the file source track.");
    supported(integer(clip,0x1201,8)==0,"The programme starts partway into its source clip.");

    const auto segments=read_index(file,callbacks,scan,sid,index_sid,edit_rate);
    const auto& root=graph.any(field(*source,0x4701,16));
    const auto* descriptor=linked_descriptor(graph,root,file_picture->id,root.kind!=0x44 && out.elements.size()<=3);
    require(descriptor,"The MXF picture has no linked descriptor.");
    constexpr UL avid_container{0x06,0x0e,0x2b,0x34,0x04,0x01,0x01,0,0x0e,0x04,0x03,0x01,0x02,0x06};
    const auto& declared=scan.partitions.front().containers;
    out.avid_labels=facts.pattern=="OP-Atom" && declared.size()==1 && prefix(unversioned(declared.front()),avid_container,14);
    out.d10=d10_coding(label(field(descriptor->fields,0x3201,16)));
    const bool d10_picture=d10_element(out.elements[picture_position],d10_picture_number);
    require((out.d10!=0)==d10_picture,"D-10 picture coding and element key disagree.");
    require(out.d10 || std::ranges::none_of(out.elements,[](const UL& key) { return d10_element(key,d10_sound_number); }),
            "D-10 sound requires a D-10 picture.");
    if (out.d10) {
        const auto container=label(field(descriptor->fields,0x3004,16));
        require(facts.pattern=="OP1a" && segments.front().step && declared.size()==1 &&
                d10_mapping(declared.front(),out.d10) && d10_mapping(container,out.d10),
                "D-10 requires its frame-wrapped OP1a mapping and a constant edit-unit index.");
        require(std::ranges::all_of(out.elements,[](const UL& key) {
            return d10_element(key,d10_picture_number) || d10_element(key,d10_sound_number) || system_item(key);
        }),"D-10 stream contains an unsupported element.");
    }
    out.clip_wrapped=!out.d10 && (out.avid_labels || label(field(descriptor->fields,0x3004,16))[14]==2);
    supported(out.clip_wrapped || out.packages.size()>1 || !segments.front().step || segments.front().step==out.stream_bytes,
              "The MXF labels its clip-wrapped picture as frame-wrapped.");
    if (out.clip_wrapped) split_clip(file,scan,segments,picture->duration,out);
    else {
        check_frame_index(callbacks,scan,segments,out);
        out.pictures.reserve(out.packages.size());
        for (const auto& package:out.packages) {
            auto k=package.first;
            for (size_t seen=0;;++k)
                if (!fill(scan.klvs[k].key) && seen++==picture_position) break;
            out.pictures.push_back(scan.klvs[k].value);
        }
    }
    const auto frames=uint64_t(out.pictures.size());
    supported(frames<=UINT32_MAX,"The MXF has too many pictures.");
    supported(out.clip_wrapped || picture->duration>=frames || file_picture->duration!=picture->duration,"This MXF stores pictures before or after the part it shows. Export that part as one complete clip.");
    require(picture->duration==frames && file_picture->duration==frames,"MXF picture duration disagrees with its essence.");
    const bool atom=facts.pattern=="OP-Atom";
    supported(atom==out.clip_wrapped,"OP1a needs frame-wrapped pictures and OP-Atom needs clip-wrapped pictures.");
    facts.broadcast=read_broadcast(graph,*material,*packages.preface,edit_rate);
    const auto coding=label(field(descriptor->fields,0x3201,16));
    const bool opaque_avc=audio_master && avc_opaque_audio_candidate(unversioned(coding));
    // The generic UHD label can also cover unqualified operating points. PCM-only repair never needs to decode it.
    if (opaque_avc) {
        supported(file_picture->component->kind==0x11,"The MXF file picture track must come from one clip.");
        read_opaque_picture(scan,regions,*descriptor,out.elements[picture_position],sid,edit_rate,out);
    } else {
        if (uhd_avc_intra(unversioned(coding)))
            supported(!atom && out.elements[picture_position][14]==5,"UHD AVC requires a frame-wrapped AVC picture element in MXF OP1a.");
        read_picture(file,callbacks,phase,graph,*descriptor,edit_rate,out);
    }
    if (atom)
        for (const auto& track:programme) {
            if (!track.component || track.component->kind!=0x11) continue;
            const auto& reference=track.component->fields;
            const auto package=field(reference,0x1101,32);
            if (equal(package,source_umid)) continue;
            supported(track.data==Data::Sound && !track.origin && !integer(reference,0x1201,8),
                      "Unsupported companion track in this OP-Atom programme.");
            require(follows_picture(track.duration,track.edit_rate,frames,edit_rate),
                    "An OP-Atom sound track differs in length from the picture.");
            out.linked.push_back({Bytes(package.begin(),package.end()),uint32_t(integer(reference,0x1102,4)),track.edit_rate,track.duration});
        }
    if (!out.clip_wrapped) read_sounds(file,callbacks,scan,graph,root,programme,stored,source_umid,edit_rate,out);
    auto problem=read_clock(programme,edit_rate,frames,0,out);
    // Atom files often keep their clock on the tape package that the file package starts within.
    if (!problem && !out.clock.nominal_fps && file_picture->component->kind==0x11) {
        const auto& origin=file_picture->component->fields;
        const auto umid=field(origin,0x1101,32);
        const auto tape=umids.find(Bytes(umid.begin(),umid.end()));
        if (tape!=umids.end() && tape->second!=source && tape->second!=material) {
            problem=read_clock(timeline(graph,*tape->second),edit_rate,frames,integer(origin,0x1201,8),out);
            out.source_clock=out.clock.nominal_fps!=0;
        }
    }
    const auto system_problem=check_system_items(file,callbacks,scan,source_umid,out);
    // Without a clock there is nothing for the system items to contradict.
    facts.timecode_problem=problem || !out.clock.nominal_fps ? problem : system_problem;
    add_retained_tracks(scan,regions,sid,out);
    const auto programme_umid=field(*material,0x4401,32);
    out.programme.assign(programme_umid.begin(),programme_umid.end());
    out.has_object_directory=std::ranges::any_of(scan.klvs,[](const Klv& klv) { return klv.key==object_directory; });
    out.aligned=stream_is_aligned(scan,regions,sid,out.has_fill);
    out.constant_index=segments.front().step!=0;
    out.sections=regions.sections;
    out.body_sid=sid;
    out.index_sid=index_sid;

    facts.frames=frames;
    facts.rate=edit_rate[0];
    facts.rate_den=edit_rate[1];
    facts.picture_track_id=file_picture->id;
    facts.picture_track_number=track_number;
    facts.timecode_start=out.timecode;
    facts.timecode_base=out.clock.nominal_fps;
    facts.drop_frame=out.clock.drop_frame;
    facts.body_sid=sid;
    facts.index_sid=index_sid;
    facts.constant_index=out.constant_index;
    facts.clip_wrapped=out.clip_wrapped;
    facts.sounds=out.sounds.size();
    facts.retained=out.retained.size();
}

Document load(const File& file,const Callbacks& callbacks,hotsplice_phase phase,bool inventory_only,bool audio_master=false) {
    const auto base=header_offset(file);
    require(base.has_value(),"Missing MXF header partition.");
    auto parsed=scan(file,*base,callbacks);
    Document result;
    result.facts=std::move(parsed.inventory);
    parsed.inventory=result.facts;
    try {
        validate(file,callbacks,phase,parsed,result,audio_master);
    } catch (const Unsupported& error) {
        if (!inventory_only) throw;
        result.facts.refusal=error.what();
    }
    file.unchanged();
    result.klvs=std::move(parsed.klvs);
    result.partitions=std::move(parsed.partitions);
    return result;
}
}

bool is_fill(const UL& key) { return fill(key); }
bool is_picture(const UL& key) { return picture_key(key); }
bool is_partition(const UL& key) { return partition_key(key); }
bool is_index(const UL& key) { return key==index_key; }
bool is_random_index(const UL& key) { return key==rip_key; }

bool detects(const File& file) { return header_offset(file).has_value(); }

Inventory read(const File& file,const Callbacks& callbacks) {
    return std::move(load(file,callbacks,HOTSPLICE_PREPARING,true).facts);
}

SoundAtom read_sound_atom(const File& file,const Callbacks& callbacks) {
    const auto base=header_offset(file);
    require(base.has_value(),"Missing MXF header partition.");
    const auto parsed=scan(file,*base,callbacks);
    validate_partitions(file,parsed);
    const auto regions=partition_regions(parsed);
    const auto graph=read_metadata(file,parsed,regions);
    supported(parsed.partitions.front().pattern[12]==0x10,"A linked sound file is not OP-Atom.");
    uint32_t sid=0;
    uint64_t bytes=0;
    for (const auto& section:regions.sections)
        for (auto k=section.first;k<section.last;++k) {
            const auto& klv=parsed.klvs[k];
            if (fill(klv.key)) continue;
            supported(sound_key(klv.key) && (!sid || sid==section.sid),"A linked sound file holds more than one PCM track.");
            sid=section.sid;
            bytes+=klv.value.size;
        }
    supported(sid!=0,"A linked sound file has no sound.");
    const auto packages=read_programme(graph,parsed,sid);
    const auto tracks=timeline(graph,*packages.source);
    const TimelineTrack* sound=nullptr;
    for (const auto& track:tracks) {
        if (track.data!=Data::Sound) continue;
        supported(!sound,"A linked sound file holds more than one PCM track.");
        sound=&track;
    }
    require(sound && !sound->origin,"A linked sound file has no usable sound track.");
    const auto& root=graph.any(field(*packages.source,0x4701,16));
    const auto* descriptor=linked_descriptor(graph,root,sound->id,root.kind!=0x44);
    SoundAtom result;
    const auto problem=pcm_format(descriptor,result.pcm,true);
    supported(problem.empty(),"A linked sound file is unsupported. "+problem);
    supported(same_rate(sound->edit_rate,{result.pcm.rate,1}),"A linked sound file has an unsupported edit rate.");
    require(bytes%result.pcm.frame_bytes()==0 && bytes/result.pcm.frame_bytes()==sound->duration,
            "A linked sound file is incomplete.");
    const auto programme=field(*packages.material,0x4401,32);
    result.programme.assign(programme.begin(),programme.end());
    result.sound={Bytes(packages.source_umid.begin(),packages.source_umid.end()),sound->id,sound->edit_rate,sound->duration};
    file.unchanged();
    return result;
}

namespace {
// Why no picture in the header metadata has a supported codec. Empty when one has, or when that can't be told.
// It reads as little as possible, because it explains files whose structure was already refused.
std::string unsupported_codec(const File& file) {
    constexpr UL local_set{0x06,0x0e,0x2b,0x34,0x02,0x53,0x01,0,0x0d,0x01,0x01,0x01,0x01,0x01};
    std::string reason;
    try {
        auto klv=read_klv(file,header_offset(file).value());
        const auto end=std::min<uint64_t>(file.size(),klv.end()+max_metadata);
        for (size_t count=0;klv.end()<end && count<max_sets;++count) {
            klv=read_klv(file,klv.end());
            if (partition_key(klv.key) || essence(klv.key)) break;
            const auto kind=klv.key[14];
            if (!prefix(unversioned(klv.key),local_set,14) || (kind!=0x27 && kind!=0x28 && kind!=0x29 && kind!=0x51)) continue;
            require(klv.value.size<=max_metadata,"MXF descriptor is too large.");
            const auto bytes=file.read(klv.value.offset,size_t(klv.value.size));
            const auto fields=local_fields(bytes);
            if (!fields.contains(0x3201)) continue;
            try {
                picture_coding(label(field(fields,0x3201,16)));
                return {};
            } catch (const Unsupported& error) { reason=error.what(); }
        }
    } catch (const std::system_error&) {
        throw;
    } catch (const std::exception&) {}
    return reason;
}
}

std::shared_ptr<Document> read_document(const File& file,const Callbacks& callbacks,hotsplice_phase phase,bool audio_master) {
    if (phase==HOTSPLICE_VERIFYING) return std::make_shared<Document>(load(file,callbacks,phase,false,audio_master));
    try {
        return std::make_shared<Document>(load(file,callbacks,phase,false,audio_master));
    } catch (const Failure&) {
        throw;
    } catch (const std::system_error&) {
        throw;
    } catch (const Unsupported& error) {
        throw Unsupported(std::string("This MXF is not supported. ")+error.what());
    } catch (const std::runtime_error& error) {
        if (!audio_master) {
            if (const auto reason=unsupported_codec(file); !reason.empty()) throw Unsupported("This MXF is not supported. "+reason);
        }
        throw std::runtime_error(std::string("This MXF is damaged, unfinished or inconsistent. Export it again. Detail: ")+error.what());
    }
}

std::string descriptor_difference(const Bytes& master,const Bytes& fix) {
    constexpr UL afd{0x06,0x0e,0x2b,0x34,0x01,0x01,0x01,0,0x04,0x01,0x03,0x02,0x09};
    const auto name=[&](const UL& ul) {
        if (ul==afd) return std::string("active format descriptor (AFD)");
        if (ul==unversioned(property_labels.at(0x320e))) return std::string("aspect ratio");
        if (ul==sub_descriptors) return std::string("picture sub-descriptor data");
        return "descriptor property "+hex(ul);
    };
    View a=master,b=fix;
    while (!a.empty() && !b.empty()) {
        const auto left=label(a),right=label(b);
        if (left<right) return "The fix lacks the master's "+name(left)+".";
        if (right<left) return "The fix adds "+name(right)+".";
        const auto a_size=number(a,16,4),b_size=number(b,16,4);
        if (a_size!=b_size || !equal(slice(a,20,size_t(a_size)),slice(b,20,size_t(b_size))))
            return "The MXF "+name(left)+" differs.";
        a=a.subspan(20+size_t(a_size));
        b=b.subspan(20+size_t(b_size));
    }
    if (!a.empty()) return "The fix lacks the master's "+name(label(a))+".";
    if (!b.empty()) return "The fix adds "+name(label(b))+".";
    return "The MXF picture descriptors differ.";
}

std::string hex(const UL& label) {
    constexpr std::string_view digits="0123456789abcdef";
    std::string result;
    result.reserve(32);
    for (const auto byte:label) {
        result+=digits[byte>>4];
        result+=digits[byte&15];
    }
    return result;
}


std::vector<uint64_t> pse_offsets(const Movie& movie) {
    require(movie.mxf && movie.mxf->facts.broadcast.pse && *movie.mxf->facts.broadcast.pse<=2,
            "Setting PSE to Not tested needs an existing UK DPP PSE result in the MXF master.");
    const auto& klvs=movie.mxf->klvs;
    const auto primer=std::ranges::find_if(klvs,[](const Klv& item) { return item.key==primer_key; });
    require(primer!=klvs.end() && primer->value.size<=8+18*max_primer,"Missing or invalid MXF header primer.");
    const auto tags=read_primer(movie.file.read(primer->value.offset,size_t(primer->value.size)));
    std::optional<uint16_t> tag;
    for (const auto& [local,ul]:tags) {
        if (unversioned(ul)!=pse_property) continue;
        require(!tag,"The master has an ambiguous UK DPP PSE primer mapping.");
        tag=local;
    }
    require(tag.has_value(),"The master has no UK DPP PSE primer mapping.");
    std::vector<uint64_t> offsets;
    std::optional<UL> instance;
    for (const auto& item:klvs) {
        if (unversioned(item.key)!=dpp_framework_key) continue;
        require(item.value.size<=max_metadata,"The UK DPP metadata set exceeds the supported size.");
        const auto bytes=movie.file.read(item.value.offset,size_t(item.value.size));
        const auto fields=local_fields(bytes);
        const auto uid=label(field(fields,0x3c0a,16));
        require(!instance || *instance==uid,"The master has multiple UK DPP frameworks. PSE reset is ambiguous.");
        instance=uid;
        const auto value=field(fields,*tag,1);
        require(value.front()==*movie.mxf->facts.broadcast.pse,"The UK DPP PSE copies disagree.");
        offsets.push_back(item.value.offset+size_t(value.data()-bytes.data()));
    }
    require(!offsets.empty(),"The master has no editable UK DPP PSE result.");
    return offsets;
}

}
