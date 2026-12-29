// SPDX-License-Identifier: GPL-3.0-only
#pragma once

#include "internal.hpp"
#include <optional>

namespace patch {
bool is_wave(const File& file);

struct Wave {
    const File& file;
    PcmFormat pcm;
    Span data{};
    uint64_t samples{};
    std::optional<uint64_t> time_reference;
    std::vector<std::string> channel_names;

    explicit Wave(const File& input);
};
}
