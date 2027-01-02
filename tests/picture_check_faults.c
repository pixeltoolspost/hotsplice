// SPDX-License-Identifier: GPL-3.0-only
// Makes Apple's decoder go wrong at one picture. DECODER_FAULT_AT counts the pictures handed to it from 1.
#include <VideoToolbox/VideoToolbox.h>
#include <stdlib.h>
#include <string.h>

static OSStatus decode(VTDecompressionSessionRef session, CMSampleBufferRef sample, VTDecodeFrameFlags flags, void *user,
                       VTDecodeInfoFlags *info) {
    static long count;
    static CMSampleBufferRef first;
    const char *fault = getenv("DECODER_FAULT"), *at = getenv("DECODER_FAULT_AT");
    const long wanted = at ? atol(at) : 0;
    ++count;
    if (count == wanted && fault && !strcmp(fault, "skip")) return noErr;
    if (count == wanted && fault && !strcmp(fault, "error")) return kVTVideoDecoderBadDataErr;
    if (count == wanted && fault && !strcmp(fault, "picture") && first) {
        // The right place in the order, with the keyframe before it as the picture.
        CMSampleTimingInfo timing;
        CMSampleBufferRef wrong = NULL;
        CMSampleBufferGetSampleTimingInfo(sample, 0, &timing);
        CMSampleBufferCreateCopyWithNewTiming(NULL, first, 1, &timing, &wrong);
        OSStatus status = VTDecompressionSessionDecodeFrame(session, wrong, flags, user, info);
        CFRelease(wrong);
        return status;
    }
    if (count == wanted - 1) first = (CMSampleBufferRef)CFRetain(sample);
    return VTDecompressionSessionDecodeFrame(session, sample, flags, user, info);
}

__attribute__((used, section("__DATA,__interpose"))) static const struct { const void *ours, *theirs; } pair = {
    (const void *)decode, (const void *)VTDecompressionSessionDecodeFrame};
