// SPDX-License-Identifier: GPL-3.0-only
// H.264 and H.265 pictures in MOV and MP4, and what they share with the MPEG-2 pictures of an MXF. Most of them are
// built from other pictures, so a repair can only swap whole groups. Nothing here decodes a picture. It reads enough of each one to prove where one run of
// pictures can take another's place, and refuses every file and range that it can't prove.
#pragma once

#include "../internal.hpp"
#include "mpeg2.hpp"
#include <optional>

namespace patch::h26x {
// What a picture carries beside its coded slices.
enum Carried : uint8_t {
    BroadcastData=1, // captions and other registered broadcast messages
    PictureClock=2, // a timecode inside the picture
    BufferTiming=4, // removal times that count from earlier pictures
    BufferStart=8,
    Unrecognized=16,
};

// The earlier pictures that an H.265 picture keeps for itself or for later ones, by distance in display order.
struct ReferenceSet {
    struct Entry { int64_t distance; bool used; bool operator==(const Entry&) const = default; };
    std::vector<Entry> before,after;
    bool operator==(const ReferenceSet&) const = default;
};

// H.265 labels the pictures around a keyframe. A decoder skips some of them, depending on the keyframe.
enum class Role : uint8_t { Ordinary, Leading, SkippedLeading, OpenKeyframe, LoneKeyframe, Keyframe };

struct CodedPicture {
    Role role{};
    bool restart{}; // decoding can begin here and nothing later reaches back past it
    bool entry{}; // a player can jump here: nothing shown from this picture on needs an earlier one. Not always a cut.
    bool discards_earlier{}; // tells a decoder to drop earlier pictures that it hasn't shown yet
    bool delimited{}; // begins with a unit that can't belong to the picture before
    uint8_t carried{},unit_type{};
    uint16_t restart_id{};
    uint16_t display_settings{}; // index into Stream::display_settings
    // The coded display order, before the counters that wrap are resolved.
    bool reference{}; // later pictures count their order from this one
    uint32_t frame_number{},order_low{};
    int32_t bottom{};
    uint32_t references{}; // index into Stream::reference_sets
    bool settings{}; // AVC-Intra: holds the decoder settings, so a player can start here without the file header
    // MPEG-2 only.
    char type{}; // I, P or B
    bool starts_group{};
    bool broken{}; // some of its group was made from pictures that are gone
};

// A stream can say that its sequence ends, that the stream ends, or both in that order. Nothing may follow either one.
enum class Ending : uint8_t { None, Sequence, Stream };

struct SliceStarts {
    std::vector<uint32_t> starts;
    size_t picture_set{};
    unsigned structure{}; // frame, top field or bottom field
    bool comparable=true;

    void add(uint32_t start,size_t set) {
        if (starts.empty()) picture_set=set;
        if (set!=picture_set || starts.size()>=4096 || (!starts.empty() && start<=starts.back()))
            comparable=false;
        if (comparable) starts.push_back(start);
    }
};

struct PictureDetails {
    Bytes display_settings;
    ReferenceSet references;
    SliceStarts slices;
    Ending ending{}; // the stream ends after this picture
};

struct Syntax {
    std::string_view name{"H.264"};
    unsigned length_bytes{};
    std::vector<Bytes> parameter_sets;
    Bytes decoder_settings; // everything in the file header that a decoder acts on
    // The one sequence parameter set.
    unsigned profile{},level{},references{},frame_number_bits{},order_type{},order_bits{},reordered{},address_bits{};
    bool buffer_model{},picture_structure{},cabac{},high_tier{},full_range{};
    unsigned constraint_flags{},color_primaries{2},transfer_characteristics{2},matrix_coefficients{2};
    uint32_t coded_width{},coded_height{},sequence_id{},tick_units{},time_scale{};
    bool video_signal{},fixed_frame_rate{};
    struct PictureSet { unsigned id; bool bottom_order,redundant,dependent_slices,output_flag; unsigned extra_bits; };
    std::vector<PictureSet> picture_sets;
    std::vector<ReferenceSet> reference_sets;
    bool long_term{},listed_long_term{};
    bool fields{}; // pictures can be interlaced
    bool reversible{}; // JPEG 2000 with the wavelet that lossless pictures need
};

struct OpenCut {
    uint32_t key, after_leading, resume;
};

struct Stream {
    Syntax syntax;
    std::vector<CodedPicture> pictures; // in stored order
    std::vector<uint32_t> shown; // display position of each stored picture, counting hidden ones
    std::vector<uint32_t> wrong_entries; // listed as keyframes, though a player can't jump there
    std::vector<uint32_t> cuts; // stored positions where a run can start. The end of the file is one too.
    std::vector<OpenCut> open_cuts; // proven HEVC boundaries, in storage order
    std::vector<uint32_t> ends; // where the run before can end. Every cut is one, and so is every open MPEG-2 group.
    std::vector<uint32_t> missing_slices; // likely incomplete pictures, checked only when used by a repair
    // HDR and orientation messages, as one byte string for each combination found.
    std::vector<Bytes> display_settings{Bytes{}};
    std::vector<ReferenceSet> reference_sets{ReferenceSet{}};
    bool has_bla{}; // an H.265 restart that resets the high part of the picture order count
    bool ended{}; // the last picture also says that the stream ends
    bool buffer_timing{}; // some picture carries broadcast buffer timing
    mpeg2::Limits group_limits;
    std::vector<mpeg2::StoredClock> clocks; // one for each stored picture. Empty when no picture has one.
    uint32_t rate_code{}; // MPEG-2's number for the frame rate
    uint64_t bits_per_second{},buffer_bits{}; // what an MPEG-2 player has to handle
    std::vector<double> held; // what its buffer holds after each picture. Empty when the file breaks its own limits.

