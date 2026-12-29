// SPDX-License-Identifier: GPL-3.0-only
#include "approval.hpp"

#include <json-c/json.h>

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
    if (!parser || text.empty() || text.size() > input_limit) invalid();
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

std::string review(std::string_view statement) {
    const auto signed_plan = parse(statement);
    if (str(signed_plan.get(), "purpose") != "HotSplice picture approval v1") invalid();
    const auto body = parse(str(signed_plan.get(), "body"));
    const auto native = parse(str(field(body.get(), "native", json_type_object), "plan_text"));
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
    return "Master\n" + path(field(native.get(), "master", json_type_object), "path")
        + "\n\nDonor\n" + path(field(native.get(), "donor", json_type_object), "path")
        + "\n\nFrames (inclusive)\n" + range
        + "\n\nAudio\nKeep all master channels"
        + "\n\nOutput\n" + path(body.get(), "destination")
        + "\n\nVerify\n" + (json_object_get_boolean(field(body.get(), "full_decode", json_type_boolean))
                            ? "Every picture" : "Patch and adjacent pictures");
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
            write_hex(approval::sign(statement, review(statement), enrollment));
        } else if (approval::verify(statement, enrollment, unhex(str(packet.get(), "receipt")))) {
            std::cout << "ok\n";
        } else {
            return approval::declined;
        }
        return 0;
    } catch (const approval::OperationError& error) {
        return error.status;
    } catch (const std::exception&) {
        return approval::unavailable;
    }
}
