// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include <span>
#include <array>
#include <atomic>
#include <cstdint>
#include <memory>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>
#include <utility>
#include "codecs/picture.hpp"
#include "hotsplice.h"
#include "pcm.hpp"
#include "platform.hpp"

namespace patch {
struct Callbacks;
struct SoundChange;
namespace mxf { struct Document; }
namespace h26x { struct Stream; struct Timing; }
using Bytes = std::vector<uint8_t>;
void require(bool condition, std::string_view detail);

class File {
public:
    explicit File(const std::string& path);
    explicit File(platform::Handle owned_fd);
    ~File();
    File(const File&) = delete;
    File& operator=(const File&) = delete;
    platform::Handle fd;
    platform::FileInfo initial{};
    std::filesystem::path path; // Empty for a file opened by handle.
    mutable std::atomic<uint64_t> read_bytes{};
    uint64_t size() const;
    void read(uint64_t offset, uint8_t* dest, size_t count) const;
    Bytes read(uint64_t offset, size_t count) const;
    // Confirm both the open file snapshot and the identity reached by its original path.
    void unchanged() const;
    std::string identity(const Callbacks& callbacks) const;
};

struct Atom {
    std::string type;
    Bytes data;
    std::vector<Atom> children;
    bool zero_terminated{};
    bool extended_size{};
    Atom& one(std::string_view name);
    Bytes encode() const;
};

uint32_t u32(const Bytes& bytes, size_t at);
void append32(Bytes& bytes, uint32_t value);
void append64(Bytes& bytes, uint64_t value);

struct Span { uint64_t offset, size; };
struct Chunk { Span bytes; uint32_t first, count; };
enum TrackIndex { Video, Audio, Timecode, Opaque };
enum class MovieUse { Picture, AudioMaster, AudioDonor, Inspect };
// What a CineForm fix must share with its master, beyond the picture format.
struct CineformFormat {
    // GoPro's encoder is inside Resolve, Adobe apps and GoPro's own. False for FFmpeg's encoder.
    bool sdk{};
    uint16_t ffmpeg_qualities{}; // every FFmpeg quality whose quantizers fit
    uint32_t sdk_quality{};
    uint16_t color_space{};
    Bytes look; // stored settings that change how a decoder shows the picture
    bool operator==(const CineformFormat&) const = default;
};
struct Track {
    TrackIndex kind{};
    uint32_t id{}, scale{}, delta{}, samples{};
    uint64_t duration{}, display_duration{};
    uint64_t media_start{}, edit_duration{};
    uint64_t overstated{}; // ticks the media header declares beyond the stored samples. Movie accepts one known fault.
    uint32_t display_width{}, display_height{};
    uint16_t width{}, height{};
    uint8_t field_type{}, alpha_mode{}, nominal_fps{};
    PcmFormat pcm;
    bool audio_handler{};
    bool d10_aes3{},d10_status{};
    uint8_t d10_uneditable{}; // Active slots with invalid samples, non-PCM status or unproven parity/word length.
    unsigned stored_audio_frame_bytes() const { return d10_aes3 ? 32 : pcm.frame_bytes(); }
    bool media_edit{};
    PictureFacts picture;
    uint8_t dnx_range{};
    std::array<uint32_t,2> dnx_pixel_aspect{1,1};
    uint16_t dnx_ares_width{}; // Resolve 720p 100 label, separate from the coded and sample-entry widths
    // Set when the MOV declares another depth than every VC-3 coding unit carries.
    uint8_t dnx_container_depth{};
    std::array<uint8_t,5> prores_format{};
    uint16_t prores_flag_nibbles{};
    CineformFormat cineform;
    bool drop_frame{};
    uint32_t timecode_delta{};
    std::string codec;
    std::string_view wrapper; // empty for QuickTime and MP4
    bool mp4{};
    std::shared_ptr<const h26x::Stream> coded; // set when pictures can depend on each other
    std::string handler_name;
    Bytes description;
    std::vector<Atom> video_extensions;
    std::vector<Atom> apertures;
    std::vector<Chunk> chunks;
    std::vector<Span> frames;
    uint32_t first_visible_sample() const { return delta ? uint32_t(media_start/delta) : 0; }
    uint32_t visible_samples() const { return samples-first_visible_sample(); }
};

struct Movie {
    const File& file;
    Atom metadata;
    Bytes ftyp;
    Bytes file_meta;
    Bytes xmp; // Adobe's descriptive text, which an MP4 keeps in its own top-level box
    std::vector<Track> tracks=std::vector<Track>(3);
    std::vector<size_t> track_order;
    uint32_t timecode{}, movie_scale{};
    uint64_t timecode_frames{};
    bool linked_timecode{};
    const char* timecode_problem{}; // why an MXF's timecode can't place or label a frame, if it can't
    bool faststart{};
    std::shared_ptr<const mxf::Document> mxf; // set for an MXF programme
    Movie(const File& input,const Callbacks& callbacks,MovieUse use=MovieUse::Picture,
          hotsplice_phase phase=HOTSPLICE_PREPARING);
    Atom mapped_metadata(const std::vector<std::vector<uint64_t>>& offsets,
                         const std::vector<uint32_t>& video_sizes,const h26x::Timing* timing=nullptr) const;
#ifdef HOTSPLICE_MXF_WRITE
private:
    void load_mxf(const Callbacks& callbacks,hotsplice_phase phase,MovieUse use);
#endif
};

struct CompatibilityFailure : std::runtime_error {
    const char* code;
    CompatibilityFailure(const char* code,const std::string& message) : std::runtime_error(message),code(code) {}
};

// The fix's color or HDR settings differ. The message names the export setting to change.
struct ColorMismatch : CompatibilityFailure {
    explicit ColorMismatch(const std::string& message) : CompatibilityFailure("picture_metadata_mismatch",message) {}
};

// Plain names for the HDR10 values in mdcv and clli atoms that parsing has already checked for size.
std::string color_code_name(size_t setting,unsigned code);
std::string picture_profile(const Track& video);
std::string container_name(const Track& video);
std::string mastering_display_name(const Atom& mdcv);
std::string light_level_name(const Atom& clli);

using ClipTags = std::vector<std::pair<std::string_view,std::string>>;
// Text for a terminal. Replaces control and direction marks that could fake another line.
std::string terminal_text(const std::string& text);
ClipTags clip_tags(const Movie& movie);
bool is_numeric_color(const Bytes& data);
void check_video_compatibility(const Movie& master,const Movie& donor);
// The same check on a person's fix. A refusal names each setting that differs and how to change it.
void check_fix_matches(const Movie& master,const Movie& fix);
inline constexpr char match_guide[]="https://github.com/pixeltoolspost/hotsplice/blob/main/docs/MATCH-YOUR-EXPORT.md";
// New dependent pictures bring their own display times, so those tables may hold other values.
void verify_mov_identity(const File& master,const File& output,const Callbacks& callbacks,bool new_picture_times=false);
bool matches_picture_clock(const Track& video,const Track& timecode);

struct Range {
    uint64_t first, end, donor_first;
    bool uses_donor(uint64_t frame) const { return frame >= first && frame < end; }
};

struct DecodeWindow {
    uint64_t first,end;
};

struct PictureEdit {
    const Movie* donor;
    Range stored, displayed;
};
void independent_verify_many(const Movie& master,const Movie& output,std::span<const PictureEdit> edits,
                             std::span<const DecodeWindow> decode,const Callbacks& callbacks);
void independent_verify_display_many(const Movie& master,const Movie& output,std::span<const PictureEdit> edits,
                                     const Callbacks& callbacks);

void independent_verify(const Movie& master,const Movie& output,const PictureEdit& edit,
                        DecodeWindow decode,const Callbacks& callbacks);
void independent_verify_display(const Movie& master,const Movie& donor,const Movie& output,
                                Range requested,const Callbacks& callbacks);
#ifdef HOTSPLICE_MXF_WRITE
// Compares every MXF stream packet by packet. Sound changes name the only samples that may differ.
void independent_verify_mxf(const Movie& master,const Movie& output,std::span<const PictureEdit> edits,std::span<const DecodeWindow> decode,
                            const std::vector<SoundChange>& sounds,const Callbacks& callbacks);
#endif
void independent_verify_picture(const Movie& master,const Movie& output,bool full_decode,const Callbacks& callbacks);
}
