// SPDX-License-Identifier: GPL-3.0-only
#pragma once

#include "wave.hpp"
#include <functional>

namespace patch {
struct AudioSelection {
    std::optional<uint64_t> start_sample;
    std::optional<uint64_t> start_picture;
    bool start_at_bext{};
    uint64_t donor_start{},length{},fade{};
    std::string_view routes;
};

struct AudioRoute {
    unsigned master_channel{},donor_track{},donor_channel{};
};

struct AudioEdit {
    unsigned master_track{};
    uint64_t start{},end{},donor_start{};
    std::vector<AudioRoute> routes;
    uint64_t fade_in{},fade_out{};
    uint64_t changed_from_master{},changed_from_donor{};
};

struct PcmLevels {
    std::optional<double> loudness_lufs;
    std::vector<std::optional<double>> peak_dbtp;
    std::string loudness_status;
};

struct FadeLevels {
    uint64_t samples{};
    PcmLevels master,output;
};

class AudioSplice {
public:
    AudioSplice(const Movie& master,const File& donor,const AudioSelection& selection);

    const Movie& master;
    const File& donor;
    std::optional<Wave> wave;
    std::optional<Movie> donor_movie;
    std::vector<const Track*> master_tracks,donor_tracks;
    std::vector<AudioEdit> edits;

    void write(const std::function<void(const Bytes&,size_t)>& emit,const Callbacks& callbacks);
    void verify(const File& output,const AudioSelection& requested,const Callbacks& callbacks) const;
    std::vector<FadeLevels> measure_fades(const File* candidate,const Callbacks& callbacks);
    const PcmFormat& donor_format(unsigned track) const;

private:
    struct Window { Span bytes; uint64_t first; size_t edit; };
    std::vector<Window> windows;

    void read_donor(unsigned track,uint64_t first,uint64_t count,Bytes& buffer) const;
    void mix_block(AudioEdit& edit,uint64_t sample_index,uint64_t count,
                   uint8_t* block,Bytes& donor_data) const;
};
}
