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

struct BroadcastPart {
    uint64_t first{}, end{};
    uint16_t number{}, total{};
};

struct Broadcast {
    std::vector<UL> specification_ids;
    std::string_view label;
    std::string shim;
    std::optional<uint8_t> pse, loudness;
    std::vector<BroadcastPart> parts;
    bool core{}, dpp{};
};

struct Inventory {
    std::string_view pattern;
    UL pattern_ul{};
    std::vector<UL> containers;
    std::vector<Elements> elements;
    uint64_t run_in{}, partitions{}, index_segments{};
    bool rip{};
    std::string refusal;
    Broadcast broadcast;

    // These fields are populated only after the picture layout checks pass.
    std::string_view profile;
    UL coding_ul{};
    uint32_t width{}, height{}, depth{}, cid{};
    uint16_t picture_transfer_characteristic{}; // recognized H.273 code, or zero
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
    std::vector<std::array<uint8_t,3>> seeks; // the start of each index entry: display offset, keyframe offset and flags
    Track video,clock;
    std::vector<Sound> sounds;     // programme track order
    std::vector<Track> retained;
    std::vector<LinkedSound> linked;
    Bytes programme;               // material package UMID
    uint64_t stream_bytes{},timecode_frames{};
    uint32_t timecode{},body_sid{},index_sid{};
    unsigned d10{}; // ST 386 mapping variant, or zero
    uint64_t clip_padding{}; // zeros after the last picture of a clip
    bool clip_wrapped{},constant_index{},trailing_entry{},scan_label_differs{},avid_labels{},source_clock{},has_object_directory{},has_peak_envelope{};
    bool aligned{},has_fill{};
    bool opaque_picture{}; // The audio path checked placement and length without reading picture payloads.
};

// A run of the new file: either a span of an input or bytes built for it.
struct Copy {
    const File* file{};
    Span source{};
    Bytes built{};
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
std::shared_ptr<Document> read_document(const File& file,const Callbacks& callbacks,hotsplice_phase phase,bool audio_master);
bool is_fill(const UL& key);
bool is_picture(const UL& key);
bool is_partition(const UL& key);
bool is_index(const UL& key);
bool is_random_index(const UL& key);
// A player that reads one section alone needs it to start with a whole picture where the master's does.
void check_section_starts(const Movie& master,std::span<const PictureEdit> edits);
// Picture fixes in stored order.
// Refuses pictures that this master's layout can't take. True when the file has to be laid out again.
bool check_layout(const Movie& master,std::span<const PictureEdit> edits);
std::vector<uint64_t> pse_offsets(const Movie& master);
Layout plan_layout(const Movie& master,std::span<const PictureEdit> edits,std::span<const uint64_t> pse={});
std::string hex(const UL& label);
std::string descriptor_difference(const Bytes& master,const Bytes& fix);

}