    // The sample tables.
    std::vector<int64_t> offsets; // display time minus decode time
    std::vector<bool> sync;
    Bytes dependencies;
    Bytes sync_types; // zero for samples outside the HEVC sync group
    int64_t first_time{};
    std::optional<std::pair<int64_t,int64_t>> offset_limits;
    bool has_offsets{},signed_offsets{},has_sync{};
};

struct Sample {
    const Movie* source;
    uint32_t index;
    bool retag;
};

struct Timing {
    std::vector<int64_t> offsets;
    std::vector<bool> sync;
    Bytes dependencies, sync_types;
};

bool recognizes(std::string_view sample_entry);
void read_description(Track& track);
// Reads the display order, sync and dependency tables, then counts the edit list from the first picture.
void read_tables(const Atom& table,Track& track,bool quicktime);
void read_pictures(const File& file,Track& track,const Callbacks& callbacks,hotsplice_phase phase);

// Names the first setting that keeps the coded pictures from working together.
void check_compatible(const Track& master,const Track& fix);
bool can_start(const Track& track,uint64_t stored);
bool can_end(const Track& track,uint64_t stored);
// Everything beyond the cut points that would make a replacement wrong. Requires cuts at every edge.
void check_replacement(const Track& master,const Track& fix,Range stored);
// Pictures that stay keep their entries in the keyframe table. Takes every picture fix, in stored order, or none for a sound fix.
void check_kept(const Track& master,std::span<const PictureEdit> edits);
// Fixes in stored order. Two that touch each other also have to work together.
void check_joins(std::span<const PictureEdit> edits);
Timing plan_timing(const Track& master,std::span<const PictureEdit> edits);
void check_whole_hevc_order(const Track& master,std::span<const PictureEdit> edits);
bool partial_join(const Track& master,std::span<const PictureEdit> edits);
std::vector<Sample> join_pictures(const Movie& master,std::span<const PictureEdit> edits);
Timing join_timing(const Track& master,std::span<const PictureEdit> edits,std::span<const Sample> pictures);
std::vector<uint64_t> hevc_splice_headers(const File& file,Span sample,unsigned length_bytes);
void write_timing(std::vector<Atom>& table,const Track& master,const Timing& timing);

// AVC-Intra pictures in MXF. Each one stands alone, and brings its settings with it instead of using a file header.
std::shared_ptr<Stream> read_avc_intra(const File& file,Track& track,std::string_view name,const Callbacks& callbacks,hotsplice_phase phase);
// Where a picture of the master holds its decoder settings, the new one has to hold them too.
void check_intra_settings(const Track& master,std::span<const PictureEdit> edits);

void read_h264_configuration(const Bytes& record,Syntax& syntax,PictureFacts& facts);
CodedPicture read_h264_picture(const File& file,Span sample,const Syntax& syntax,PictureDetails& details);
void read_hevc_configuration(const Bytes& record,Syntax& syntax,PictureFacts& facts);
CodedPicture read_hevc_picture(const File& file,Span sample,const Syntax& syntax,PictureDetails& details);
}
