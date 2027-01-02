// SPDX-License-Identifier: GPL-3.0-only
// Prints Apple's hash for each displayed picture, so a test can compare the planes with FFmpeg's.
#include "../src/engine.hpp"
#include "../src/picture_check.hpp"
#include <cstdio>

int main(int count, char** values) {
    if (count != 2) return 2;
    try {
        const hotsplice_request_v1 request{};
        const patch::Callbacks callbacks{.request = request};
        const patch::File file{std::string(values[1])};
        for (const auto& hash : patch::apple_picture_hashes(patch::Movie(file, callbacks), false, callbacks, 0, 0)) {
            for (const unsigned char byte : hash) std::printf("%02x", byte);
            std::puts("");
        }
        return 0;
    } catch (const std::exception& error) {
        std::fprintf(stderr, "%s\n", error.what());
        return 1;
    }
}
