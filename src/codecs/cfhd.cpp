// SPDX-License-Identifier: GPL-3.0-only
#include "cfhd.hpp"
#include "cfhd_vlc.hpp"
#include "cfhd_quantizers.hpp"
#include "../internal.hpp"
#include "../engine.hpp"

#include <algorithm>
#include <span>
#include <string>
#include <string_view>

namespace patch::cfhd {
namespace {
// CineForm tag IDs, as named by GoPro's CineForm SDK. A negative ID marks a tag that decoders may skip.
enum Tag : uint16_t {
    SampleType=1, SampleIndex=2, Marker=4, Transform=10, FrameCount=11, ChannelCount=12,
    WaveletCount=13, SubbandCount=14, SpatialCount=15, FirstWavelet=16, GroupTrailer=18, FrameTrailer=24,
    Width=20, Height=21, LowpassSubband=25, LevelCount=26, LowpassWidth=27, LowpassHeight=28,
    MarginTop=29, MarginBottom=30, MarginLeft=31, MarginRight=32, PixelOffset=33, LowpassQuantization=34, LowpassPrecision=35, WaveletType=37,
    WaveletNumber=38, WaveletLevel=39, BandCount=40, HighpassWidth=41, HighpassHeight=42,
    LowpassBorder=43, HighpassBorder=44, LowpassScale=45, LowpassDivisor=46, SubbandNumber=48,
    BandWidth=49, BandHeight=50, BandIndex=51, BandEncoding=52, Quantization=53,
    BandScale=54, BandHeader=55, BandTrailer=56, ChannelNumber=62, SampleFlags=68,
    FrameNumber=uint16_t(-69), Precision=70, InputFormat=71, BandCodingFlags=72, Prescale=83, EncodedFormat=84,
    DisplayHeight=uint16_t(-85), InterlacedFlags=uint16_t(-63), ProtectionFlags=uint16_t(-64),
    AspectX=uint16_t(-65), AspectY=uint16_t(-66), Version=uint16_t(-79), QualityLow=uint16_t(-80),
    QualityHigh=uint16_t(-81), ColorSpace=uint16_t(-91), StereoChannels=uint16_t(-92),
    StereoChannelNumber=uint16_t(-93), Metadata=uint16_t(-0x4002)
};

// A size tag keeps the top eight bits of a 24-bit word count in its own ID.
enum class Block : uint16_t { Subband=0x2000, Level=0x2100, Sample=0x2200 };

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

    bool next_is(Tag tag) const {
        return remaining.size()>=4 && uint16_t(remaining[0]<<8 | remaining[1])==tag;
    }

    // The SDK writes some tags as skippable or required, depending on the export.
    uint16_t either(Tag tag) {
        const auto skippable=Tag(uint16_t(-tag));
        return value(next_is(skippable) ? skippable : tag);
    }

    // Returns how many bytes must be left once the block ends.
    size_t block(Block kind) {
        const auto raw=word();
        const auto id=uint16_t(-(raw>>16));
        require((id&0xff00)==uint16_t(kind),"Unexpected CineForm tag or segment order.");
        const auto size=(uint64_t(id&0xff)<<16 | (raw&0xffff))*4;
        require(size<=remaining.size(),"A CineForm block size runs past its packet.");
        return remaining.size()-size_t(size);
    }

