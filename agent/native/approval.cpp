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
#include <string_view>
#include <vector>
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
    if (!parser || text.empty() || text.size() > input_limit || !patch::check_json(text, 32)) invalid();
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

// H.264 and H.265 pictures depend on each other, and Hot/Splice compares them without decoding.
// Returns nothing for any other picture format.
std::string dependent_encoding(Value picture) {
    Value unused = nullptr;
    if (!json_object_object_get_ex(picture, "sample_entry", &unused)) return {};
    const auto tag = str(picture, "sample_entry");
    const bool h264 = tag == "avc1";
    if (!h264 && tag != "hvc1" && tag != "hev1") return {};
    const auto container = str(picture, "container"), codec = str(picture, "codec"), chroma = str(picture, "chroma");
    const auto depth = json_object_get_int64(field(picture, "bit_depth", json_type_int));
    if ((container != "QuickTime MOV" && container != "MP4") || codec != (h264 ? "H.264" : "H.265")
        || (chroma != "4:2:0" && chroma != "4:2:2" && chroma != "4:4:4") || depth < 8 || depth > (h264 ? 10 : 12)
        || json_object_get_boolean(field(picture, "alpha", json_type_boolean))) invalid();
    for (const auto* other : {"cid", "container_bit_depth", "pixel_format"})
        if (json_object_object_get_ex(picture, other, &unused)) invalid();
    return std::string(codec) + ", " + std::string(chroma) + ", " + std::to_string(depth) + "-bit";
}

constexpr std::array d10_formats{"D-10 / IMX 30", "D-10 / IMX 40", "D-10 / IMX 50"};
constexpr std::array uhd_avc_formats{"AVC-Intra 300", "AVC-Intra 480", "AVC-Intra (XAVC-I 250 Mb/s)"};

// MXF pictures that Hot/Splice compares without decoding. Returns nothing for any other picture format.
std::string undecoded_mxf(Value picture) {
    Value unused = nullptr;
    if (!json_object_object_get_ex(picture, "wrapping", &unused) || !str(picture, "container").starts_with("MXF ")) return {};
    struct Format { std::string_view codec; std::vector<std::int64_t> depths; std::vector<std::string_view> chromas; };
    const std::array formats{Format{"MPEG-2", {8}, {"4:2:0", "4:2:2"}}, Format{"AVC-Intra 50", {10}, {"4:2:0"}},
                             Format{"AVC-Intra 100", {10}, {"4:2:2"}}, Format{"AVC-Intra 200", {10}, {"4:2:2"}},
                             Format{d10_formats[0], {8}, {"4:2:2"}}, Format{d10_formats[1], {8}, {"4:2:2"}},
                             Format{d10_formats[2], {8}, {"4:2:2"}},
                             Format{uhd_avc_formats[0], {10}, {"4:2:2"}}, Format{uhd_avc_formats[1], {10}, {"4:2:2"}},
                             Format{uhd_avc_formats[2], {10}, {"4:2:2"}},
                             Format{"JPEG 2000", {8, 10, 12, 16}, {"4:2:0", "4:2:2", "4:4:4", "RGB 4:4:4"}}};
    const auto format = std::ranges::find(formats, str(picture, "codec"), &Format::codec);
    if (format == formats.end()) return {};
    const auto chroma = str(picture, "chroma");
    const auto depth = json_object_get_int64(field(picture, "bit_depth", json_type_int));
    if (str(picture, "container") != "MXF OP1a" || std::ranges::find(format->chromas, chroma) == format->chromas.end()
        || std::ranges::find(format->depths, depth) == format->depths.end()
        || json_object_get_boolean(field(picture, "alpha", json_type_boolean))) invalid();
    for (const auto* other : {"cid", "container_bit_depth", "pixel_format", "sample_entry"})
        if (json_object_object_get_ex(picture, other, &unused)) invalid();
    return std::string(str(picture, "codec")) + ", " + std::string(chroma) + ", " + std::to_string(depth) + "-bit";
}

// The decoder that the user chose for the picture check, and where the program is.
std::string checking_decoder(Value check) {
    const auto decoder = str(check, "decoder"), version = str(check, "version"), option = str(check, "option");
    if (version.empty() || version.size() > 64 || !std::ranges::all_of(version, [](char ch) { return ch >= 32 && ch < 127; })) invalid();
    const auto result = std::string(decoder) + " " + std::string(version);
    if (decoder == "Apple's decoder" && option == "apple" && json_object_object_length(check) == 3) return result;
    if (decoder != "FFmpeg" || str(check, "sha256").size() != 64 || json_object_object_length(check) != 4) invalid();
    return result + "\n" + path(check, "option");
}

