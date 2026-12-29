// SPDX-License-Identifier: GPL-3.0-only
#include "engine.hpp"
#include "internal.hpp"
#include <algorithm>
#include <array>
#include <cstring>
#include <optional>

namespace patch {
namespace {

struct BoxExtent {
    std::string type;
    uint64_t offset;
    uint64_t size;
    uint64_t header;
    uint64_t body() const { return offset+header; }
    uint64_t end() const { return offset+size; }
};

uint64_t big_endian(const uint8_t* bytes,size_t count) {
    uint64_t value=0;
    for (size_t i=0;i<count;++i) value=(value<<8)|bytes[i];
    return value;
}

// Read file extents directly. This verifier shares neither the writer's atom tree nor its serializer.
BoxExtent next(const File& file,uint64_t offset,uint64_t limit,bool top_level=false) {
    std::array<uint8_t,8> bytes;
    require(offset<=limit && limit-offset>=bytes.size(),"Incomplete QuickTime metadata box.");
    file.read(offset,bytes.data(),bytes.size());
    BoxExtent result{std::string(reinterpret_cast<const char*>(bytes.data()+4),4),
                     offset,big_endian(bytes.data(),4),bytes.size()};
    if (result.size==1) {
        require(limit-offset>=16,"Incomplete extended QuickTime metadata box.");
        file.read(offset+8,bytes.data(),bytes.size());
        result.size=big_endian(bytes.data(),8);
        result.header=16;
    }
    if (top_level && !result.size && (result.type=="free" || result.type=="wide"))
        result.size=limit-offset;
    require(result.size>=result.header && result.size<=limit-offset,
            "QuickTime metadata box extends past its parent.");
    return result;
}

std::optional<BoxExtent> find(const File& file,uint64_t begin,uint64_t end,
                              std::string_view type,const Callbacks& callbacks,bool top_level=false) {
    for (auto offset=begin;offset<end;) {
        callbacks.check();
        auto box=next(file,offset,end,top_level);
        if (box.type==type) return box;
        offset=box.end();
    }
    return {};
}

void same_bytes(const File& master,uint64_t source,const File& output,uint64_t candidate,
                uint64_t count,const Callbacks& callbacks,std::string_view detail) {
    std::array<uint8_t,32*1024> a,b;
    while (count) {
        callbacks.check();
        const auto take=std::min<uint64_t>(count,a.size());
        master.read(source,a.data(),take);
        output.read(candidate,b.data(),take);
        require(std::memcmp(a.data(),b.data(),take)==0,detail);
        source+=take;
        candidate+=take;
        count-=take;
    }
}

bool is_picture(const File& input,const BoxExtent& track,const Callbacks& callbacks) {
    const auto media=find(input,track.body(),track.end(),"mdia",callbacks);
    require(media.has_value(),"QuickTime track has no media box.");
    const auto handler=find(input,media->body(),media->end(),"hdlr",callbacks);
    require(handler && handler->end()-handler->body()>=12,"Incomplete QuickTime track handler.");
    std::array<uint8_t,4> tag;
    input.read(handler->body()+8,tag.data(),tag.size());
    return std::memcmp(tag.data(),"vide",tag.size())==0;
}

bool chunk_offsets(std::string_view type) {
    return type=="stco" || type=="co64";
}

bool descend(std::string_view parent,std::string_view child) {
    return (parent=="moov" && child=="trak") || (parent=="trak" && child=="mdia") ||
           (parent=="mdia" && child=="minf") || (parent=="minf" && child=="stbl");
}

void compare(const File& master,const BoxExtent& a,const File& output,const BoxExtent& b,
             const Callbacks& callbacks,bool picture=false) {
    auto pos=a.body(), candidate=b.body();
    require(a.header==b.header,"Output QuickTime metadata box header encoding differs.");
    while (pos<a.end() && candidate<b.end()) {
        const auto left=next(master,pos,a.end());
        const auto right=next(output,candidate,b.end());
        const bool offsets=a.type=="stbl" && chunk_offsets(left.type) && chunk_offsets(right.type);
        require(offsets || left.type==right.type,"Output QuickTime metadata box order or type differs.");
        const auto detail="Output QuickTime metadata differs in "+left.type+".";
        if (offsets) {
            // Relocation can change the integer width and values, but preserves the full-box flags and count.
            require(left.size-left.header>=8 && right.size-right.header>=8,detail);
            same_bytes(master,left.body(),output,right.body(),8,callbacks,detail);
        } else if (a.type=="stbl" && picture && left.type=="stsz") {
            // Picture sizes come from the selected samples. Preserve flags and the total picture count.
            require(left.size-left.header>=12 && right.size-right.header>=12,detail);
            same_bytes(master,left.body(),output,right.body(),4,callbacks,detail);
            same_bytes(master,left.body()+8,output,right.body()+8,4,callbacks,detail);
        } else if (descend(a.type,left.type)) {
            compare(master,left,output,right,callbacks,
                    left.type=="trak" ? is_picture(master,left,callbacks) : picture);
        } else {
            require(left.size==right.size,detail);
            same_bytes(master,left.offset,output,right.offset,left.size,callbacks,detail);
        }
        pos=left.end();
        candidate=right.end();
    }
    require(pos==a.end() && candidate==b.end(),"Output QuickTime metadata box count differs.");
}

}

void verify_mov_identity(const File& master,const File& output,const Callbacks& callbacks) {
    for (const auto type:{"ftyp","moov","meta"}) {
        const auto original=find(master,0,master.size(),type,callbacks,true);
        const auto candidate=find(output,0,output.size(),type,callbacks,true);
        require(original.has_value()==candidate.has_value(),"Output QuickTime top-level metadata differs.");
        if (!original) continue;
        if (original->type=="moov") {
            compare(master,*original,output,*candidate,callbacks);
        } else {
            require(original->size==candidate->size,"Output QuickTime top-level metadata length differs.");
            same_bytes(master,original->offset,output,candidate->offset,original->size,callbacks,
                       "Output QuickTime top-level metadata bytes differ.");
        }
    }
}

}