    void end_block(size_t left) const {
        require(remaining.size()==left,"A CineForm block size differs from its contents.");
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

// FFmpeg uses one quantizer table per quality. The SDK adapts them to each picture, and every band
// carries its own, so any nonzero quantizer is valid there.
struct Quantizers {
    const uint16_t (*tables)[13][9];
    uint16_t& qualities;

    void check(unsigned index,uint16_t quantizer) const {
        for (unsigned quality=0;quality<13;++quality)
            if ((*tables)[quality][index]!=quantizer)
                qualities&=~(1u<<quality);
        require(qualities,"Unsupported or inconsistent CineForm subband quantization.");
    }
};

void read_channel(Cursor& data,unsigned width,unsigned height,const Quantizers* ffmpeg,const Callbacks& callbacks) {
    const bool sdk=!ffmpeg;
    data.expect(LowpassSubband,0);
    data.expect(LevelCount,3);
    data.expect(LowpassWidth,uint16_t(width/8));
    data.expect(LowpassHeight,uint16_t(height/8));
    if (sdk)
        for (const auto margin:{MarginLeft,MarginTop,MarginRight,MarginBottom})
            data.expect(margin,0,"Unsupported CineForm picture margins.");
    data.expect(PixelOffset,0);
    data.expect(LowpassQuantization,1);
    data.expect(LowpassPrecision,16);
    const auto lowpass_end=sdk ? data.block(Block::Subband) : 0;
    data.expect(Marker,0x0f0f);
    const size_t lowpass=2*size_t(width/8)*(height/8);
    data.take(sdk ? (lowpass+3)&~size_t(3) : lowpass);
    data.expect(Marker,0x1b4b);
    if (sdk) data.end_block(lowpass_end);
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
        // The SDK records each level's gain. Both writers encode the same coefficients.
        constexpr uint16_t level_gain[]{64,16,4};
        data.expect(LowpassScale,sdk ? level_gain[level] : 1);
        data.expect(LowpassDivisor,sdk ? 0 : 1);
        const auto level_end=sdk ? data.block(Block::Level) : 0;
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
            if (sdk) require(quantizer && quantizer<=INT16_MAX,"Invalid CineForm subband quantization.");
            else ffmpeg->check(index,quantizer);
            constexpr uint16_t band_gain[]{32,8,2};
            data.expect(BandScale,sdk ? uint16_t(band_gain[level]>>(band==2)) : 1);
            const auto band_end=sdk ? data.block(Block::Subband) : 0;
            data.expect(BandHeader,0);
            callbacks.check();
            data.coefficients(((band_width+7u)&~7u)*band_height);
            data.expect(BandTrailer,0);
            if (sdk) data.end_block(band_end);
        }
        data.expect(Marker,0x0c0c);
        if (sdk) data.end_block(level_end);
    }
    require(data.remaining.empty(),"CineForm channel length differs from its index.");
}

// Every packet names its clip, frame, time and slate. Those belong to the picture and may differ. Any
// other entry can change how a decoder shows the picture, such as Resolve's curves, so keep it.
void read_metadata(std::span<const uint8_t> chunk,Bytes& look) {
    constexpr std::string_view descriptive=
        " GUID UFRM DATE TIME TIMC TIMB TIMD FREE CAMR CMDL LCNS PRNT PROJ SCEN SHOT SUBT TAKE REEL COMM TITL ";
    while (!chunk.empty()) {
        const auto empty=[](uint8_t byte) { return !byte; };
        if (std::all_of(chunk.begin(),chunk.end(),empty)) return;
        require(chunk.size()>=8,"Truncated CineForm metadata.");
        // Tag, 24-bit little-endian size, type. Values are padded to four bytes.
        const std::string name(chunk.begin(),chunk.begin()+4);
        const size_t size=chunk[4] | chunk[5]<<8 | chunk[6]<<16;
        const auto padded=8+((size+3)&~size_t(3));
        require(padded<=chunk.size(),"Truncated CineForm metadata.");
        if (descriptive.find(" "+name+" ")==descriptive.npos)
            look.insert(look.end(),chunk.begin(),chunk.begin()+padded);
        chunk=chunk.subspan(padded);
    }
}

struct Encoding {
    unsigned channels;
    uint8_t depth;
    PictureChroma chroma;
    CineformFormat format;
};

Encoding read_frame(const Bytes& bytes,const Track& track,const Callbacks& callbacks) {
    constexpr const char* progressive="Unsupported CineForm scan or sample flags. Use progressive picture.";
    Cursor packet(bytes);
    packet.expect(SampleType,9,"Unsupported CineForm sample type. Use a single intra picture.");
    const auto channels=packet.value(SampleIndex);
    require(channels==3 || channels==4,"Unsupported CineForm channel index. Use three or four planar channels.");
    std::array<uint32_t,4> lengths{};
    for (unsigned plane=0;plane<channels;++plane) lengths[plane]=packet.word();
    packet.expect(Transform,0,"Unsupported CineForm transform. Use a single spatial intra picture.");
    packet.expect(FrameCount,1,"Unsupported CineForm GOP. Use one frame per sample.");
    packet.expect(ChannelCount,channels);
    CineformFormat facts;
    // Only GoPro's encoder names the pixel layout it was given.
    facts.sdk=!packet.next_is(EncodedFormat);
    if (facts.sdk) packet.either(InputFormat);
    const auto format=packet.value(EncodedFormat);
    require((channels==3 && (format==1 || format==3)) || (channels==4 && format==4),
            "Unsupported CineForm pixel format or channel count.");
    const bool rgb=format!=1;
    const uint8_t depth=rgb ? 12 : 10;
    if (facts.sdk && packet.next_is(ColorSpace)) facts.color_space=packet.value(ColorSpace);
    packet.expect(WaveletCount,3);
    packet.expect(SubbandCount,10);
    packet.expect(SpatialCount,2);
    packet.expect(FirstWavelet,3);
    require(rgb || track.width%16==0,"Unsupported CineForm raster. Use a width that is a multiple of 16.");
    packet.expect(Width,track.width,"CineForm coded width differs from its sample entry.");
    const auto coded_height=uint16_t((track.height+7u)&~7u);
    // The pinned decoder rounds the chroma lowpass end up to a word, but
    // the FFmpeg encoder writes the next tag immediately (720x486 YCbCr). The SDK pads it.
    require(rgb || facts.sdk || ((track.width/16)*(coded_height/8))%2==0,
            "Unsupported CineForm 4:2:2 lowpass alignment in the pinned decoder.");
    packet.expect(Height,coded_height,"CineForm coded height differs from its padded sample entry height.");
    if (facts.sdk) {
        packet.value(FrameNumber);
        packet.expect(Precision,depth,"CineForm precision differs from its encoded pixel format.");
        packet.expect(DisplayHeight,track.height,"CineForm display height differs from its sample entry.");
        packet.value(Version); // Of the encoder. Applications update it without changing the format.
        facts.sdk_quality=packet.value(QualityLow);
        facts.sdk_quality|=uint32_t(packet.value(QualityHigh))<<16;
        require(packet.either(Prescale)==(rgb ? 0x2800 : 0x2000),"Unsupported CineForm prescale.");
        require(!packet.next_is(StereoChannels),"Unsupported CineForm stereo picture. Export one view.");
        if (packet.next_is(StereoChannelNumber))
            packet.expect(StereoChannelNumber,0,"Unsupported CineForm stereo picture. Export one view.");
        require(!packet.block(Block::Sample),"CineForm sample size differs from its packet.");
        while (packet.next_is(Metadata)) read_metadata(packet.take(4*size_t(packet.value(Metadata))),facts.look);
        packet.expect(InterlacedFlags,0,progressive);
        packet.expect(ProtectionFlags,0,"This CineForm picture is marked as protected.");
        packet.value(AspectX);
        packet.value(AspectY);
        // GoPro's encoder writes this tag for progressive picture only.
        require(packet.next_is(SampleFlags),progressive);
    } else {
        packet.expect(DisplayHeight,track.height,"CineForm display height differs from its sample entry.");
        packet.value(FrameNumber); // Writer counter, independent of MOV position after a splice.
        packet.expect(Precision,depth,"CineForm precision differs from its encoded pixel format.");
        packet.expect(Prescale,rgb ? 0x2800 : 0x2000);
        facts.ffmpeg_qualities=(1u<<13)-1;
    }
    packet.expect(SampleFlags,1,progressive);
    for (unsigned plane=0;plane<channels;++plane) {
        if (plane) {
            packet.expect(SampleType,3);
            packet.expect(ChannelNumber,uint16_t(plane));
        }
        // The SDK counts the start marker in the channel length. FFmpeg doesn't.
        if (!facts.sdk) packet.expect(Marker,0x1a4a);
        Cursor channel(packet.take(lengths[plane]));
        if (facts.sdk) channel.expect(Marker,0x1a4a);
        const Quantizers ffmpeg{&quantizers[rgb][plane%3],facts.ffmpeg_qualities};
        read_channel(channel,track.width>>(!rgb && plane!=0),coded_height,facts.sdk ? nullptr : &ffmpeg,callbacks);
    }
    packet.expect(facts.sdk ? FrameTrailer : GroupTrailer,0,"Invalid CineForm trailer.");
    require(packet.remaining.empty(),"Extra bytes after the CineForm trailer.");
    return {channels,depth,rgb ? PictureChroma::Rgb444 : PictureChroma::Yuv422,std::move(facts)};
}
}

void read_frames(const File& file,Track& track,const Callbacks& callbacks,hotsplice_phase phase) {
    const auto detailed=callbacks.has_details();
    if (detailed) callbacks.phase(phase);
    uint64_t scanned=0;
    // FFmpeg's encoder allocation is an upper bound for both writers.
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
            track.cineform=encoding.format;
        }
        require(track.picture.depth==encoding.depth && track.picture.chroma==encoding.chroma &&
                track.picture.alpha_mode==alpha && track.cineform==encoding.format,
                "CineForm pixel format, quality or color settings change between stored frames.");
        ++scanned;
        if (detailed) callbacks.update(phase,scanned,track.frames.size());
    }
    if (detailed && phase==HOTSPLICE_VERIFYING) callbacks.phase(phase);
    else callbacks.check();
}
}
