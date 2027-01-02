// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include <array>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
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

// Another program has the file open and won't let anyone else read it.
class FileInUse : public std::system_error {
public:
    FileInUse(std::error_code code,const std::string& name)
        : std::system_error(code),message_(name+" is in use by another program. Close it there, or wait until that program has finished, then try again.") {}
    const char* what() const noexcept override { return message_.c_str(); }
private:
    std::string message_;
};

// On Windows, nobody can rename or delete the file until it's closed again.
Handle open_input(const std::filesystem::path& path);
// For files that may turn out to be someone else's. Everybody can still rename or delete them.
Handle open_shared(const std::filesystem::path& path);
Handle open_readback(Handle handle);
void close(Handle handle) noexcept;

class UniqueHandle {
public:
    explicit UniqueHandle(Handle handle) : value_(handle) {}
    ~UniqueHandle() { close(value_); }
    UniqueHandle(const UniqueHandle&) = delete;
    UniqueHandle& operator=(const UniqueHandle&) = delete;
    Handle get() const { return value_; }
    Handle release() { return std::exchange(value_,invalid_handle); }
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

// Runs another program with an open file as its input. Everything it prints, errors included, comes back in one stream.
class Program {
public:
    Program(const std::filesystem::path& program,const std::vector<std::string>& arguments,Handle input);
    ~Program(); // stops the program if it's still running, and waits until it has let go of its files
    Program(const Program&) = delete;
    Program& operator=(const Program&) = delete;
    // Nothing if the program is quiet for this long, and zero bytes once it has closed its output.
    std::optional<size_t> read(char* data,size_t size,int milliseconds);
    // The exit status, or nothing if the program is still running after this long.
    std::optional<int> wait(int milliseconds);
private:
    Handle output_{invalid_handle};
    intptr_t process_{};
#ifdef _WIN32
    Handle job_{invalid_handle};
#endif
};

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
