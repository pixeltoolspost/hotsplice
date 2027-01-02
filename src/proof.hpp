// SPDX-License-Identifier: GPL-3.0-only
// A second reading of the finished file. It takes only the files and the requested edits, parses the
// sample tables again and never sees the writer's copy map, chunk list or resolved ranges.
#pragma once
#include "internal.hpp"
#include <optional>

namespace patch {
// Displayed frames, exclusive end.
struct PictureRequest {
    const File* donor;
    Range displayed;
};

// One destination channel. Tracks and channels count from zero in file order.
// Sample positions are displayed samples with an exclusive end.
struct SoundRequest {
    const File* donor;
    unsigned track,channel,donor_track,donor_channel;
    uint64_t first,end,donor_first,fade_in,fade_out;
};

// The stored picture ranges, worked out from the edit lists. The FFmpeg comparison uses these
// so that it need not trust the writer's.
std::vector<Range> stored_pictures(const File& master,const std::vector<PictureRequest>& pictures,const Callbacks& callbacks);

// Checks that a picture repair holds only indexed samples, that a sound repair moved nothing, and that
// every sound, timecode and other retained sample has its intended value. FFmpeg compares the pictures.
void prove_output(const File& master,const File& output,bool new_pictures,
                  const std::vector<SoundRequest>& sounds,const Callbacks& callbacks);

// For pictures that depend on each other. Reads the time, sync and dependency tables again and proves that each
// replaced run is closed at both ends, starts at a real keyframe and is shown in its own order at the master's times.
// The header lengths have to be the master's, or the ones that the frame table gives.
void prove_hevc_join(const File& master,const File& output,const std::vector<PictureRequest>& pictures,const Callbacks& callbacks);
void prove_coded_pictures(const File& master,const File& output,const std::vector<PictureRequest>& pictures,const Callbacks& callbacks);

#ifdef HOTSPLICE_MXF_WRITE
// Checks every sample of the edited MXF tracks against the request and the fix's own file. Offsets are verify_mxf's to check.
void prove_mxf_sound(const File& master,const File& output,const std::vector<SoundRequest>& sounds,const Callbacks& callbacks);
#endif

struct BoxExtent {
    std::string type;
    uint64_t offset;
    uint64_t size;
    uint64_t header;
    uint64_t body() const { return offset+header; }
    uint64_t end() const { return offset+size; }
};
uint64_t big_endian(const uint8_t* bytes,size_t count);
BoxExtent next_box(const File& file,uint64_t offset,uint64_t limit,bool top_level=false);
std::optional<BoxExtent> find_box(const File& file,uint64_t begin,uint64_t end,
                                  std::string_view type,const Callbacks& callbacks,bool top_level=false);
// Where a tkhd, mdhd or one-entry elst keeps its length.
Span length_field(const File& file,const BoxExtent& header);
void same_bytes(const File& master,uint64_t source,const File& output,uint64_t candidate,
                uint64_t count,const Callbacks& callbacks,std::string_view detail);
}
