// SPDX-License-Identifier: GPL-3.0-only
#include "engine.hpp"
#include "proof.hpp"
#include <algorithm>
#include <array>
#include <cstring>

namespace patch {
uint64_t big_endian(const uint8_t* bytes,size_t count) {
    uint64_t value=0;
    for (size_t i=0;i<count;++i) value=(value<<8)|bytes[i];
    return value;
}

// Read file extents directly. This verifier shares neither the writer's atom tree nor its serializer.
BoxExtent next_box(const File& file,uint64_t offset,uint64_t limit,bool top_level) {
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

std::optional<BoxExtent> find_box(const File& file,uint64_t begin,uint64_t end,
                              std::string_view type,const Callbacks& callbacks,bool top_level) {
    for (auto offset=begin;offset<end;) {
        callbacks.check();
        auto box=next_box(file,offset,end,top_level);
        if (box.type==type) return box;
        offset=box.end();
    }
    return {};
}

Span length_field(const File& file,const BoxExtent& header) {
    uint8_t version;
    file.read(header.body(),&version,1);
    const Span field{header.body()+(header.type=="elst" ? 8 : header.type=="tkhd" ? (version ? 28 : 20) : version ? 24 : 16),version ? 8u : 4u};
    require(field.offset+field.size<=header.end(),"Incomplete QuickTime timing header.");
    return field;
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

namespace {
std::string handler_type(const File& input,const BoxExtent& track,const Callbacks& callbacks) {
    const auto media=find_box(input,track.body(),track.end(),"mdia",callbacks);
    require(media.has_value(),"QuickTime track has no media box.");
    const auto handler=find_box(input,media->body(),media->end(),"hdlr",callbacks);
    require(handler && handler->end()-handler->body()>=12,"Incomplete QuickTime track handler.");
    std::array<uint8_t,4> tag;
    input.read(handler->body()+8,tag.data(),tag.size());
    return {tag.begin(),tag.end()};
}

bool chunk_offsets(std::string_view type) {
    return type=="stco" || type=="co64";
}

bool descend(std::string_view parent,std::string_view child) {
    return (parent=="moov" && child=="trak") || (parent=="trak" && child=="mdia") ||
           (parent=="trak" && child=="edts") || (parent=="mdia" && child=="minf") || (parent=="minf" && child=="stbl");
}

void compare(const File& master,const BoxExtent& a,const File& output,const BoxExtent& b,
             const Callbacks& callbacks,bool new_times,const std::string& handler={}) {
    const bool picture=handler=="vide";
    auto pos=a.body(), candidate=b.body();
    require(a.header==b.header,"Output QuickTime metadata box header encoding differs.");
    while (pos<a.end() && candidate<b.end()) {
        const auto left=next_box(master,pos,a.end());
        const auto right=next_box(output,candidate,b.end());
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
        } else if (new_times && a.type=="stbl" && picture && (left.type=="sgpd" || left.type=="sbgp")) {
            // The H.265 reader checks the rebuilt group entry for every stored picture.
            require(left.size-left.header>=8 && right.size-right.header>=8,detail);
            same_bytes(master,left.body(),output,right.body(),8,callbacks,detail);
        } else if (new_times && a.type=="stbl" && picture && (left.type=="ctts" || left.type=="stss" || left.type=="sdtp")) {
            // prove_coded_pictures() works out these values again from the request.
            require(left.size-left.header>=4 && right.size-right.header>=4,detail);
            same_bytes(master,left.body(),output,right.body(),4,callbacks,detail);
        } else if (new_times && (picture || handler=="tmcd") && (left.type=="mdhd" || left.type=="elst")) {
            // prove_coded_pictures() checks the length.
            const auto length=length_field(master,left);
            require(left.size==right.size,detail);
            same_bytes(master,left.offset,output,right.offset,length.offset-left.offset,callbacks,detail);
            const auto rest=length.offset+length.size;
            same_bytes(master,rest,output,right.offset+rest-left.offset,left.end()-rest,callbacks,detail);
        } else if (descend(a.type,left.type)) {
            compare(master,left,output,right,callbacks,new_times,
                    left.type=="trak" ? handler_type(master,left,callbacks) : handler);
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

void verify_mov_identity(const File& master,const File& output,const Callbacks& callbacks,bool new_picture_times) {
    for (const auto type:{"ftyp","moov","meta","uuid"}) {
        const auto original=find_box(master,0,master.size(),type,callbacks,true);
        const auto candidate=find_box(output,0,output.size(),type,callbacks,true);
        require(original.has_value()==candidate.has_value(),"Output QuickTime top-level metadata differs.");
        if (!original) continue;
        if (original->type=="moov") {
            compare(master,*original,output,*candidate,callbacks,new_picture_times);
        } else {
            require(original->size==candidate->size,"Output QuickTime top-level metadata length differs.");
            same_bytes(master,original->offset,output,candidate->offset,original->size,callbacks,
                       "Output QuickTime top-level metadata bytes differ.");
        }
    }
}

}
