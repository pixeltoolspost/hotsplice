// SPDX-License-Identifier: GPL-3.0-only
// The bit-level parts that H.264 and H.265 share.
#pragma once

#include "../internal.hpp"
#include <algorithm>
#include <array>
#include <span>

namespace patch::h26x {
// Drops the bytes that keep a start code from appearing inside a unit.
inline Bytes unescape(std::span<const uint8_t> unit) {
    Bytes result;
    result.reserve(unit.size());
    unsigned zeros=0;
    for (const auto byte:unit) {
        if (zeros>=2 && byte==3) {
            zeros=0;
            continue;
        }
        result.push_back(byte);
        zeros=byte ? 0 : zeros+1;
    }
    return result;
}

class Bits {
public:
    explicit Bits(const Bytes& bytes) : bytes_(bytes) {}
    uint32_t read(unsigned count) {
        uint32_t value=0;
        while (count--) {
            require(position_/8<bytes_.size(),"A picture header is truncated.");
            value=value<<1|(bytes_[position_/8]>>(7-position_%8)&1u);
            ++position_;
        }
        return value;
    }
    bool flag() { return read(1)!=0; }
    uint32_t ue() {
        unsigned zeros=0;
        while (!read(1)) require(++zeros<32,"A picture header holds a value that is too large.");
        return zeros ? (uint32_t(1)<<zeros)-1+read(zeros) : 0;
    }
    int32_t se() {
        const auto code=ue();
        return code&1 ? int32_t(code/2+1) : -int32_t(code/2);
    }
private:
    const Bytes& bytes_;
    size_t position_=0;
};

// Visits each message in a supplemental unit as its type and payload.
template<class Visit>
void each_message(std::span<const uint8_t> coded,Visit visit) {
    const auto bytes=unescape(coded);
    size_t at=0;
    const auto number=[&] {
        uint32_t value=0;
        for (;;) {
            require(at<bytes.size() && value<(1u<<24),"A picture message is truncated.");
            value+=bytes[at];
            if (bytes[at++]!=255) return value;
        }
    };
    // The unit ends with a one bit and zero padding.
    while (at<bytes.size() && !(bytes[at]==0x80 && std::all_of(bytes.begin()+long(at)+1,bytes.end(),[](uint8_t b) { return !b; }))) {
        const auto type=number(),size=number();
        require(size<=bytes.size()-at,"A picture message is truncated.");
        visit(type,Bytes(bytes.begin()+long(at),bytes.begin()+long(at+size)));
        at+=size;
    }
}

// A sample is a row of units, each behind its length. Visits them in order with the front of each one.
template<class Visit>
void each_unit(const File& file,Span sample,unsigned length_bytes,Visit visit) {
    // Slice headers sit at the front of their unit. Longer reads are needed only for whole messages.
    constexpr uint64_t header_bytes=160;
    std::array<uint8_t,4> prefix{};
    for (uint64_t at=sample.offset,end=sample.offset+sample.size;at<end;) {
        require(end-at>length_bytes,"A stored picture is truncated.");
        file.read(at,prefix.data(),length_bytes);
        uint64_t size=0;
        for (unsigned i=0;i<length_bytes;++i) size=size<<8|prefix[i];
        at+=length_bytes;
        require(size && size<=end-at,"A stored picture is damaged.");
        visit(Span{at,size},file.read(at,size_t(std::min(size,header_bytes))));
        at+=size;
    }
}

inline Bytes whole_unit(const File& file,Span unit) {
    require(unit.size<=1024*1024,"A picture message is too large.");
    return file.read(unit.offset,size_t(unit.size));
}
}
