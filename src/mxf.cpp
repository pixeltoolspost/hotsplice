// SPDX-License-Identifier: GPL-3.0-only
#include "mxf.hpp"
#include "engine.hpp"
#include "codecs/prores.hpp"
#include "codecs/vc3.hpp"

#include <algorithm>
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
    require((stored_stride==stride || (!count && !stored_stride)) &&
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
    p.kag=uint32_t(number(bytes,4,4));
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
    require(p.kag!=0,"Invalid MXF partition KAG of zero.");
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
    require(!all_zero(id) && graph.sets.emplace(id,Set{structural ? klv.key[14] : uint8_t(0),std::move(bytes),std::move(fields)}).second,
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

void validate_partitions(const File& file,const Scan& scan) {
    const auto& parts=scan.partitions;
    const auto& header=parts.front();
    const auto& footer=parts.back();
    supported(header.pack.start==0,"The file has extra data before its MXF header (a run-in).");
    supported(scan.inventory.pattern!="other","Only self-contained OP1a and OP-Atom files with one clip are supported.");
    supported(parts.size()>=2 && footer.pack.key[13]==4 && scan.rip.has_value(),
              "Incomplete MXF: a closed footer and final RIP are required.");
    supported(header.pack.key[14]==4 && footer.pack.key[14]==4,"The file was not finalized. It has an open or incomplete partition.");
    std::map<uint32_t,uint64_t> streams;
    for (size_t i=0;i<parts.size();++i) {
        const auto& p=parts[i];
        require(p.pack.key[13]==(i ? i+1==parts.size() ? 4 : 3 : 2),"Invalid MXF partition order.");
        supported(closed(p),"The file was not finalized. It has an open or incomplete partition.");
        supported(p.major==1 && (p.minor==2 || p.minor==3),"Unsupported MXF partition version.");
        require(p.pattern==header.pattern && std::set(p.containers.begin(),p.containers.end())==
                    std::set(header.containers.begin(),header.containers.end()),"MXF partition labels disagree.");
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

bool picture_key(const UL& key) { return essence(key) && key[12]==0x15; }
bool sound_key(const UL& key) { return essence(key) && key[12]==0x16; }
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

// A content package is every KLV from one leading element to the next. All must repeat one element order.
void read_packages(Scan& scan,const Regions& regions,uint32_t sid,Document& out) {
    std::vector<UL> order;
    for (const auto& section:regions.sections) {
        if (section.sid!=sid) continue;
        auto element=order.size();
        for (auto k=section.first;k<section.last;++k) {
            const auto& klv=scan.klvs[k];
            if (fill(klv.key)) continue;
            supported(essence(klv.key) ? klv.key[12]>=0x15 && klv.key[12]<=0x17 : system_item(klv.key),
                      "Unsupported MXF item in the picture stream.");
            const bool leads=order.empty() || klv.key==order.front();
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
            } else require(element<order.size() && order[element]==klv.key,"MXF content packages differ in their elements.");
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
        require(entries.size()==result.duration || !entries.size(),"MXF index entry count disagrees with duration.");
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
        next+=segment.duration;
        require(segment.duration || segments.size()==1,"An open-ended MXF index needs a single segment.");
    }
    return segments;
}

struct IndexEntry { uint64_t offset; View slices; };

IndexEntry index_entry(const Segment& segment,uint64_t unit) {
    if (segment.step) return {unit*segment.step,{}};
    const auto stride=11+4*segment.slices;
    const auto entry=View(segment.entries).subspan(size_t(unit-segment.start)*stride,stride);
    supported(!entry[0] && !entry[1],"Unsupported MXF index temporal or key-frame offset.");
    return {number(entry,3,8),entry.subspan(11)};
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
        for (auto i=segment.start;i<segment.start+segment.duration;++i) offsets.push_back(index_entry(segment,i).offset);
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
void append_contract(const Graph& graph,const Set& set,Bytes& contract,unsigned depth=0) {
    constexpr UL sub_descriptors{0x06,0x0e,0x2b,0x34,0x01,0x01,0x01,0,0x06,0x01,0x01,0x04,0x06,0x10,0,0};
    // Avid's private total of all picture bytes, unversioned like the other keys here.
    constexpr UL avid_image_size{0xa0,0x24,0,0x60,0x94,0xeb,0x75,0,0xce,0x2a,0xca,0x4f,0x51,0xab,0x11,0xd3};
    supported(depth<4,"MXF descriptors are nested too deeply.");
    std::map<UL,std::pair<uint16_t,View>> ordered;
    for (const auto& [tag,value]:set.fields) {
        const auto mapping=graph.primer.find(tag);
        require(mapping!=graph.primer.end(),"MXF descriptor property is missing from the primer.");
        if (tag==0x3c0a || tag==0x0102 || tag==0x3002 || tag==0x3006 || tag==0x2f01) continue;
        const auto ul=unversioned(mapping->second);
        if (ul!=avid_image_size) ordered.emplace(ul,std::pair{tag,value});
    }
    for (const auto& [ul,property]:ordered) {
        contract.insert(contract.end(),ul.begin(),ul.end());
        if (ul==sub_descriptors) {
            const auto references=batch(property.second,16,max_sets);
            append32(contract,uint32_t(references.size()));
            for (size_t i=0;i<references.size();++i) append_contract(graph,graph.any(references.at(i)),contract,depth+1);
            continue;
        }
        append32(contract,uint32_t(property.second.size()));
        contract.insert(contract.end(),property.second.begin(),property.second.end());
    }
}

struct Codec { PictureCodec codec; uint32_t cid; std::string_view fourcc; bool is_444; };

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
    supported(!prefix(ul,avid_prores,14),"Avid's own form of ProRes MXF can't be repaired. Export ProRes in MXF OP1a.");
    constexpr std::string_view types[]{"apco","apcs","apcn","apch","ap4h","ap4x"};
    supported(prefix(ul,prores,14) && ul[14]>=1 && ul[14]<=std::size(types) && !ul[15],"The picture is not DNxHD, DNxHR or ProRes.");
    return {PictureCodec::ProRes,0,types[ul[14]-1],ul[14]>=5};
}

uint32_t optional_integer(const Fields& fields,uint16_t tag,size_t size,uint32_t fallback) {
    return fields.contains(tag) ? uint32_t(integer(fields,tag,size)) : fallback;
}

void read_picture(const File& file,const Callbacks& callbacks,hotsplice_phase phase,const Graph& graph,
                  const Set& descriptor,Rate edit_rate,Document& out) {
    supported(descriptor.kind==0x28 || descriptor.kind==0x29,"Unsupported MXF picture descriptor.");
    const auto& d=descriptor.fields;
    auto& facts=out.facts;
    auto& video=out.video;
    facts.coding_ul=label(field(d,0x3201,16));
    const auto coding=picture_coding(facts.coding_ul);
    const auto container=label(field(d,0x3004,16));
    constexpr UL mapping{0x06,0x0e,0x2b,0x34,0x04,0x01,0x01,0,0x0d,0x01,0x03,0x01,0x02};
    supported(out.avid_labels ? coding.codec!=PictureCodec::ProRes :
              prefix(unversioned(container),mapping,13) &&
              container[13]==(coding.codec==PictureCodec::ProRes ? 0x1c : 0x11) &&
              container[14]==(out.clip_wrapped ? 2 : 1),"Unsupported MXF picture mapping or wrapping.");
    if (d.contains(0x3002))
        require(integer(d,0x3002,8)==out.pictures.size(),"MXF descriptor container duration disagrees.");
    require(same_rate(rate(field(d,0x3001,8)),edit_rate),"MXF descriptor sample rate disagrees with the picture track.");
    const auto layout=integer(d,0x320c,1);
    supported(layout==0 || layout==1 || layout==3 || layout==4,"Unsupported MXF picture frame layout.");
    const auto head=file.read(out.pictures.front().offset,size_t(std::min<uint64_t>(out.pictures.front().size,0x40)));
    require(head.size()==0x40,"Truncated MXF picture.");
    const bool prores=coding.codec==PictureCodec::ProRes;
    const bool mbaff=!prores && (head[6]&0x20);
    const bool paired=!prores && head[5]!=1;
    const bool fields=prores ? (head[20]>>2&3)!=0 : paired || mbaff;
    out.scan_label_differs=fields!=(layout==1 || layout==3);
    const auto width=prores ? number(head,16,2) : vc3::stored_width(uint32_t(number(head,0x28,4)),uint16_t(number(head,0x1a,2)));
    const auto height=prores ? number(head,18,2) :
        vc3::unit_rows(uint32_t(number(head,0x28,4)),uint16_t(number(head,0x18,2)))*(paired ? 2u : 1u);
    const bool thin=coding.codec==PictureCodec::DnxHD && vc3::thin_raster(uint16_t(width),uint16_t(height));
    supported(prores || thin || vc3::supported_raster(coding.codec,uint16_t(width),uint16_t(height)),
              "Unsupported MXF DNx raster, "+std::to_string(width)+" x "+std::to_string(height)+".");
    // Some ProRes writers label interlaced pictures as full frames. Both labels are kept and must match the fix.
    require(!out.scan_label_differs || (prores && fields && layout==0),"MXF frame layout disagrees with the picture scan.");
    const auto scale=layout==1 ? 2u : 1u;
    const auto stored_width=integer(d,0x3203,4),stored_height=integer(d,0x3202,4)*scale;
    // bmx labels the sampled width of a thin raster with its display width. The label is kept and must match the fix.
    const auto sampled_width=optional_integer(d,0x3205,4,uint32_t(stored_width));
    require((sampled_width==width || (thin && sampled_width==width/3*4)) &&
            stored_width>=width && stored_width<width+16 && stored_height>=height && stored_height<height+32,
            "MXF stored picture size disagrees with the coded picture.");
    const auto sampled=optional_integer(d,0x3204,4,uint32_t(height/scale))*scale;
    require(sampled>=height && sampled<=stored_height,"MXF sampled picture size disagrees with the coded picture.");
    require(optional_integer(d,0x3209,4,uint32_t(width))<=(thin ? width/3*4 : stored_width) &&
            optional_integer(d,0x3208,4,uint32_t(height/scale))*scale<=stored_height,"MXF display window exceeds the picture.");
    video.kind=Video;
    video.scale=edit_rate[0];
    video.delta=edit_rate[1];
    video.samples=uint32_t(out.pictures.size());
    video.duration=video.display_duration=out.pictures.size()*uint64_t(video.delta);
    video.width=uint16_t(width);
    video.height=uint16_t(height);
    video.display_width=uint32_t(width)<<16;
    video.display_height=uint32_t(height)<<16;
    video.frames=std::move(out.pictures);
    out.pictures.clear();
    video.codec=prores ? std::string(coding.fourcc) : coding.codec==PictureCodec::DnxHR ? "AVdh" : "AVdn";
    video.picture.codec=coding.codec;
    if (prores) {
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
    if (descriptor.kind==0x28)
        require(integer(d,0x3302,4)==(video.picture.is_444() ? 1 : 2) && optional_integer(d,0x3308,4,1)==1,
                "MXF chroma subsampling disagrees with the picture.");
    append_contract(graph,descriptor,video.description);
    constexpr std::string_view prores_names[]{"ProRes 422 Proxy","ProRes 422 LT","ProRes 422","ProRes 422 HQ","ProRes 4444","ProRes 4444 XQ"};
    facts.profile=prores ? prores_names[facts.coding_ul[14]-1] : vc3::profile(video.picture);
    facts.width=video.width;
    facts.height=video.height;
    facts.depth=descriptor.kind==0x28 ? uint32_t(integer(d,0x3301,4)) : video.picture.depth;
    facts.cid=video.picture.cid;
}

std::string pcm_format(const Set* descriptor,PcmFormat& pcm,bool atom=false) {
    if (!descriptor || (descriptor->kind!=0x48 && descriptor->kind!=0x47)) return "The sound has no PCM descriptor.";
    const auto& d=descriptor->fields;
    constexpr UL uncompressed{0x06,0x0e,0x2b,0x34,0x04,0x01,0x01,0,0x04,0x02,0x02,0x01};
    if (d.contains(0x3d06)) {
        const auto coding=unversioned(label(field(d,0x3d06,16)));
        if (!all_zero(coding) && (!prefix(coding,uncompressed,12) || (coding[12] && coding[12]!=0x7f)))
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

void read_sounds(const Scan& scan,const Graph& graph,const Set& root,const std::vector<TimelineTrack>& material,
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
        auto problem=pcm_format(descriptor,pcm);
        if (problem.empty() && (!same_rate(file_track.edit_rate,edit_rate) || file_track.origin || file_track.duration!=units))
            problem="The sound timeline differs from the picture timeline.";
        uint64_t samples=0;
        for (size_t i=0;i<out.packages.size();++i) {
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
        if (problem.empty()) {
            const auto end=audio_sample_boundary(units,edit_rate[1],edit_rate[0],pcm.rate);
            if (samples>end+2) problem="The sound samples do not follow the picture clock.";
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
constexpr UL package_set{0x06,0x0e,0x2b,0x34,0x02,0x43,0x01,0,0x0d,0x01,0x03,0x01,0x04,0x01,0x02}; // then an item count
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
    const bool has_set=prefix(unversioned(out.elements[1]),package_set,15);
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
    const Fields *material{},*source{};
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
    return {material,source,source_umid,index_sid,std::move(umids)};
}

void validate(const File& file,const Callbacks& callbacks,hotsplice_phase phase,Scan& scan,Document& out) {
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
    out.clip_wrapped=out.avid_labels || label(field(descriptor->fields,0x3004,16))[14]==2;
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
    require(picture->duration==frames && file_picture->duration==frames,"MXF picture duration disagrees with its essence.");
    const bool atom=facts.pattern=="OP-Atom";
    supported(atom==out.clip_wrapped,"OP1a needs frame-wrapped pictures and OP-Atom needs clip-wrapped pictures.");
    read_picture(file,callbacks,phase,graph,*descriptor,edit_rate,out);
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
    if (!out.clip_wrapped) read_sounds(scan,graph,root,programme,stored,source_umid,edit_rate,out);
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

Document load(const File& file,const Callbacks& callbacks,hotsplice_phase phase,bool inventory_only) {
    const auto base=header_offset(file);
    require(base.has_value(),"Missing MXF header partition.");
    auto parsed=scan(file,*base,callbacks);
    Document result;
    result.facts=std::move(parsed.inventory);
    parsed.inventory=result.facts;
    try {
        validate(file,callbacks,phase,parsed,result);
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

std::shared_ptr<Document> read_document(const File& file,const Callbacks& callbacks,hotsplice_phase phase) {
    if (phase==HOTSPLICE_VERIFYING) return std::make_shared<Document>(load(file,callbacks,phase,false));
    try {
        return std::make_shared<Document>(load(file,callbacks,phase,false));
    } catch (const Failure&) {
        throw;
    } catch (const std::system_error&) {
        throw;
    } catch (const Unsupported& error) {
        throw Unsupported(std::string("This MXF is not supported. ")+error.what());
    } catch (const std::runtime_error& error) {
        if (const auto reason=unsupported_codec(file); !reason.empty()) throw Unsupported("This MXF is not supported. "+reason);
        throw std::runtime_error(std::string("This MXF is damaged, unfinished or inconsistent. Export it again. Detail: ")+error.what());
    }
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

}
