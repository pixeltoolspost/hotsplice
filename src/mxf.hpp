// SPDX-License-Identifier: GPL-3.0-only
#pragma once

#include "internal.hpp"
#include <memory>

namespace patch::mxf {

using UL = std::array<uint8_t,16>;

struct Unsupported : std::runtime_error {
    using std::runtime_error::runtime_error;
};
inline void supported(bool condition,const std::string& message) {
    if (!condition) throw Unsupported(message);
}

struct Elements {
    UL key;
    uint64_t count{};
};

struct Inventory {
    std::string_view pattern;
    UL pattern_ul{};
    std::vector<UL> containers;
    std::vector<Elements> elements;
    uint64_t run_in{}, partitions{}, index_segments{};
    bool rip{};
    std::string refusal;

    // These fields are populated only after the picture layout checks pass.
    std::string_view profile;
    UL coding_ul{};
    uint32_t width{}, height{}, depth{}, cid{};
    uint32_t rate{}, rate_den{}, picture_track_id{}, picture_track_number{}, body_sid{}, index_sid{};
    uint64_t timecode_start{}, frames{};
    uint16_t timecode_base{};
    const char* timecode_problem{}; // why timecode can't place or label a picture, if it can't
    bool drop_frame{}, constant_index{}, clip_wrapped{};
    uint64_t sounds{}, retained{}, unrecognized_metadata_sets{};
};

struct Klv {
    UL key;
    uint64_t start;
    Span value;
    uint64_t end() const { return value.offset+value.size; }
};

struct Partition {
    Klv pack;
    uint16_t major{},minor{};
    uint32_t kag{}, index_sid{}, body_sid{};
    uint64_t current{}, previous{}, footer{}, header_bytes{}, index_bytes{}, body_offset{};
    UL pattern{};
    std::vector<UL> containers;
};

// The essence part of one partition.
struct Section {
    size_t partition,first,last; // KLV indices
    uint32_t sid;
    uint64_t start,end,stream;   // file extent and offset of its first byte in the stream
};

struct Package {
    size_t first;     // index of the leading KLV
    uint64_t stream;  // offset in the essence stream
};

struct Sound {
    Track track;
    uint32_t number{};
    std::string retained_because; // empty when its samples can be replaced
};

// A sound track of an OP-Atom programme, stored in its own file beside the picture.
struct LinkedSound {
    Bytes package;       // file package UMID
    uint32_t track{};    // track ID in that package
    std::array<uint32_t,2> rate{};
    uint64_t duration{};
};

struct SoundAtom {
    Bytes programme;     // material package UMID, shared by every file of the clip
    LinkedSound sound;
    PcmFormat pcm;
};

// One checked MXF programme: its pictures, sound and clock, and the KLV layout
// the writer must reproduce.
struct Document {
    Inventory facts;
    std::vector<Klv> klvs;
    std::vector<Partition> partitions;
    std::vector<Section> sections;
    std::vector<UL> elements;      // element order in every content package
    std::vector<Package> packages;
    std::vector<Span> pictures;    // empty after video.frames takes them
    Track video,clock;
    std::vector<Sound> sounds;     // programme track order
    std::vector<Track> retained;
    std::vector<LinkedSound> linked;
    Bytes programme;               // material package UMID
    uint64_t stream_bytes{},timecode_frames{};
    uint32_t timecode{},body_sid{},index_sid{};
    uint64_t clip_padding{}; // zeros after the last picture of a clip
    bool clip_wrapped{},constant_index{},trailing_entry{},scan_label_differs{},avid_labels{},source_clock{},has_object_directory{},has_peak_envelope{};
    bool aligned{},has_fill{};
};

// A run of the new file: either a span of an input or bytes built for it.
struct Copy {
    const File* file{};
    Span source{};
    Bytes built;
    uint64_t zeros{};
    uint64_t size() const { return file ? source.size : built.size()+zeros; }
};

struct Layout {
    std::vector<Copy> copies;
    uint64_t size{};
};

bool detects(const File& file);
Inventory read(const File& file,const Callbacks& callbacks);
// Throws unless the file is one complete, clip-wrapped PCM track.
SoundAtom read_sound_atom(const File& file,const Callbacks& callbacks);
std::shared_ptr<Document> read_document(const File& file,const Callbacks& callbacks,hotsplice_phase phase);
bool is_fill(const UL& key);
bool is_picture(const UL& key);
bool is_partition(const UL& key);
bool is_index(const UL& key);
bool is_random_index(const UL& key);
Layout plan_layout(const Movie& master,const Movie& donor,Range range);
std::string hex(const UL& label);

}
