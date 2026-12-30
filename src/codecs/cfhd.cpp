// SPDX-License-Identifier: GPL-3.0-only
#include "cfhd.hpp"
#include "cfhd_vlc.hpp"
#include "cfhd_quantizers.hpp"
#include "../internal.hpp"
#include "../engine.hpp"

#include <span>

namespace patch::cfhd {
namespace {
// CineForm tag IDs for the qualified FFmpeg spatial-frame grammar.
enum Tag : uint16_t {
    SampleType=1, SampleIndex=2, Marker=4, Transform=10, FrameCount=11, ChannelCount=12,
    WaveletCount=13, SubbandCount=14, SpatialCount=15, FirstWavelet=16, GroupTrailer=18,
    Width=20, Height=21, LowpassSubband=25, LevelCount=26, LowpassWidth=27, LowpassHeight=28,
    PixelOffset=33, LowpassQuantization=34, LowpassPrecision=35, WaveletType=37,
    WaveletNumber=38, WaveletLevel=39, BandCount=40, HighpassWidth=41, HighpassHeight=42,
    LowpassBorder=43, HighpassBorder=44, LowpassScale=45, LowpassDivisor=46, SubbandNumber=48,
    BandWidth=49, BandHeight=50, BandIndex=51, BandEncoding=52, Quantization=53,
    BandScale=54, BandHeader=55, BandTrailer=56, ChannelNumber=62, SampleFlags=68,
    FrameNumber=uint16_t(-69), Precision=70, BandCodingFlags=72, Prescale=83, EncodedFormat=84,
    DisplayHeight=uint16_t(-85)
};

struct VlcNode {
    uint16_t next[2]{};
    int16_t run{-1};
    bool signed_coefficient{};
};

constexpr auto make_vlc() {
    // A binary prefix tree needs at most twice the number of codes.
    std::array<VlcNode,2*std::size(run_codes)> nodes{};
    uint16_t used=1;
    uint32_t code=0;
    for (const auto entry:run_codes) {
        uint16_t index=0;
        for (unsigned bit=0;bit<entry.bits;++bit) {
            auto& next=nodes[index].next[(code>>(31-bit))&1];
            if (!next) next=used++;
            index=next;
        }
        nodes[index].run=entry.run;
        nodes[index].signed_coefficient=entry.signed_coefficient;
        code+=uint32_t{1}<<(32-entry.bits);
    }
    return nodes;
}

constexpr auto vlc=make_vlc();

class Cursor {
public:
    explicit Cursor(std::span<const uint8_t> bytes) : remaining(bytes) {}

    std::span<const uint8_t> take(size_t count) {
        require(count<=remaining.size(),"Truncated CineForm packet or channel.");
        auto result=remaining.first(count);
        remaining=remaining.subspan(count);
        return result;
    }

    uint32_t word() {
        const auto b=take(4);
        return uint32_t(b[0])<<24 | uint32_t(b[1])<<16 | uint32_t(b[2])<<8 | b[3];
    }

    uint16_t value(Tag tag) {
        const auto raw=word();
        require(raw>>16==tag,"Unexpected CineForm tag or segment order.");
        return uint16_t(raw);
    }

    void expect(Tag tag,uint16_t expected,const char* message="Unsupported CineForm tag value.") {
        require(value(tag)==expected,message);
    }

    void coefficients(unsigned expected) {
        // Read exact table-18 runs through the escape. Searching for the next tag
        // would allow a tag-shaped byte pattern inside the entropy payload.
        size_t bit=0;
        const auto read_bit=[&] {
            if (bit/8>=remaining.size())
                throw std::runtime_error("Missing CineForm coefficient terminator.");
            const auto result=(remaining[bit/8]>>(7-bit%8))&1;
            ++bit;
            return result;
        };
        for (;;) {
            uint16_t index=0;
            do {
                index=vlc[index].next[read_bit()];
                if (!index) throw std::runtime_error("Invalid CineForm coefficient code.");
            } while (vlc[index].run<0);
            const auto run=unsigned(vlc[index].run);
            if (!run) break;
            if (run>expected) throw std::runtime_error("CineForm coefficient run exceeds the band geometry.");
            expected-=run;
            if (vlc[index].signed_coefficient) read_bit();
        }
        require(!expected,"CineForm coefficient count differs from the band geometry.");
        while (bit%32)
            require(!read_bit(),"Nonzero CineForm coefficient padding.");
        take(bit/8);
    }

