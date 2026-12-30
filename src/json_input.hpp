// SPDX-License-Identifier: GPL-3.0-only
#pragma once

#include <json-c/json.h>
#include <memory>
#include <set>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace patch {
struct JsonKeyError : std::runtime_error {
    using std::runtime_error::runtime_error;
};

// json-c keeps only the last value of a repeated key. Check the original
// spelling before parsing the document. Leave full syntax validation to json-c.
inline bool check_json_keys(std::string_view text, size_t max_depth) {
    std::vector<std::set<std::string>> keys;
    for (size_t i=0;i<text.size();++i) {
        if (text[i]=='{') {
            if (keys.size()==max_depth) return false;
            keys.emplace_back();
        } else if (text[i]=='}') {
            if (keys.empty()) return false;
            keys.pop_back();
        } else if (text[i]=='"') {
            const auto first=i++;
            while (i<text.size() && text[i]!='"') {
                if (text[i]=='\\') ++i;
                ++i;
            }
            if (i>=text.size()) return false;
            const auto next=text.find_first_not_of(" \r\n\t",i+1);
            if (next==text.npos || text[next]!=':') continue;
            if (keys.empty()) return false;

            // Decode escapes exactly as the full parser will.
            const auto parser=std::unique_ptr<json_tokener,decltype(&json_tokener_free)>(
                json_tokener_new_ex(1),json_tokener_free);
            if (!parser) throw std::bad_alloc();
            json_tokener_set_flags(parser.get(),JSON_TOKENER_STRICT | JSON_TOKENER_VALIDATE_UTF8);
            const auto key=std::unique_ptr<json_object,decltype(&json_object_put)>(
                json_tokener_parse_ex(parser.get(),text.data()+first,int(i-first+1)),json_object_put);
            if (!key || json_tokener_get_error(parser.get())!=json_tokener_success ||
                !json_object_is_type(key.get(),json_type_string)) return false;
            const std::string decoded(json_object_get_string(key.get()),size_t(json_object_get_string_len(key.get())));
            if (decoded.find('\0')!=decoded.npos)
                throw JsonKeyError("A JSON field name contains a NUL character.");
            if (!keys.back().insert(decoded).second) {
                const bool show=decoded.size()<=80 && decoded.find_first_not_of(
                    "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_-")==decoded.npos;
                throw JsonKeyError(show ? "Remove the duplicate JSON field '"+decoded+"'."
                                        : "Remove the duplicate JSON field.");
            }
        }
    }
    return keys.empty();
}
}
