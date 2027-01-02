// SPDX-License-Identifier: GPL-3.0-only
// Stands in for the system prompt, so a test can read what approval.cpp would show a person.
#include "../native/approval.hpp"

#include <iostream>

namespace approval {
Bytes enroll() { return {1}; }
Bytes sign(std::string_view, std::string_view details, bool, std::span<const std::uint8_t>) {
    std::cerr << details;
    return {1};
}
bool verify(std::string_view, std::span<const std::uint8_t>, std::span<const std::uint8_t>) { return false; }
}  // namespace approval
