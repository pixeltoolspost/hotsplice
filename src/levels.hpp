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
// A picture that can't be decoded gives an empty sample.
std::vector<PictureSample> sample_pictures(const Movie& movie,std::span<const uint64_t> frames,const Callbacks& callbacks);

struct LevelsFinding {
    std::string warning; // Needs a person's approval before writing.
    std::string note;    // Worth showing. Doesn't stop the repair.
};
// Throws when a picture can't be decoded.
LevelsFinding compare_levels(const Movie& master,std::span<const PictureEdit> edits,const Callbacks& callbacks);
}