    std::span<const uint8_t> remaining;
};

void read_channel(Cursor& data,unsigned width,unsigned height,const uint16_t (&profiles)[13][9],
                  uint16_t& qualities,const Callbacks& callbacks) {
    data.expect(LowpassSubband,0);
    data.expect(LevelCount,3);
    data.expect(LowpassWidth,uint16_t(width/8));
    data.expect(LowpassHeight,uint16_t(height/8));
    data.expect(PixelOffset,0);
    data.expect(LowpassQuantization,1);
    data.expect(LowpassPrecision,16);
    data.expect(Marker,0x0f0f);
    data.take(2*(width/8)*(height/8));
    data.expect(Marker,0x1b4b);
    for (unsigned level=0;level<3;++level) {
        const auto band_width=uint16_t(width>>(3-level));
        const auto band_height=uint16_t(height>>(3-level));
        data.expect(Marker,0x0d0d);
        data.expect(WaveletType,level==2 ? 5 : 3);
        data.expect(WaveletNumber,uint16_t(3-level));
        data.expect(WaveletLevel,uint16_t(3-level));
        data.expect(BandCount,4);
        data.expect(HighpassWidth,band_width);
        data.expect(HighpassHeight,band_height);
        data.expect(LowpassBorder,0);
        data.expect(HighpassBorder,0);
        data.expect(LowpassScale,1);
        data.expect(LowpassDivisor,1);
        for (unsigned band=0;band<3;++band) {
            const auto index=level*3+band;
            data.expect(Marker,0x0e0e);
            data.expect(SubbandNumber,uint16_t(band+1));
            data.expect(BandCodingFlags,1);
            data.expect(BandWidth,band_width);
            data.expect(BandHeight,band_height);
            data.expect(BandIndex,uint16_t(index+1));
            data.expect(BandEncoding,3);
            const auto quantizer=data.value(Quantization);
            for (unsigned quality=0;quality<13;++quality)
                if (profiles[quality][index]!=quantizer)
                    qualities&=~(1u<<quality);
            require(qualities,"Unsupported or inconsistent CineForm subband quantization.");
            data.expect(BandScale,1);
            data.expect(BandHeader,0);
            callbacks.check();
            data.coefficients(((band_width+7u)&~7u)*band_height);
            data.expect(BandTrailer,0);
        }
        data.expect(Marker,0x0c0c);
    }
    require(data.remaining.empty(),"CineForm channel length differs from its index.");
}

struct Encoding {
    unsigned channels;
    uint8_t depth;
    PictureChroma chroma;
    uint16_t qualities;
};

Encoding read_frame(const Bytes& bytes,const Track& track,const Callbacks& callbacks) {
    Cursor packet(bytes);
    packet.expect(SampleType,9,"Unsupported CineForm sample type. Use a single intra picture.");
    const auto channels=packet.value(SampleIndex);
    require(channels==3 || channels==4,"Unsupported CineForm channel index. Use three or four planar channels.");
    std::array<uint32_t,4> lengths{};
    for (unsigned plane=0;plane<channels;++plane) lengths[plane]=packet.word();
    packet.expect(Transform,0,"Unsupported CineForm transform. Use a single spatial intra picture.");
    packet.expect(FrameCount,1,"Unsupported CineForm GOP. Use one frame per sample.");
    packet.expect(ChannelCount,channels);
    const auto format=packet.value(EncodedFormat);
    require((channels==3 && (format==1 || format==3)) || (channels==4 && format==4),
            "Unsupported CineForm pixel format or channel count.");
    const bool rgb=format!=1;
    const uint8_t depth=rgb ? 12 : 10;
    packet.expect(WaveletCount,3);
    packet.expect(SubbandCount,10);
    packet.expect(SpatialCount,2);
    packet.expect(FirstWavelet,3);
    packet.expect(Width,track.width,"CineForm coded width differs from its sample entry.");
    const auto coded_height=uint16_t((track.height+7u)&~7u);
    // The pinned decoder rounds the chroma lowpass end up to a word, but
    // the FFmpeg encoder writes the next tag immediately (720x486 YCbCr).
    require(rgb || ((track.width/16)*(coded_height/8))%2==0,
            "Unsupported CineForm 4:2:2 lowpass alignment in the pinned decoder.");
    packet.expect(Height,coded_height,"CineForm coded height differs from its padded sample entry height.");
    packet.expect(DisplayHeight,track.height,"CineForm display height differs from its sample entry.");
    packet.value(FrameNumber); // Writer counter, independent of MOV position after a splice.
    packet.expect(Precision,depth,"CineForm precision differs from its encoded pixel format.");
    packet.expect(Prescale,rgb ? 0x2800 : 0x2000);
    packet.expect(SampleFlags,1,"Unsupported CineForm scan or sample flags. Use progressive picture.");
    uint16_t qualities=(1u<<13)-1;
    for (unsigned plane=0;plane<channels;++plane) {
        if (plane) {
            packet.expect(SampleType,3);
            packet.expect(ChannelNumber,uint16_t(plane));
        }
        packet.expect(Marker,0x1a4a);
        Cursor channel(packet.take(lengths[plane]));
        read_channel(channel,track.width>>(!rgb && plane!=0),coded_height,quantizers[rgb][plane%3],
                     qualities,callbacks);
    }
    packet.expect(GroupTrailer,0,"Invalid CineForm group trailer.");
    require(packet.remaining.empty(),"Extra bytes after the CineForm group trailer.");
    return {channels,depth,rgb ? PictureChroma::Rgb444 : PictureChroma::Yuv422,qualities};
}
}

void read_frames(const File& file,Track& track,const Callbacks& callbacks,hotsplice_phase phase) {
    const auto detailed=callbacks.has_details();
    if (detailed) callbacks.phase(phase);
    uint64_t scanned=0;
    // FFmpeg's encoder allocation is an upper bound for the qualified grammar.
    const auto limit=256+4*(4*uint64_t(track.width)*(track.height+15)+2048);
    for (const auto frame:track.frames) {
        callbacks.check();
        // Bound allocation before reading the complete sample for validation.
        require(frame.size<=limit && frame.size%4==0,"Invalid CineForm packet length.");
        const auto encoding=read_frame(file.read(frame.offset,frame.size),track,callbacks);
        const uint8_t alpha=encoding.channels==4 ? 1 : 0;
        if (!scanned) {
            track.picture.depth=encoding.depth;
            track.picture.chroma=encoding.chroma;
            track.picture.alpha_mode=track.alpha_mode=alpha;
            track.cineform_qualities=encoding.qualities;
        }
        require(track.picture.depth==encoding.depth && track.picture.chroma==encoding.chroma &&
                track.picture.alpha_mode==alpha && track.cineform_qualities==encoding.qualities,
                "CineForm pixel format or quality changes between stored frames.");
        ++scanned;
        if (detailed) callbacks.update(phase,scanned,track.frames.size());
    }
    if (detailed && phase==HOTSPLICE_VERIFYING) callbacks.phase(phase);
    else callbacks.check();
}
}
