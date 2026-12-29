// SPDX-License-Identifier: GPL-3.0-only
#pragma once

namespace patch {
class File;
struct Track;
namespace prores {
void read_description(Track& track);
void read_frames(const File& file,Track& track);
bool compatible_header(const Track& master,const Track& donor);
}
}
