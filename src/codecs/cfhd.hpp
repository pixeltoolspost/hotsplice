// SPDX-License-Identifier: GPL-3.0-only
#pragma once

#include "hotsplice.h"

namespace patch {
struct Callbacks;
class File;
struct Track;

namespace cfhd {
void read_frames(const File& file,Track& track,const Callbacks& callbacks,hotsplice_phase phase);
}
}
