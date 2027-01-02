// SPDX-License-Identifier: GPL-3.0-only
#include "picture_check.hpp"
#include "codecs/h26x.hpp"
#include "engine.hpp"

#include <CoreMedia/CoreMedia.h>
#include <VideoToolbox/VideoToolbox.h>
#include <algorithm>
#include <mutex>
#include <sys/sysctl.h>

namespace patch {
namespace {
template<class Ref>
class Owned {
public:
    Owned() = default;
    explicit Owned(Ref value) : value_(value) {}
    ~Owned() { if (value_) CFRelease(value_); }
    Owned(const Owned&) = delete;
    Owned& operator=(const Owned&) = delete;
    Ref get() const { return value_; }
    Ref* out() { return &value_; }
private:
    Ref value_{};
};

void apple_ok(OSStatus status,const char* step) {
    require(status==noErr,std::string(step)+" failed with status "+std::to_string(status)+".");
}

// Ask for the depth, sampling and range that the file already has. Any conversion could hide a difference.
OSType pixel_format(const Track& video) {
    const auto& facts=video.picture;
    const bool full=video.coded->syntax.full_range;
    require(facts.depth==8 || facts.depth==10,"It doesn't return "+std::to_string(facts.depth)+"-bit pictures unchanged. Use FFmpeg for this master.");
    const bool deep=facts.depth==10;
    if (facts.chroma==PictureChroma::Yuv420)
        return deep ? (full ? kCVPixelFormatType_420YpCbCr10BiPlanarFullRange : kCVPixelFormatType_420YpCbCr10BiPlanarVideoRange)
                    : (full ? kCVPixelFormatType_420YpCbCr8BiPlanarFullRange : kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange);
    if (facts.is_444())
        return deep ? (full ? kCVPixelFormatType_444YpCbCr10BiPlanarFullRange : kCVPixelFormatType_444YpCbCr10BiPlanarVideoRange)
                    : (full ? kCVPixelFormatType_444YpCbCr8BiPlanarFullRange : kCVPixelFormatType_444YpCbCr8BiPlanarVideoRange);
    return deep ? (full ? kCVPixelFormatType_422YpCbCr10BiPlanarFullRange : kCVPixelFormatType_422YpCbCr10BiPlanarVideoRange)
                : (full ? kCVPixelFormatType_422YpCbCr8BiPlanarFullRange : kCVPixelFormatType_422YpCbCr8BiPlanarVideoRange);
}

struct Results {
    std::mutex guard;
    std::vector<std::string> hashes;
    std::string problem;
    OSType wanted{};
    size_t bytes_per_sample{};

    void fail(const std::string& reason) {
        const std::lock_guard lock(guard);
        if (problem.empty()) problem=reason;
    }

    static void receive(void* self,void*,OSStatus status,VTDecodeInfoFlags flags,CVImageBufferRef image,CMTime time,CMTime) {
        auto& results=*static_cast<Results*>(self);
        try {
            const auto picture="Picture "+std::to_string(time.value);
            if (status!=noErr) return results.fail(picture+" failed with status "+std::to_string(status)+".");
            if (!image || flags&kVTDecodeInfo_FrameDropped) return results.fail(picture+" was dropped.");
            if (CVPixelBufferGetPixelFormatType(image)!=results.wanted) return results.fail(picture+" came back in another format.");
            auto hash=results.hash(image);
            const std::lock_guard lock(results.guard);
            if (time.value<0 || size_t(time.value)>=results.hashes.size() || !results.hashes[size_t(time.value)].empty()) {
                if (results.problem.empty()) results.problem=picture+" came back twice or out of place.";
            } else results.hashes[size_t(time.value)]=std::move(hash);
        } catch (const std::exception& error) {
            results.fail(error.what());
        }
    }

