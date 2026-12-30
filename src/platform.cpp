// SPDX-License-Identifier: GPL-3.0-only
#include "platform.hpp"
#include <stdexcept>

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

std::string decode_text(std::string bytes) {
    if (bytes.starts_with("\xef\xbb\xbf")) return bytes.substr(3);
    const bool little=bytes.starts_with("\xff\xfe");
    if (!little && !bytes.starts_with("\xfe\xff")) return bytes;
    if (bytes.size()%2) throw std::runtime_error("invalid UTF-16 text");
    std::string text;
    const auto unit=[&](size_t at) -> uint32_t {
        const uint32_t first=uint8_t(bytes[at]),second=uint8_t(bytes[at+1]);
        return little ? first|second<<8 : first<<8|second;
    };
    const auto tail=[&](uint32_t code,int shift) { text+=char(0x80|(code>>shift&0x3f)); };
    for (size_t at=2;at<bytes.size();at+=2) {
        auto code=unit(at);
        if (code>=0xd800 && code<0xe000) {
            const auto low=code<0xdc00 && at+2<bytes.size() ? unit(at+2) : 0;
            if (low<0xdc00 || low>=0xe000) throw std::runtime_error("invalid UTF-16 text");
            code=0x10000+((code-0xd800)<<10)+(low-0xdc00);
            at+=2;
        }
        if (code<0x80) text+=char(code);
        else if (code<0x800) { text+=char(0xc0|code>>6); tail(code,0); }
        else if (code<0x10000) { text+=char(0xe0|code>>12); tail(code,6); tail(code,0); }
        else { text+=char(0xf0|code>>18); tail(code,12); tail(code,6); tail(code,0); }
    }
    return text;
}

std::string ascii_json(std::string_view json) {
    std::string text;
    const auto escape=[&](uint32_t unit) {
        constexpr char hex[]="0123456789abcdef";
        text+="\\u";
        for (int shift=12;shift>=0;shift-=4) text+=hex[unit>>shift&15];
    };
    for (size_t i=0;i<json.size();++i) {
        const uint32_t lead=uint8_t(json[i]);
        if (lead<0x80) { text+=json[i]; continue; }
        const int more=lead>=0xf0 ? 3 : lead>=0xe0 ? 2 : 1;
        uint32_t code=lead&(0x3f>>more);
        for (int left=more;left && i+1<json.size();--left) code=code<<6|(uint8_t(json[++i])&0x3f);
        if (code<0x10000) escape(code);
        else {
            escape(0xd800+((code-0x10000)>>10));
            escape(0xdc00+((code-0x10000)&0x3ff));
        }
    }
    return text;
}

}