std::string verification_scope(Value body, Value native, const char* adjacent, bool picture_fix=true) {
    Value picture = nullptr, check = nullptr;
    const bool checked = json_object_object_get_ex(body, "picture_check", &check);
    const bool dependent = json_object_object_get_ex(native, "picture", &picture)
        && (!dependent_encoding(picture).empty() || !undecoded_mxf(picture).empty());
    if (dependent) {
        const auto codec = str(picture, "codec");
        const bool d10 = std::ranges::find(d10_formats, codec) != d10_formats.end();
        const bool uhd_avc = std::ranges::find(uhd_avc_formats, codec) != uhd_avc_formats.end();
        if (picture_fix && (d10 || uhd_avc) && (!checked || str(check, "decoder") != "FFmpeg")) invalid();
        if (d10 && !picture_fix && !checked) return "Picture copied unchanged. Verify the routed and retained sound.";
    }
    if (checked && !dependent) invalid();
    if (checked)
        return "Every coded picture, its order and its time. " + std::string(str(check, "decoder"))
            + " also decodes and compares every picture. Play both cuts yourself too.\n\nDecoder\n" + checking_decoder(check);
    if (dependent)
        return "Every coded picture, its order and its time. Hot/Splice can't decode " + std::string(str(picture, "codec"))
            + ", so play both cuts yourself.";
    return json_object_get_boolean(field(body, "full_decode", json_type_boolean)) ? "Every picture" : adjacent;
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
    if (const auto undecoded = undecoded_mxf(picture); !undecoded.empty()) {
        encoding = undecoded;
    } else if (!json_object_object_get_ex(picture, "cid", &unused)) {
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
        + color + linked + "\n\nSupport\nCheck the result in your editing system before delivery.";
}

std::string pse_note(Value native,bool mxf_picture) {
    Value setting=nullptr;
    if (!json_object_object_get_ex(native,"pse_not_tested",&setting)) return {};
    if (!mxf_picture || !json_object_is_type(setting,json_type_boolean) || !json_object_get_boolean(setting)) invalid();
    return "\n\nPSE\nMark the UK DPP PSE result Not tested. Run PSE on the repaired programme.";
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
    bool picture_fix=false;
    for (size_t i=0;i<json_object_array_length(edits);++i) {
        const auto edit=json_object_array_get_idx(edits,i);
        result+="\n\nFix "+std::to_string(i+1)+" donor\n"+path(field(edit,"donor",json_type_object),"path")+"\n";
        const auto kind=str(edit,"kind");
        if (kind=="picture") {
            picture_fix=true;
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
    json_object* container=nullptr;
    if (json_object_object_get_ex(native,"container",&container)) {
        if (str(native,"container")!="MXF") invalid();
        result+=mxf_details(native);
    }
    return result+pse_note(native,container && picture_fix)+"\n\nOutput\n"+path(body,"destination")+"\n\nCLI\n"+path(body,"cli")+master_warning(native)+"\n\nVerify\n"+
        verification_scope(body,native,"Exact media and the picture fixes and their adjacent frames",picture_fix);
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
        const auto tag = str(picture, "sample_entry"), container = str(picture, "container");
        const auto depth = json_object_get_int64(field(picture, "bit_depth", json_type_int));
        const auto dependent = dependent_encoding(picture);
        if ((container != "QuickTime MOV" && dependent.empty())
            || str(native.get(), "identity_policy") != "preserve_master") invalid();
        std::string encoding;
        if (!dependent.empty()) {
            encoding = dependent;
        } else if (tag == "CFHD") {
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
        if (dependent.empty()) encoding += ", " + std::to_string(depth) + "-bit";
        picture_details = "\n\nFormat\n" + std::string(container) + ", " + encoding + label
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
        + pse_note(native.get(),version==5)
        + "\n\nAudio\nKeep all master channels"
        + "\n\nOutput\n" + path(body.get(), "destination")
        + "\n\nCLI\n" + path(body.get(), "cli")
        + master_warning(native.get())
        + "\n\nVerify\n" + verification_scope(body.get(), native.get(), "Patch and adjacent pictures"),false};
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
