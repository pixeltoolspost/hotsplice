// SPDX-License-Identifier: GPL-3.0-only
// JPEG 2000 pictures in MXF. Each one stands alone. Nothing here decodes a picture.
#pragma once

#include "../internal.hpp"

namespace patch::jpeg2000 {
// Reads the headers and tile lengths of every stored picture, and refuses pictures whose settings change.
void read_pictures(const File& file,Track& track,const Callbacks& callbacks,hotsplice_phase phase);
// The size of one tile. Some writers round the stored picture size up to whole tiles.
struct Tile { uint32_t width{},height{}; };
Tile tile_size(const Track& track);
}
