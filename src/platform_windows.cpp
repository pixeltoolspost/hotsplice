// SPDX-License-Identifier: GPL-3.0-only
#include "platform.hpp"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <aclapi.h>
#include <bcrypt.h>
#include <sddl.h>

#include <algorithm>
#include <cstring>
#include <limits>
#include <memory>
#include <stdexcept>
#include <system_error>
#include <tuple>

namespace patch::platform {
namespace {

HANDLE native(Handle handle) { return reinterpret_cast<HANDLE>(handle); }
Handle portable(HANDLE handle) { return reinterpret_cast<Handle>(handle); }

[[noreturn]] void windows_error(std::string_view operation,DWORD error=GetLastError()) {
    throw std::system_error(int(error),std::system_category(),std::string(operation));
}

void windows_ok(bool ok,std::string_view operation) {
    if (!ok) windows_error(operation);
}

void bcrypt_ok(NTSTATUS status,std::string_view operation) {
    if (status<0)
        throw std::runtime_error(std::string(operation)+": Windows status "+std::to_string(status));
}

std::wstring native_path(const std::filesystem::path& path) {
    auto preferred=path;
    auto name=preferred.make_preferred().native();
    if (name.starts_with(L"\\\\.\\"))
        throw std::runtime_error("device paths are unsupported");
    if (name.starts_with(L"\\\\?\\")) {
        if (name.starts_with(L"\\\\?\\UNC\\") ||
            (name.size()>=7 && name[5]==L':' && name[6]==L'\\')) return name;
        throw std::runtime_error("unsupported extended path");
    }
    DWORD size=GetFullPathNameW(name.c_str(),0,nullptr,nullptr);
    windows_ok(size!=0,"size absolute path");
    std::wstring full(size,L'\0');
    DWORD actual=GetFullPathNameW(name.c_str(),size,full.data(),nullptr);
    windows_ok(actual!=0 && actual<size,"resolve absolute path");
    full.resize(actual);
    name=std::move(full);
    if (name.starts_with(L"\\\\")) return L"\\\\?\\UNC\\"+name.substr(2);
    return L"\\\\?\\"+name;
}

std::filesystem::path child(const std::filesystem::path& dir,std::string_view leaf) {
    if (leaf.empty() || leaf.find_first_of("/\\:")!=std::string_view::npos ||
        leaf.back()=='.' || leaf.back()==' ')
        throw std::runtime_error("invalid Windows destination leaf");
    return dir/from_utf8(leaf);
}

constexpr DWORD read_share=FILE_SHARE_READ|FILE_SHARE_WRITE;
constexpr DWORD write_share=read_share|FILE_SHARE_DELETE;

Handle open_existing(const std::filesystem::path& path,DWORD access,DWORD sharing) {
    return portable(CreateFileW(native_path(path).c_str(),access,sharing,nullptr,OPEN_EXISTING,
                               FILE_FLAG_OPEN_REPARSE_POINT|FILE_FLAG_OVERLAPPED,nullptr));
}

std::wstring resolved_directory(Handle handle) {
    DWORD size=GetFinalPathNameByHandleW(native(handle),nullptr,0,FILE_NAME_NORMALIZED);
    windows_ok(size!=0,"size destination directory path");
    std::wstring result(size,L'\0');
    DWORD actual=GetFinalPathNameByHandleW(native(handle),result.data(),size,FILE_NAME_NORMALIZED);
    windows_ok(actual!=0 && actual<size,"resolve destination directory path");
    result.resize(actual);
    return result;
}

struct FreeLocal {
    void operator()(void* memory) const { LocalFree(memory); }
};
using LocalMemory=std::unique_ptr<void,FreeLocal>;

LocalMemory private_descriptor() {
    HANDLE token{};
    windows_ok(OpenProcessToken(GetCurrentProcess(),TOKEN_QUERY,&token)!=0,"open process token");
    UniqueHandle owned(portable(token));
    DWORD size=0;
    GetTokenInformation(token,TokenUser,nullptr,0,&size);
    windows_ok(size!=0,"size token user");
    std::vector<uint8_t> buffer(size);
    windows_ok(GetTokenInformation(token,TokenUser,buffer.data(),size,&size)!=0,"get token user");
    auto* user=reinterpret_cast<const TOKEN_USER*>(buffer.data());
    wchar_t* sid{};
    windows_ok(ConvertSidToStringSidW(user->User.Sid,&sid)!=0,"encode creator SID");
    LocalMemory sid_memory(sid);
    std::wstring sddl=L"D:P(A;;FA;;;SY)(A;;FA;;;";
    sddl+=sid;
    sddl+=L")";
    PSECURITY_DESCRIPTOR descriptor{};
    windows_ok(ConvertStringSecurityDescriptorToSecurityDescriptorW(
                   sddl.c_str(),SDDL_REVISION_1,&descriptor,nullptr)!=0,
               "make private staging permissions");
    return LocalMemory(descriptor);
}

size_t read_at_impl(Handle handle,uint64_t offset,uint8_t* bytes,size_t count) {
    DWORD requested=static_cast<DWORD>(std::min<size_t>(count,std::numeric_limits<DWORD>::max()));
    UniqueHandle event(portable(CreateEventW(nullptr,TRUE,FALSE,nullptr)));
    if (!native(event.get())) windows_error("create I/O event");
    OVERLAPPED request{};
    request.Offset=static_cast<DWORD>(offset);
    request.OffsetHigh=static_cast<DWORD>(offset>>32);
    request.hEvent=native(event.get());
    DWORD done=0;
    BOOL result=ReadFile(native(handle),bytes,requested,&done,&request);
    if (!result) {
        DWORD error=GetLastError();
        if (error==ERROR_HANDLE_EOF) return 0;
        if (error!=ERROR_IO_PENDING) windows_error("read",error);
        if (!GetOverlappedResultEx(native(handle),&request,&done,60000,FALSE)) {
            error=GetLastError();
            if (error==WAIT_TIMEOUT) {
                // The buffer and OVERLAPPED must remain alive through cancellation completion.
                CancelIoEx(native(handle),&request);
                GetOverlappedResult(native(handle),&request,&done,TRUE);
            }
            if (error==ERROR_HANDLE_EOF) return 0;
            windows_error("read",error);
        }
    }
    return done;
}

struct HashState {
    BCRYPT_ALG_HANDLE algorithm{};
    BCRYPT_HASH_HANDLE hash{};
    std::vector<uint8_t> object;
    ~HashState() {
        if (hash) BCryptDestroyHash(hash);
        if (algorithm) BCryptCloseAlgorithmProvider(algorithm,0);
    }
};

constexpr DWORD stream_header_size=static_cast<DWORD>(offsetof(WIN32_STREAM_ID,cStreamName));

struct BackupContext {
    HANDLE handle;
    bool writing;
    void* context{};
    ~BackupContext() {
        if (!context) return;
        DWORD ignored=0;
        if (writing) BackupWrite(handle,nullptr,0,&ignored,TRUE,FALSE,&context);
        else BackupRead(handle,nullptr,0,&ignored,TRUE,FALSE,&context);
    }
    DWORD transfer(uint8_t* data,DWORD count) {
        DWORD actual=0;
        BOOL result=writing?BackupWrite(handle,data,count,&actual,FALSE,FALSE,&context):
                            BackupRead(handle,data,count,&actual,FALSE,FALSE,&context);
        windows_ok(result!=0,writing?"copy file metadata stream":"read file metadata stream");
        return actual;
    }
    void exact(uint8_t* data,size_t count) {
        while (count) {
            DWORD actual=transfer(data,static_cast<DWORD>(std::min<size_t>(count,1024*1024)));
            if (!actual) throw std::runtime_error("short file metadata stream");
            data+=actual;
            count-=actual;
        }
    }
    void skip(uint64_t count) {
        if (!count) return;
        DWORD low=0,high=0;
        windows_ok(BackupSeek(handle,static_cast<DWORD>(count),static_cast<DWORD>(count>>32),
                              &low,&high,&context)!=0,"skip file data stream");
        if ((uint64_t(high)<<32 | low)!=count) throw std::runtime_error("short file metadata seek");
    }
};

Handle reopen_reader(Handle handle,DWORD flags) {
    auto result=ReOpenFile(native(handle),GENERIC_READ,write_share,flags);
    windows_ok(result!=INVALID_HANDLE_VALUE,"reopen file for reading");
    return portable(result);
}

}

Handle open_input(const std::filesystem::path& path) {
    auto file=open_existing(path,GENERIC_READ,read_share);
    windows_ok(file!=invalid_handle,"open");
    return file;
}

Handle open_readback(Handle handle) {
    return reopen_reader(handle,FILE_FLAG_OVERLAPPED);
}

static Handle duplicate(Handle handle) {
    HANDLE copy{};
    auto process=GetCurrentProcess();
    windows_ok(DuplicateHandle(process,native(handle),process,&copy,0,FALSE,DUPLICATE_SAME_ACCESS)!=0,
               "duplicate file handle");
    return portable(copy);
}

void close(Handle handle) noexcept {
    if (handle!=invalid_handle && handle!=0) CloseHandle(native(handle));
}

static FileInfo handle_identity(Handle handle) {
    FILE_ID_INFO id{};
    windows_ok(GetFileInformationByHandleEx(native(handle),FileIdInfo,&id,sizeof id)!=0,"read file ID");
    FileInfo result{.device=id.VolumeSerialNumber};
    std::memcpy(&result.inode,id.FileId.Identifier,sizeof result.inode);
    std::memcpy(&result.inode_high,id.FileId.Identifier+sizeof result.inode,sizeof result.inode_high);
    return result;
}

FileInfo file_info(Handle handle) {
    FILE_ATTRIBUTE_TAG_INFO tag{};
    FILE_STANDARD_INFO standard{};
    FILE_BASIC_INFO basic{};
    auto file=native(handle);
    if (GetFileType(file)!=FILE_TYPE_DISK) throw std::runtime_error("expected a regular file");
    windows_ok(GetFileInformationByHandleEx(file,FileAttributeTagInfo,&tag,sizeof tag)!=0,
               "read file attributes");
    if (tag.FileAttributes & (FILE_ATTRIBUTE_DIRECTORY|FILE_ATTRIBUTE_REPARSE_POINT))
        throw std::runtime_error("expected a regular file without a reparse point");
    windows_ok(GetFileInformationByHandleEx(file,FileStandardInfo,&standard,sizeof standard)!=0,
               "read file size");
    windows_ok(GetFileInformationByHandleEx(file,FileBasicInfo,&basic,sizeof basic)!=0,
               "read file timestamps");
    if (standard.EndOfFile.QuadPart<0) throw std::runtime_error("invalid file size");
    auto info=handle_identity(handle);
    info.size=uint64_t(standard.EndOfFile.QuadPart);
    info.modified=uint64_t(basic.LastWriteTime.QuadPart);
    info.changed=uint64_t(basic.ChangeTime.QuadPart);
    return info;
}

size_t read_at(Handle handle,uint64_t offset,uint8_t* data,size_t size) {
    return read_at_impl(handle,offset,data,size);
}

size_t append(Handle handle,const uint8_t* data,size_t size) {
    DWORD requested=static_cast<DWORD>(std::min<size_t>(size,std::numeric_limits<DWORD>::max()));
    OVERLAPPED end_of_file{};
    end_of_file.Offset=MAXDWORD;
    end_of_file.OffsetHigh=MAXDWORD;
    DWORD done=0;
    windows_ok(WriteFile(native(handle),data,requested,&done,&end_of_file)!=0,"append media");
    return done;
}

void flush_file(Handle handle) {
    windows_ok(FlushFileBuffers(native(handle))!=0,"flush verified media");
}

Sha256::Sha256() {
    auto state=std::make_unique<HashState>();
    bcrypt_ok(BCryptOpenAlgorithmProvider(&state->algorithm,BCRYPT_SHA256_ALGORITHM,nullptr,0),
              "open SHA-256 provider");
    DWORD size=0,actual=0;
    bcrypt_ok(BCryptGetProperty(state->algorithm,BCRYPT_OBJECT_LENGTH,
                               reinterpret_cast<PUCHAR>(&size),sizeof size,&actual,0),
              "size SHA-256 state");
    state->object.resize(size);
    bcrypt_ok(BCryptCreateHash(state->algorithm,&state->hash,state->object.data(),size,nullptr,0,0),
              "initialize SHA-256");
    state_=state.release();
}

Sha256::~Sha256() { delete static_cast<HashState*>(state_); }
void Sha256::update(const uint8_t* data,size_t size) {
    bcrypt_ok(BCryptHashData(static_cast<HashState*>(state_)->hash,const_cast<PUCHAR>(data),
                             static_cast<ULONG>(size),0),"update SHA-256");
}
std::array<uint8_t,32> Sha256::finish() {
    std::array<uint8_t,32> value{};
    bcrypt_ok(BCryptFinishHash(static_cast<HashState*>(state_)->hash,value.data(),
                               static_cast<ULONG>(value.size()),0),"finish SHA-256");
    return value;
}

std::vector<Attribute> attributes(Handle handle) {
    UniqueHandle input(reopen_reader(handle,FILE_FLAG_BACKUP_SEMANTICS));
    BackupContext stream{native(input.get()),false};
    std::vector<Attribute> values;
    for (;;) {
        WIN32_STREAM_ID header{};
        DWORD n=stream.transfer(reinterpret_cast<uint8_t*>(&header),stream_header_size);
        if (!n) break;
        if (n!=stream_header_size || header.Size.QuadPart<0 ||
            header.dwStreamNameSize%sizeof(wchar_t)!=0 || header.dwStreamNameSize>65536)
            throw std::runtime_error("invalid file metadata stream header");
        std::wstring name(header.dwStreamNameSize/sizeof(wchar_t),L'\0');
        stream.exact(reinterpret_cast<uint8_t*>(name.data()),header.dwStreamNameSize);
        const auto size=uint64_t(header.Size.QuadPart);
        if (header.dwStreamId!=BACKUP_ALTERNATE_DATA && header.dwStreamId!=BACKUP_EA_DATA) {
            stream.skip(size);
            continue;
        }
        if (size>std::numeric_limits<size_t>::max())
            throw std::runtime_error("file metadata stream is too large");
        Attribute item{header.dwStreamId==BACKUP_EA_DATA?"NTFS extended attributes":
                           to_utf8(std::filesystem::path(name)),{},header.dwStreamId,
                       header.dwStreamAttributes};
        item.value.resize(size_t(size));
        stream.exact(item.value.data(),item.value.size());
        values.push_back(std::move(item));
    }
    std::sort(values.begin(),values.end(),[](const Attribute& a,const Attribute& b) {
        return std::tie(a.kind,a.name)<std::tie(b.kind,b.name);
    });
    return values;
}

void set_attributes(Handle handle,const std::vector<Attribute>& values) {
    if (values.empty()) return;
    BackupContext stream{native(handle),true};
    for (const auto& attr : values) {
        if (attr.kind!=BACKUP_ALTERNATE_DATA && attr.kind!=BACKUP_EA_DATA)
            throw std::runtime_error("unsupported output metadata stream");
        WIN32_STREAM_ID header{};
        header.dwStreamId=attr.kind;
        header.dwStreamAttributes=attr.flags;
        header.Size.QuadPart=static_cast<LONGLONG>(attr.value.size());
        std::wstring name=attr.kind==BACKUP_ALTERNATE_DATA?from_utf8(attr.name).native():L"";
        constexpr std::wstring_view data_suffix=L":$DATA";
        if (attr.kind==BACKUP_ALTERNATE_DATA &&
            (!name.starts_with(L":") || !name.ends_with(data_suffix) ||
             name.size()<=1+data_suffix.size() || name.find(L':',1)!=name.size()-data_suffix.size() ||
             name.find(L'\0')!=std::wstring::npos))
            throw std::runtime_error("invalid named output metadata stream");
        header.dwStreamNameSize=static_cast<DWORD>(name.size()*sizeof(wchar_t));
        stream.exact(reinterpret_cast<uint8_t*>(&header),stream_header_size);
        stream.exact(reinterpret_cast<uint8_t*>(name.data()),header.dwStreamNameSize);
        stream.exact(const_cast<uint8_t*>(attr.value.data()),attr.value.size());
    }
}

uint64_t random_name_value() {
    uint64_t value{};
    bcrypt_ok(BCryptGenRandom(nullptr,reinterpret_cast<PUCHAR>(&value),sizeof value,
                             BCRYPT_USE_SYSTEM_PREFERRED_RNG),"get random temporary name");
    return value;
}

Directory::Directory(const std::filesystem::path& path) {
    // Omitting share-delete keeps this directory anchored while child paths are used.
    UniqueHandle anchor(portable(CreateFileW(native_path(path).c_str(),FILE_READ_ATTRIBUTES,
                                             read_share,nullptr,OPEN_EXISTING,
                                             FILE_FLAG_BACKUP_SEMANTICS,nullptr)));
    windows_ok(anchor.get()!=invalid_handle,"open destination directory");
    path_=resolved_directory(anchor.get());
    handle_=duplicate(anchor.get());
}

Directory::~Directory() { close(handle_); }

bool Directory::exists(std::string_view name) const {
    DWORD attr=GetFileAttributesW(native_path(child(path_,name)).c_str());
    if (attr!=INVALID_FILE_ATTRIBUTES) return true;
    DWORD error=GetLastError();
    if (error!=ERROR_FILE_NOT_FOUND && error!=ERROR_PATH_NOT_FOUND) windows_error("check destination",error);
    return false;
}

void Directory::begin_staging() {
    // The private file DACL and handle-based rename protect the staged entry.
}

Handle Directory::create(std::string_view name,bool private_file) const {
    LocalMemory descriptor=private_file?private_descriptor():LocalMemory{};
    SECURITY_ATTRIBUTES security{sizeof security,descriptor.get(),FALSE};
    // Keep the creation handle synchronous for BackupWrite.
    auto handle=portable(CreateFileW(native_path(child(path_,name)).c_str(),
                                     GENERIC_READ|GENERIC_WRITE|WRITE_DAC|DELETE,write_share,
                                     private_file?&security:nullptr,CREATE_NEW,
                                     FILE_FLAG_OPEN_REPARSE_POINT,nullptr));
    if (handle==invalid_handle) {
        DWORD error=GetLastError();
        if (error!=ERROR_FILE_EXISTS && error!=ERROR_ALREADY_EXISTS)
            windows_error("create sibling temporary file",error);
    }
    return handle;
}

bool Directory::remove_if_owned(const std::string& name,Handle owner) const noexcept {
    try {
        if (!info(name).same_file(file_info(owner))) return false;
        FILE_DISPOSITION_INFO remove{TRUE};
        return SetFileInformationByHandle(native(owner),FileDispositionInfo,&remove,sizeof(remove))!=0;
    } catch (...) { return false; }
}

FileInfo Directory::identity() const {
    return handle_identity(handle_);
}

FileInfo Directory::info(std::string_view name) const {
    UniqueHandle handle(open_existing(child(path_,name),FILE_READ_ATTRIBUTES,write_share));
    windows_ok(handle.get()!=invalid_handle,"stat temporary name");
    return file_info(handle.get());
}

void Directory::remember_public_permissions(Handle normal_file) {
    PACL acl{};
    PSECURITY_DESCRIPTOR descriptor{};
    DWORD result=GetSecurityInfo(native(normal_file),SE_FILE_OBJECT,DACL_SECURITY_INFORMATION,
                                 nullptr,nullptr,&acl,nullptr,&descriptor);
    if (result!=ERROR_SUCCESS) windows_error("read normal output permissions",result);
    LocalMemory owner(descriptor);
    if (acl) public_acl_.assign(reinterpret_cast<uint8_t*>(acl),
                               reinterpret_cast<uint8_t*>(acl)+acl->AclSize);
}

void Directory::make_public(Handle file,const std::vector<Attribute>& permission_attributes) const {
    set_attributes(file,permission_attributes);
    auto* acl=public_acl_.empty()?nullptr:reinterpret_cast<PACL>(const_cast<uint8_t*>(public_acl_.data()));
    DWORD result=SetSecurityInfo(native(file),SE_FILE_OBJECT,
                                DACL_SECURITY_INFORMATION|UNPROTECTED_DACL_SECURITY_INFORMATION,
                                nullptr,nullptr,acl,nullptr);
    if (result!=ERROR_SUCCESS) windows_error("set verified output permissions",result);
}

void Directory::check_space(uint64_t bytes) const {
    ULARGE_INTEGER available{};
    windows_ok(GetDiskFreeSpaceExW(native_path(path_).c_str(),&available,nullptr,nullptr)!=0,
               "check destination free space");
    if (bytes>available.QuadPart) windows_error("preflight destination free space",ERROR_DISK_FULL);
}

void Directory::check_preview(uint64_t bytes) const {
    check_space(bytes);
}

bool Directory::rename_exclusive(std::string_view from,std::string_view to,Handle owner,std::string_view operation) const {
    const auto identity=file_info(owner);
    if (!info(from).same_file(identity)) throw std::runtime_error("The staged name no longer refers to the verified file.");
    const auto destination=native_path(child(path_,to));
    const auto bytes=DWORD(destination.size()*sizeof(wchar_t));
    const auto size=DWORD(sizeof(FILE_RENAME_INFO)+bytes);
    LocalMemory memory(LocalAlloc(LPTR,size));
    if (!memory.get()) throw std::bad_alloc();
    auto* rename=static_cast<FILE_RENAME_INFO*>(memory.get());
    rename->ReplaceIfExists=FALSE;
    rename->FileNameLength=bytes;
    std::memcpy(rename->FileName,destination.data(),bytes);
    if (SetFileInformationByHandle(native(owner),FileRenameInfo,rename,size)) {
        if (!info(to).same_file(identity)) throw std::runtime_error("The destination name changed during publication. Check the output before use.");
        return true;
    }
    DWORD error=GetLastError();
    if (error==ERROR_FILE_EXISTS || error==ERROR_ALREADY_EXISTS) return false;
    windows_error(operation,error);
}

void Directory::flush() const {
    // Windows flushes the verified file before the handle-based rename.
}

}
