// SPDX-License-Identifier: GPL-3.0-only
// A separate check for pictures that Hot/Splice can't decode. A decoder that's already on this computer shows
// every picture of the master, the fix and the new movie, and each one has to match.
#pragma once
#include "internal.hpp"
#include <string>

namespace patch {
class PictureCheck {
public:
    // Finds the decoder that the request names and tries it on these files. Refuses if it can't do the check.
    PictureCheck(const Movie& master,std::span<const PictureEdit> edits,const Callbacks& callbacks);
    // Fails unless every picture that a player would show is the master's, or the fix's inside an edit.
    void compare(const Movie& master,std::span<const PictureEdit> edits,const Movie& output,const Callbacks& callbacks);

    bool applies() const { return applies_; } // the master holds pictures that Hot/Splice can't decode
    bool requested() const { return requested_; }
    uint64_t pictures() const { return pictures_; } // compared so far. Zero until the check has passed.
    const std::string& name() const { return name_; }
    const std::string& version() const { return version_; }
    const std::string& path() const { return path_; } // empty for Apple's decoder
private:
    struct Shown { std::string time,picture; };
    std::vector<Shown> decode(const Movie& movie,const char* role,bool first_only,const Callbacks& callbacks,
                              uint64_t done=0,uint64_t total=0) const;
    std::vector<Shown> run_ffmpeg(const Movie& movie,bool first_only,uint64_t expected,const Callbacks& callbacks,uint64_t done,uint64_t total) const;

    bool applies_{},requested_{};
    uint64_t pictures_{};
    std::string name_,version_,path_;
};

#ifdef __APPLE__
// One SHA-256 for each displayed picture, over the planes that Apple's decoder returns.
std::vector<std::string> apple_picture_hashes(const Movie& movie,bool first_only,const Callbacks& callbacks,
                                              uint64_t done,uint64_t total);
std::string apple_decoder_version();
#endif
}
