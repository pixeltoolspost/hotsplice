// SPDX-License-Identifier: GPL-3.0-only
// Tags can match while the pictures were rendered at different data levels.
// This compares decoded pictures from the fix with the master and changes neither.
#pragma once
#include "internal.hpp"
#include <optional>

namespace patch {
// One decoded picture as averages over a small grid. Values are 10-bit codes, whatever the file's depth.
struct PictureSample {
    std::array<std::vector<double>,3> grid;
    double black{},white{}; // First component, ignoring the darkest and brightest 0.5%.
    double outside{};       // Share of the first component beyond legal video levels.
};
class PictureSampler {
public:
    explicit PictureSampler(const Movie& movie);
    ~PictureSampler();
    // A picture that can't be decoded gives an empty sample.
    PictureSample sample(uint64_t frame,const Callbacks& callbacks);
private:
    struct Reader;
    std::unique_ptr<Reader> reader;
};

struct LevelsFinding {
    std::string warning; // Needs a person's approval before writing.
    std::string note;    // Worth showing. Doesn't stop the repair.
    std::string note_code;
    uint64_t checked{},total{};
};
// Throws when a picture can't be decoded.
LevelsFinding compare_levels(const Movie& master,std::span<const PictureEdit> edits,const Callbacks& callbacks);
}
