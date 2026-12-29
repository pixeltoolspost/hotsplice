// SPDX-License-Identifier: GPL-3.0-only
#include "platform.hpp"

namespace patch::platform {

bool FileInfo::same_file(const FileInfo& other) const {
    return device==other.device && inode==other.inode && inode_high==other.inode_high;
}

bool FileInfo::same_snapshot(const FileInfo& other) const {
    return same_file(other) && size==other.size && modified==other.modified &&
           modified_fraction==other.modified_fraction && changed==other.changed &&
           changed_fraction==other.changed_fraction;
}

std::filesystem::path from_utf8(std::string_view path) {
    return std::filesystem::path(std::u8string(path.begin(),path.end()));
}

std::string to_utf8(const std::filesystem::path& path) {
    auto text=path.u8string();
    return std::string(text.begin(),text.end());
}

}
