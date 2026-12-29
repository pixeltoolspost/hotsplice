// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include <array>
#include <atomic>
#include <cstdint>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>
#include "pcm.hpp"
#include "platform.hpp"

namespace patch {
struct Callbacks;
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
    mutable std::atomic<uint64_t> read_bytes{};
    uint64_t size() const;
    void read(uint64_t offset, uint8_t* dest, size_t count) const;
    Bytes read(uint64_t offset, size_t count) const;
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
enum class MovieUse { Picture, AudioDonor, Inspect };
struct Track {
    TrackIndex kind{};
    uint32_t id{}, scale{}, delta{}, samples{};
    uint64_t duration{}, display_duration{};
    uint64_t media_start{};
    uint32_t display_width{}, display_height{};
    uint16_t width{}, height{};
    uint8_t field_type{}, alpha_mode{}, nominal_fps{};
    PcmFormat pcm;
    bool audio_handler{};
    bool media_edit{};
    bool prores_444{};
    std::array<uint8_t,5> prores_format{};
    uint16_t prores_flag_nibbles{};
    bool drop_frame{};
    uint32_t timecode_delta{};
    std::string codec;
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
    std::vector<Track> tracks=std::vector<Track>(3);
    std::vector<size_t> track_order;
    uint32_t timecode{}, movie_scale{};
    uint64_t timecode_frames{};
    bool linked_timecode{};
    bool faststart{};
    explicit Movie(const File& input,MovieUse use=MovieUse::Picture);
    Atom mapped_metadata(const std::vector<std::vector<uint64_t>>& offsets,
                         const std::vector<uint32_t>& video_sizes) const;
};

struct CompatibilityFailure : std::runtime_error {
    const char* code;
    CompatibilityFailure(const char* code,const std::string& message) : std::runtime_error(message),code(code) {}
};

void check_video_compatibility(const Movie& master,const Movie& donor);
void verify_mov_identity(const File& master,const File& output,const Callbacks& callbacks);
bool matches_picture_clock(const Track& video,const Track& timecode);

struct Range {
    uint64_t first, end, donor_first;
    bool uses_donor(uint64_t frame) const { return frame >= first && frame < end; }
};

struct DecodeWindow {
    uint64_t first,end;
};

void independent_verify(const Movie& master, const Movie& donor,
                        const Movie& output, Range range, DecodeWindow decode,const Callbacks& callbacks);
void independent_verify_display(const Movie& master,const Movie& donor,const Movie& output,
                                Range requested,const Callbacks& callbacks);
void independent_verify_picture(const Movie& master,const Movie& output,bool full_decode,const Callbacks& callbacks);
}
