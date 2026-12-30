// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include <array>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

namespace patch::platform {

using Handle = intptr_t;
constexpr Handle invalid_handle = -1;

struct FileInfo {
    uint64_t size{}, device{}, inode{}, inode_high{};
    uint64_t modified{}, modified_fraction{}, changed{}, changed_fraction{};
    bool same_file(const FileInfo& other) const;
    bool same_snapshot(const FileInfo& other) const;
};

Handle open_input(const std::filesystem::path& path);
Handle open_readback(Handle handle);
void close(Handle handle) noexcept;

class UniqueHandle {
public:
    explicit UniqueHandle(Handle handle) : value_(handle) {}
    ~UniqueHandle() { close(value_); }
    UniqueHandle(const UniqueHandle&) = delete;
    UniqueHandle& operator=(const UniqueHandle&) = delete;
    Handle get() const { return value_; }
private:
    Handle value_;
};

FileInfo file_info(Handle handle);
size_t read_at(Handle handle,uint64_t offset,uint8_t* data,size_t size);
size_t append(Handle handle,const uint8_t* data,size_t size);
void flush_file(Handle handle);

class Sha256 {
public:
    Sha256();
    ~Sha256();
    Sha256(const Sha256&) = delete;
    Sha256& operator=(const Sha256&) = delete;
    void update(const uint8_t* data,size_t size);
    std::array<uint8_t,32> finish();
private:
    void* state_{};
};

struct Attribute {
    std::string name;
    std::vector<uint8_t> value;
    uint32_t kind{}, flags{};
    bool controls_permissions{};
    bool operator==(const Attribute&) const = default;
};
std::vector<Attribute> attributes(Handle handle);
void set_attributes(Handle handle,const std::vector<Attribute>& values);

uint64_t random_name_value();

class Directory {
public:
    explicit Directory(const std::filesystem::path& path);
    ~Directory();
    Directory(const Directory&) = delete;
    Directory& operator=(const Directory&) = delete;
    bool exists(std::string_view name) const;
    void begin_staging();
    Handle create(std::string_view name,bool private_file) const;
    bool remove_if_owned(const std::string& name,Handle owner) const noexcept;
    FileInfo info(std::string_view name) const;
    FileInfo identity() const;
    void remember_public_permissions(Handle normal_file);
    void make_public(Handle file,const std::vector<Attribute>& permission_attributes) const;
    void check_space(uint64_t bytes) const;
    void check_preview(uint64_t bytes) const;
    bool rename_exclusive(std::string_view from,std::string_view to,Handle owner,std::string_view operation) const;
    void flush() const;
private:
    Handle handle_{invalid_handle};
#ifdef _WIN32
    std::filesystem::path path_;
    std::vector<uint8_t> public_acl_;
#else
    uint32_t mode_{};
#ifdef __APPLE__
    void* public_acl_{};
#endif
    Handle staging_{invalid_handle};
    std::string staging_name_;
    Handle source_directory() const { return staging_==invalid_handle ? handle_ : staging_; }
#endif
};

std::filesystem::path from_utf8(std::string_view path);
std::string to_utf8(const std::filesystem::path& path);
// Return a text file's bytes as UTF-8. Windows PowerShell 5.1 saves redirected text as UTF-16 with a byte order mark.
std::string decode_text(std::string bytes);
// Escape every non-ASCII character in valid JSON. The text then survives a console with another code page.
std::string ascii_json(std::string_view json);

}
