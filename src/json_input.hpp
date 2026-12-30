// SPDX-License-Identifier: GPL-3.0-only
#pragma once

#include <json-c/json.h>
#include <memory>
#include <set>
#include <stdexcept>
#include <string>
#include <string_view>

namespace patch {
struct JsonKeyError : std::runtime_error {
    using std::runtime_error::runtime_error;
};

// json-c keeps only the last value of a repeated key, and even its strict mode reads some text that
// is not JSON, such as single-quoted keys. Accept exactly the RFC 8259 grammar, so that no key can
// reach json-c without passing the duplicate check here.
class JsonCheck {
public:
    JsonCheck(std::string_view input,size_t depth_limit) : text(input),max_depth(depth_limit) {}

    bool document() {
        if (!value(0)) return false;
        space();
        return at==text.size();
    }

private:
    std::string_view text;
    size_t max_depth,at{};

    bool take(char wanted) {
        if (at==text.size() || text[at]!=wanted) return false;
        ++at;
        return true;
    }

    void space() {
        while (at<text.size() && (text[at]==' ' || text[at]=='\t' || text[at]=='\r' || text[at]=='\n')) ++at;
    }

    bool digits() {
        const auto first=at;
        while (at<text.size() && text[at]>='0' && text[at]<='9') ++at;
        return at!=first;
    }

    bool number() {
        take('-');
        if (!take('0') && !digits()) return false;
        if (take('.') && !digits()) return false;
        if (take('e') || take('E')) {
            if (!take('+')) take('-');
            return digits();
        }
        return true;
    }

    bool string() {
        if (!take('"')) return false;
        while (at<text.size()) {
            const auto c=text[at++];
            if (c=='"') return true;
            if (static_cast<unsigned char>(c)<0x20) return false;
            if (c!='\\') continue;
            if (at==text.size()) return false;
            const auto escape=text[at++];
            if (escape=='u') {
                for (int i=0;i<4;++i,++at)
                    if (at==text.size() || std::string_view("0123456789abcdefABCDEF").find(text[at])==std::string_view::npos)
                        return false;
            } else if (std::string_view("\"\\/bfnrt").find(escape)==std::string_view::npos) return false;
        }
        return false;
    }

    bool literal(std::string_view word) {
        if (text.substr(at,word.size())!=word) return false;
        at+=word.size();
        return true;
    }

    bool key(std::set<std::string>& seen) {
        const auto first=at;
        if (!string()) return false;
        // Decode escapes exactly as the full parser will.
        const auto parser=std::unique_ptr<json_tokener,decltype(&json_tokener_free)>(
            json_tokener_new_ex(1),json_tokener_free);
        if (!parser) throw std::bad_alloc();
        json_tokener_set_flags(parser.get(),JSON_TOKENER_STRICT | JSON_TOKENER_VALIDATE_UTF8);
        const auto name=std::unique_ptr<json_object,decltype(&json_object_put)>(
            json_tokener_parse_ex(parser.get(),text.data()+first,int(at-first)),json_object_put);
        if (!name || json_tokener_get_error(parser.get())!=json_tokener_success ||
            !json_object_is_type(name.get(),json_type_string)) return false;
        const std::string decoded(json_object_get_string(name.get()),size_t(json_object_get_string_len(name.get())));
        if (decoded.find('\0')!=decoded.npos)
            throw JsonKeyError("A JSON field name contains a NUL character.");
        if (!seen.insert(decoded).second) {
            const bool show=decoded.size()<=80 && decoded.find_first_not_of(
                "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_-")==decoded.npos;
            throw JsonKeyError(show ? "Remove the duplicate JSON field '"+decoded+"'."
                                    : "Remove the duplicate JSON field.");
        }
        return true;
    }

    bool object(size_t depth) {
        std::set<std::string> seen;
        space();
        if (take('}')) return true;
        do {
            space();
            if (!key(seen)) return false;
            space();
            if (!take(':') || !value(depth+1)) return false;
            space();
        } while (take(','));
        return take('}');
    }

    bool array(size_t depth) {
        space();
        if (take(']')) return true;
        do {
            if (!value(depth+1)) return false;
            space();
        } while (take(','));
        return take(']');
    }

    bool value(size_t depth) {
        if (depth>=max_depth) return false;
        space();
        if (take('{')) return object(depth);
        if (take('[')) return array(depth);
        if (at<text.size() && text[at]=='"') return string();
        return literal("true") || literal("false") || literal("null") || number();
    }
};

// False means the text is not standard JSON. A repeated key throws JsonKeyError.
inline bool check_json(std::string_view text, size_t max_depth) {
    return JsonCheck(text,max_depth).document();
}
}
