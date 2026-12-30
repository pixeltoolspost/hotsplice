// SPDX-License-Identifier: GPL-3.0-only
#include "approval.hpp"
#include "../../src/json_input.hpp"

#include <json-c/json.h>

#include <algorithm>
#include <array>
#include <iostream>
#include <limits>
#include <memory>
#include <stdexcept>
#include <string>
#ifdef _WIN32
#include <fcntl.h>
#include <io.h>
#endif

namespace {
using approval::Bytes;
using Value = json_object*;
using Json = std::unique_ptr<json_object, decltype(&json_object_put)>;
constexpr std::size_t input_limit = 8 * 1024 * 1024;

[[noreturn]] void invalid() { throw std::runtime_error("Invalid approval request"); }

Json parse(std::string_view text) {
    const std::unique_ptr<json_tokener, decltype(&json_tokener_free)> parser(json_tokener_new_ex(32), json_tokener_free);
    if (!parser || text.empty() || text.size() > input_limit || !patch::check_json_keys(text, 32)) invalid();
    json_tokener_set_flags(parser.get(), JSON_TOKENER_STRICT | JSON_TOKENER_VALIDATE_UTF8);
    Json object(json_tokener_parse_ex(parser.get(), text.data(), static_cast<int>(text.size())), json_object_put);
    if (json_tokener_get_error(parser.get()) != json_tokener_success
        || json_tokener_get_parse_end(parser.get()) != text.size()
        || !json_object_is_type(object.get(), json_type_object)) invalid();
    return object;
}

Value field(Value value, const char* name, json_type type) {
    Value child = nullptr;
    if (!json_object_object_get_ex(value, name, &child) || !json_object_is_type(child, type)) invalid();
    return child;
}

std::string_view str(Value value, const char* name) {
    const auto child = field(value, name, json_type_string);
    return {json_object_get_string(child), static_cast<std::size_t>(json_object_get_string_len(child))};
}

std::string read_packet() {
    std::string packet;
    std::array<char, 4096> buffer{};
    while (std::cin.read(buffer.data(), static_cast<std::streamsize>(buffer.size())) || std::cin.gcount()) {
        packet.append(buffer.data(), static_cast<std::size_t>(std::cin.gcount()));
        if (packet.size() > input_limit) invalid();
    }
    return packet;
}

Bytes unhex(std::string_view input) {
    if (input.empty() || input.size() > 8192 || input.size() % 2) invalid();
    auto nibble = [](char value) -> unsigned {
        if (value >= '0' && value <= '9') return static_cast<unsigned>(value - '0');
        if (value >= 'a' && value <= 'f') return static_cast<unsigned>(value - 'a' + 10);
        invalid();
    };
    Bytes result;
    for (std::size_t i = 0; i < input.size(); i += 2)
        result.push_back(static_cast<std::uint8_t>(nibble(input[i]) * 16 + nibble(input[i+1])));
    return result;
}

void write_hex(const Bytes& bytes) {
    if (bytes.empty() || bytes.size() > 4096) invalid();
    constexpr std::string_view alphabet = "0123456789abcdef";
    for (const auto value : bytes) std::cout << alphabet[value >> 4] << alphabet[value & 15];
    std::cout << '\n';
}

std::string path(Value body, const char* name) {
    const auto value = str(body, name);
    if (value.empty() || value.size() > 960) invalid();
    for (const auto ch : value) {
        if (static_cast<unsigned char>(ch) < 32 || ch == 127) invalid();
    }
    return std::string(value);
}

std::string color_note(Value picture) {
    Value unused = nullptr;
    if (!json_object_object_get_ex(picture, "chroma", &unused)) return {};
    const auto chroma = str(picture, "chroma");
    if (chroma != "RGB 4:4:4" && chroma != "YCbCr 4:4:4") return {};
    return "\n\nColor\n" + std::string(chroma);
}

std::string mxf_details(Value native) {
    constexpr std::array prores{"ProRes 422 Proxy", "ProRes 422 LT", "ProRes 422", "ProRes 422 HQ", "ProRes 4444", "ProRes 4444 XQ"};
    const auto picture = field(native, "picture", json_type_object);
    const auto container = str(picture, "container"), codec = str(picture, "codec");
    if (str(native, "identity_policy") != "preserve_master" || str(native, "picture_repair_support") != "beta"
        || !((container == "MXF OP1a" && str(picture, "wrapping") == "frame")
             || (container == "MXF OP-Atom" && str(picture, "wrapping") == "clip"))) invalid();
    std::string encoding, color;
    Value unused = nullptr;
    if (!json_object_object_get_ex(picture, "cid", &unused)) {
        if (std::ranges::find(prores, codec) == prores.end()) invalid();
        encoding = codec;
    } else {
        const auto cid = json_object_get_int64(field(picture, "cid", json_type_int));
        const auto depth = json_object_get_int64(field(picture, "bit_depth", json_type_int));
        const std::string family = cid >= 1270 ? "DNxHR" : "DNxHD";
        if (cid < 1235 || cid > 1274 || !codec.starts_with(family + " ") || (depth != 8 && depth != 10 && depth != 12)) invalid();
        encoding = family + ", CID " + std::to_string(cid) + ", " + std::to_string(depth) + "-bit";
        if (json_object_object_get_ex(picture, "container_bit_depth", &unused)) {
            if (cid < 1272 || depth != 8 || json_object_get_int64(field(picture, "container_bit_depth", json_type_int)) != 12) invalid();
            encoding += " (MXF label says 12-bit)";
        }
        color = color_note(picture);
    }
    std::string linked;
    if (json_object_object_get_ex(native, "linked_files", &unused)) {
        const auto count = json_object_array_length(field(native, "linked_files", json_type_array));
        if (container != "MXF OP-Atom" || !count) invalid();
        linked = "\n\nLinked sound\nFiles kept as they are: " + std::to_string(count);
    }
    return "\n\nFormat\n" + std::string(container) + ", " + encoding + "\n\nIdentity\nPreserve the master movie identity"
        + color + linked + "\n\nSupport\nBeta. Check the result in your editing system before delivery.";
}

std::string master_warning(Value native) {
    Value warning = nullptr;
    if (!json_object_object_get_ex(native,"master_timecode_warning",&warning)) return {};
    return "\n\nMaster warning\n"+path(native,"master_timecode_warning");
}

std::int64_t index(Value object,const char* name) {
    const auto number=json_object_get_int64(field(object,name,json_type_int));
    if (number<0 || number>=(std::int64_t{1}<<53)) invalid();
    return number;
}

std::string inclusive(std::int64_t first,std::int64_t end) {
    if (end<=first) invalid();
    return std::to_string(first)+" to "+std::to_string(end-1);
}

std::string review_many(Value body,Value native) {
    if (index(native,"version")!=4) invalid();
    const auto edits=field(native,"edits",json_type_array);
    if (json_object_array_length(edits)<2 || json_object_array_length(edits)>32) invalid();
    auto result="Master\n"+path(field(native,"master",json_type_object),"path");
    for (size_t i=0;i<json_object_array_length(edits);++i) {
        const auto edit=json_object_array_get_idx(edits,i);
        result+="\n\nFix "+std::to_string(i+1)+" donor\n"+path(field(edit,"donor",json_type_object),"path")+"\n";
        const auto kind=str(edit,"kind");
        if (kind=="picture") {
            const auto first=index(edit,"first"),end=index(edit,"end"),source=index(edit,"donor_first");
            result+="Master frames "+inclusive(first,end)+" | Donor frames "+inclusive(source,source+end-first);
        } else if (kind=="audio") {
            const auto tracks=field(edit,"tracks",json_type_array);
            if (!json_object_array_length(tracks)) invalid();
            for (size_t j=0;j<json_object_array_length(tracks);++j) {
                const auto track=json_object_array_get_idx(tracks,j);
                const auto first=index(track,"first_sample"),end=index(track,"end_sample_exclusive");
                const auto source=index(track,"donor_first_sample");
                result+="PCM master track "+std::to_string(index(track,"master_track"))+" samples "+inclusive(first,end)+
                        " | Donor samples "+inclusive(source,source+end-first)+"\n";
                const auto routes=field(track,"routes",json_type_array);
                if (!json_object_array_length(routes)) invalid();
                for (size_t k=0;k<json_object_array_length(routes);++k) {
                    const auto route=json_object_array_get_idx(routes,k);
                    result+="  Channel "+std::to_string(index(route,"master_channel"))+" from donor track "+
                            std::to_string(index(route,"donor_track"))+" channel "+
                            std::to_string(index(route,"donor_channel"))+"\n";
                }
            }
        } else invalid();
    }
    return result+"\n\nOutput\n"+path(body,"destination")+"\n\nCLI\n"+path(body,"cli")+master_warning(native)+"\n\nVerify\n"+
        (json_object_get_boolean(field(body,"full_decode",json_type_boolean)) ? "Every picture" :
            "Exact media and the picture fixes and their adjacent frames");
}

struct Review {
    std::string details;
    bool multiple;
};

Review review(std::string_view statement) {
    const auto signed_plan = parse(statement);
    const auto purpose=str(signed_plan.get(),"purpose");
    const auto body = parse(str(signed_plan.get(), "body"));
    const auto native = parse(str(field(body.get(), "native", json_type_object), "plan_text"));
    if (purpose=="HotSplice multi-fix approval v1") return {review_many(body.get(),native.get()),true};
    if (purpose!="HotSplice picture approval v1") invalid();
    const auto first = json_object_get_int64(field(native.get(), "first", json_type_int));
    const auto end = json_object_get_int64(field(native.get(), "end", json_type_int));
    const auto donor_first = json_object_get_int64(field(native.get(), "donor_first", json_type_int));
    constexpr auto max_frame = std::int64_t{1} << 53;
    if (first < 0 || end <= first || end > max_frame || donor_first < 0 || donor_first > max_frame
        || str(native.get(), "pcm_copy") != "master") invalid();
    auto edits = field(native.get(), "edits", json_type_array);
    if (json_object_array_length(edits) != 1) invalid();
    auto edit = json_object_array_get_idx(edits, 0);
    if (str(edit, "kind") != "picture") invalid();

    std::string range = std::to_string(first) + " to " + std::to_string(end - 1) +
        "  |  Donor " + std::to_string(donor_first) + " to " + std::to_string(donor_first + end - first - 1);
    const auto timecode = [edit](const char* name) -> std::string_view {
        Value field_value = nullptr;
        if (!json_object_object_get_ex(edit, name, &field_value)) return {};
        const auto label = str(edit, name);
        if ((label.size() != 11 && label.size() != 12)
            || label.find_first_not_of("0123456789:;") != std::string_view::npos) invalid();
        return label;
    };
    const auto start = timecode("first_timecode");
    const auto finish = timecode("last_timecode");
    if (!start.empty() && !finish.empty())
        range += "  |  " + std::string(start) + " to " + std::string(finish);
    else if (!start.empty()) range += "  |  Starts at " + std::string(start);
    else if (!finish.empty()) range += "  |  Ends at " + std::string(finish);
    std::string picture_details;
    const auto version = json_object_get_int64(field(native.get(), "version", json_type_int));
    if (version < 1 || version > 5 || version == 4) invalid();
    if (version == 5) {
        picture_details = mxf_details(native.get());
    } else if (version == 3) {
        const auto picture = field(native.get(), "picture", json_type_object);
        const auto tag = str(picture, "sample_entry");
        const auto depth = json_object_get_int64(field(picture, "bit_depth", json_type_int));
        if (str(picture, "container") != "QuickTime MOV"
            || str(native.get(), "identity_policy") != "preserve_master") invalid();
        std::string encoding;
        if (tag == "CFHD") {
            const auto chroma = str(picture, "chroma");
            const bool alpha = json_object_get_boolean(field(picture, "alpha", json_type_boolean));
            Value unused = nullptr;
            if (str(picture, "codec") != "CineForm" || json_object_object_get_ex(picture, "cid", &unused))
                invalid();
            if (depth == 10 && chroma == "4:2:2" && !alpha) {
                if (json_object_object_get_ex(picture, "pixel_format", &unused)) invalid();
                encoding = "CineForm 4:2:2";
            } else if (depth == 12 && chroma == "4:4:4") {
                const auto pixel = str(picture, "pixel_format");
                if (pixel != (alpha ? "RGBA" : "RGB")) invalid();
                encoding = "CineForm " + std::string(pixel);
            } else invalid();
        } else {
            const auto cid = json_object_get_int64(field(picture, "cid", json_type_int));
            if ((tag != "AVdn" && tag != "AVdh") || cid < 1235 || cid > 1274 || (depth != 8 && depth != 10 && depth != 12))
                invalid();
            encoding = std::string(tag == "AVdn" ? "DNxHD" : "DNxHR") + ", CID " + std::to_string(cid);
        }
        std::string label;
        Value container_depth = nullptr;
        if (json_object_object_get_ex(picture, "container_bit_depth", &container_depth)) {
            if (tag != "AVdh" || !json_object_is_type(container_depth, json_type_int)) invalid();
            const auto labeled = json_object_get_int64(container_depth);
            if (!(labeled == 12 && (depth == 8 || depth == 10)) && !(labeled == 10 && depth == 12)) invalid();
            label = " (MOV label says " + std::to_string(labeled) + "-bit)";
        }
        picture_details = "\n\nFormat\nQuickTime MOV, " + encoding + ", " + std::to_string(depth) + "-bit" + label
            + "\n\nIdentity\nPreserve the master movie identity";
        picture_details += color_note(picture);
        Value peak = nullptr;
        if (json_object_object_get_ex(picture, "max_content_light_level", &peak)) {
            const auto average = field(picture, "max_frame_average_light_level", json_type_int);
            if (!json_object_is_type(peak, json_type_int)) invalid();
            picture_details += "\n\nHDR\nMaxCLL " + std::to_string(json_object_get_int64(peak)) + " and MaxFALL " +
                std::to_string(json_object_get_int64(average)) + " describe the old picture. The fix isn't measured.";
        }
    }
    return {"Master\n" + path(field(native.get(), "master", json_type_object), "path")
        + "\n\nDonor\n" + path(field(native.get(), "donor", json_type_object), "path")
        + "\n\nFrames (inclusive)\n" + range
        + picture_details
        + "\n\nAudio\nKeep all master channels"
        + "\n\nOutput\n" + path(body.get(), "destination")
        + "\n\nCLI\n" + path(body.get(), "cli")
        + master_warning(native.get())
        + "\n\nVerify\n" + (json_object_get_boolean(field(body.get(), "full_decode", json_type_boolean))
                            ? "Every picture" : "Patch and adjacent pictures"),false};
}
} // namespace

int main(int argc, char** argv) {
#ifdef _WIN32
    _setmode(_fileno(stdin), _O_BINARY);
    _setmode(_fileno(stdout), _O_BINARY);
#endif
    try {
        if (argc != 2) invalid();
        const std::string_view operation(argv[1]);
        if (operation == "enroll") {
            write_hex(approval::enroll());
            return 0;
        }
        if (operation != "approve" && operation != "verify") invalid();
        const auto packet = parse(read_packet());
        const auto statement = str(packet.get(), "statement");
        const auto enrollment = unhex(str(packet.get(), "enrollment"));
        if (operation == "approve") {
            const auto preview=review(statement);
            write_hex(approval::sign(statement,preview.details,preview.multiple,enrollment));
        } else if (approval::verify(statement, enrollment, unhex(str(packet.get(), "receipt")))) {
            std::cout << "ok\n";
        } else {
            return approval::declined;
        }
        return 0;
    } catch (const approval::OperationError& error) {
        return error.status;
    } catch (const patch::JsonKeyError& error) {
        std::cerr << error.what() << '\n';
        return approval::unavailable;
    } catch (const std::exception&) {
        return approval::unavailable;
    }
}