    std::string hash(CVPixelBufferRef image) const {
        apple_ok(CVPixelBufferLockBaseAddress(image,kCVPixelBufferLock_ReadOnly),"Reading a decoded picture");
        struct Unlock { CVPixelBufferRef image; ~Unlock() { CVPixelBufferUnlockBaseAddress(image,kCVPixelBufferLock_ReadOnly); } } unlock{image};
        const auto planes=CVPixelBufferGetPlaneCount(image);
        require(planes==2,"A decoded picture has an unexpected layout.");
        platform::Sha256 digest;
        for (size_t plane=0;plane<planes;++plane) {
            const auto* row=static_cast<const uint8_t*>(CVPixelBufferGetBaseAddressOfPlane(image,plane));
            const auto stride=CVPixelBufferGetBytesPerRowOfPlane(image,plane);
            // The second plane holds two color samples side by side.
            const auto width=CVPixelBufferGetWidthOfPlane(image,plane)*bytes_per_sample*(plane ? 2 : 1);
            require(row && width && width<=stride,"A decoded picture has an unexpected layout.");
            for (size_t y=0;y<CVPixelBufferGetHeightOfPlane(image,plane);++y,row+=stride) digest.update(row,width);
        }
        const auto bytes=digest.finish();
        return {bytes.begin(),bytes.end()};
    }
};

Owned<CFDictionaryRef>& fill(Owned<CFDictionaryRef>& target,CFStringRef key,CFTypeRef value) {
    const void* keys[]{key};
    const void* values[]{value};
    *target.out()=CFDictionaryCreate(nullptr,keys,values,1,&kCFTypeDictionaryKeyCallBacks,&kCFTypeDictionaryValueCallBacks);
    require(target.get(),"Core Foundation ran out of memory.");
    return target;
}

void describe(const Track& video,Owned<CMVideoFormatDescriptionRef>& format) {
    const bool h264=video.codec=="avc1";
    const auto header=std::ranges::find(video.video_extensions,h264 ? "avcC" : "hvcC",&Atom::type);
    require(header!=video.video_extensions.end(),"The picture settings are missing.");
    const Owned<CFDataRef> data(CFDataCreate(nullptr,header->data.data(),CFIndex(header->data.size())));
    require(data.get(),"Core Foundation ran out of memory.");
    Owned<CFDictionaryRef> atoms,extensions;
    fill(atoms,h264 ? CFSTR("avcC") : CFSTR("hvcC"),data.get());
    fill(extensions,kCMFormatDescriptionExtension_SampleDescriptionExtensionAtoms,atoms.get());
    apple_ok(CMVideoFormatDescriptionCreate(nullptr,h264 ? kCMVideoCodecType_H264 : kCMVideoCodecType_HEVC,video.width,video.height,
                                            extensions.get(),format.out()),"Reading the picture settings");
}

class Session {
public:
    Session(CMVideoFormatDescriptionRef format,Results& results) {
        const auto wanted=int32_t(results.wanted);
        const Owned<CFNumberRef> number(CFNumberCreate(nullptr,kCFNumberSInt32Type,&wanted));
        Owned<CFDictionaryRef> attributes;
        fill(attributes,kCVPixelBufferPixelFormatTypeKey,number.get());
        const VTDecompressionOutputCallbackRecord callback{Results::receive,&results};
        apple_ok(VTDecompressionSessionCreate(nullptr,format,nullptr,attributes.get(),&callback,&session_),"Opening this kind of picture");
    }
    ~Session() {
        VTDecompressionSessionWaitForAsynchronousFrames(session_);
        VTDecompressionSessionInvalidate(session_);
        CFRelease(session_);
    }
    Session(const Session&) = delete;
    Session& operator=(const Session&) = delete;
    VTDecompressionSessionRef get() const { return session_; }
private:
    VTDecompressionSessionRef session_{};
};
}

std::string apple_decoder_version() {
    char text[64]{};
    size_t size=sizeof text-1;
    return sysctlbyname("kern.osproductversion",text,&size,nullptr,0)==0 ? "macOS "+std::string(text) : "macOS";
}

std::vector<std::string> apple_picture_hashes(const Movie& movie,bool first_only,const Callbacks& callbacks,
                                              uint64_t done,uint64_t total) {
    const auto& video=movie.tracks[Video];
    const auto& shown=video.coded->shown;
    const uint32_t count=first_only ? 1 : video.samples;
    Results results;
    results.hashes.resize(video.samples);
    results.wanted=pixel_format(video);
    results.bytes_per_sample=video.picture.depth>8 ? 2 : 1;
    Owned<CMVideoFormatDescriptionRef> format;
    describe(video,format);
    const auto stopped=[&] {
        const std::lock_guard lock(results.guard);
        return !results.problem.empty();
    };
    {
        const Session session(format.get(),results);
        for (uint32_t index=0;index<count && !stopped();++index) {
            callbacks.check();
            const auto span=video.frames[index];
            Owned<CMBlockBufferRef> block;
            apple_ok(CMBlockBufferCreateWithMemoryBlock(nullptr,nullptr,size_t(span.size),nullptr,nullptr,0,size_t(span.size),
                                                        kCMBlockBufferAssureMemoryNowFlag,block.out()),"Preparing a picture");
            char* memory=nullptr;
            apple_ok(CMBlockBufferGetDataPointer(block.get(),0,nullptr,nullptr,&memory),"Preparing a picture");
            movie.file.read(span.offset,reinterpret_cast<uint8_t*>(memory),size_t(span.size));
            // The time carries the display position, so each picture can be put back in order.
            const CMSampleTimingInfo timing{kCMTimeInvalid,CMTimeMake(shown[index],1),kCMTimeInvalid};
            const auto size=size_t(span.size);
            Owned<CMSampleBufferRef> sample;
            apple_ok(CMSampleBufferCreateReady(nullptr,block.get(),format.get(),1,1,&timing,1,&size,sample.out()),"Preparing a picture");
            apple_ok(VTDecompressionSessionDecodeFrame(session.get(),sample.get(),kVTDecodeFrame_EnableAsynchronousDecompression,
                                                       nullptr,nullptr),"Decoding a picture");
            if (index%32==31) apple_ok(VTDecompressionSessionWaitForAsynchronousFrames(session.get()),"Decoding a picture");
            if (total) callbacks.update(HOTSPLICE_VERIFYING,std::min<uint64_t>(done+index+1,total),total);
        }
    }
    require(results.problem.empty(),results.problem);
    auto hashes=std::move(results.hashes);
    if (first_only) return {hashes[shown[0]]};
    hashes.erase(hashes.begin(),hashes.begin()+video.first_visible_sample());
    require(std::ranges::none_of(hashes,[](const std::string& hash) { return hash.empty(); }),"It didn't return every picture.");
    return hashes;
}
}
