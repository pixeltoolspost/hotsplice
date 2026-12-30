// SPDX-License-Identifier: GPL-3.0-only
#pragma once

#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace approval {
using Bytes = std::vector<std::uint8_t>;

constexpr int declined = 2;
constexpr int unavailable = 3;

struct OperationError {
    int status;
};

Bytes enroll();
Bytes sign(std::string_view statement, std::string_view details, bool multiple,
           std::span<const std::uint8_t> enrollment);
bool verify(std::string_view statement, std::span<const std::uint8_t> enrollment,
            std::span<const std::uint8_t> receipt);
}
