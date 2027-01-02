// SPDX-License-Identifier: GPL-3.0-only
#include "platform.hpp"
#include <algorithm>
#include <cerrno>
#include <cstdlib>
#include <fcntl.h>
#include <poll.h>
#include <spawn.h>
#include <csignal>
#include <sys/wait.h>
#include <cstdio>
#include <cstring>
#include <stdexcept>
#include <system_error>
#include <sys/stat.h>
#include <sys/xattr.h>
#include <unistd.h>

#ifdef __APPLE__
#include <CommonCrypto/CommonDigest.h>
#include <sys/acl.h>
#include <sys/mount.h>
#else
extern "C" {
#include <libavutil/mem.h>
#include <libavutil/sha.h>
}
#include <sys/random.h>
#include <sys/statvfs.h>
#endif

extern char** environ;

namespace patch::platform {
namespace {

void system_ok(bool ok,std::string_view operation) {
    if (!ok) throw std::system_error(errno,std::generic_category(),std::string(operation));
}

int descriptor(Handle handle) { return static_cast<int>(handle); }

bool same_directory(const struct stat& expected,const struct stat& actual) {
    return S_ISDIR(actual.st_mode) && expected.st_dev==actual.st_dev && expected.st_ino==actual.st_ino;
}

bool remove_staging_directory(int parent,const std::string& name,const struct stat& owned) noexcept {
    struct stat named{};
    if (fstatat(parent,name.c_str(),&named,AT_SYMLINK_NOFOLLOW)!=0) return errno==ENOENT;
    return same_directory(owned,named) && (unlinkat(parent,name.c_str(),AT_REMOVEDIR)==0 || errno==ENOENT);
}

FileInfo status(const struct stat& value) {
    if (!S_ISREG(value.st_mode) || value.st_size<0)
        throw std::runtime_error("expected a regular file");
#ifdef __APPLE__
    const auto modified=value.st_mtimespec;
    const auto changed=value.st_ctimespec;
#else
    const auto modified=value.st_mtim;
    const auto changed=value.st_ctim;
#endif
    return {uint64_t(value.st_size),uint64_t(value.st_dev),uint64_t(value.st_ino),0,
            uint64_t(modified.tv_sec),uint64_t(modified.tv_nsec),
            uint64_t(changed.tv_sec),uint64_t(changed.tv_nsec)};
}

ssize_t list_attributes(int fd,char* names,size_t size) {
#ifdef __APPLE__
    return flistxattr(fd,names,size,0);
#else
    return flistxattr(fd,names,size);
#endif
}

ssize_t read_attribute(int fd,const char* name,void* value,size_t size) {
#ifdef __APPLE__
    return fgetxattr(fd,name,value,size,0,0);
#else
    return fgetxattr(fd,name,value,size);
#endif
}

}

Handle open_input(const std::filesystem::path& path) {
    int fd=open(path.c_str(),O_RDONLY|O_CLOEXEC|O_NOFOLLOW|O_NONBLOCK);
    system_ok(fd>=0,"open");
    return fd;
}

Handle open_shared(const std::filesystem::path& path) { return open_input(path); }

Handle open_readback(Handle handle) {
    int fd=fcntl(descriptor(handle),F_DUPFD_CLOEXEC,0);
    system_ok(fd>=0,"duplicate file handle");
    return fd;
}

void close(Handle handle) noexcept {
    if (handle!=invalid_handle) ::close(descriptor(handle));
}

Program::Program(const std::filesystem::path& program,const std::vector<std::string>& arguments,Handle input) {
    int ends[2];
    system_ok(pipe(ends)==0,"create a pipe");
    UniqueHandle reader(ends[0]);
    const UniqueHandle writer(ends[1]);
    for (const auto end:ends) system_ok(fcntl(end,F_SETFD,FD_CLOEXEC)==0,"prepare a pipe");
    struct Setup {
        posix_spawn_file_actions_t files;
        posix_spawnattr_t attributes;
        Setup() { posix_spawn_file_actions_init(&files); posix_spawnattr_init(&attributes); }
        ~Setup() { posix_spawn_file_actions_destroy(&files); posix_spawnattr_destroy(&attributes); }
    } setup;
    const auto spawn_ok=[](int error) { if (error) throw std::system_error(error,std::generic_category(),"start the program"); };
    if (input==invalid_handle) spawn_ok(posix_spawn_file_actions_addopen(&setup.files,0,"/dev/null",O_RDONLY,0));
    else {
        // Reads elsewhere name their own offsets, so moving this position changes nothing for them.
        system_ok(lseek(descriptor(input),0,SEEK_SET)==0,"rewind a file");
        spawn_ok(posix_spawn_file_actions_adddup2(&setup.files,descriptor(input),0));
    }
    spawn_ok(posix_spawn_file_actions_adddup2(&setup.files,ends[1],1));
    spawn_ok(posix_spawn_file_actions_adddup2(&setup.files,ends[1],2));
#ifdef __APPLE__
    spawn_ok(posix_spawnattr_setflags(&setup.attributes,POSIX_SPAWN_CLOEXEC_DEFAULT));
#endif
    const auto name=program.string();
    std::vector<char*> argv{const_cast<char*>(name.c_str())};
    for (const auto& argument:arguments) argv.push_back(const_cast<char*>(argument.c_str()));
    argv.push_back(nullptr);
    std::vector<char*> environment;
    // FFREPORT makes FFmpeg write a log file into the current folder.
    for (auto** entry=environ;entry && *entry;++entry)
        if (std::strncmp(*entry,"FFREPORT=",9)) environment.push_back(*entry);
    environment.push_back(nullptr);
    pid_t child{};
    spawn_ok(posix_spawn(&child,name.c_str(),&setup.files,&setup.attributes,argv.data(),environment.data()));
    process_=child;
    output_=reader.release();
}

Program::~Program() {
    close(output_);
    if (process_) {
        kill(pid_t(process_),SIGKILL);
        while (waitpid(pid_t(process_),nullptr,0)<0 && errno==EINTR) {}
    }
}

std::optional<size_t> Program::read(char* data,size_t size,int milliseconds) {
    pollfd ready{descriptor(output_),POLLIN,0};
    const auto count=poll(&ready,1,milliseconds);
    if (count==0 || (count<0 && errno==EINTR)) return {};
    system_ok(count>0,"wait for a program");
    const auto received=::read(descriptor(output_),data,size);
    if (received<0 && errno==EINTR) return {};
    system_ok(received>=0,"read from a program");
    return size_t(received);
}

std::optional<int> Program::wait(int milliseconds) {
    int status{};
    for (int waited=0;;waited+=5) {
        const auto ended=waitpid(pid_t(process_),&status,WNOHANG);
        if (ended>0) break;
        system_ok(!ended || errno==EINTR,"wait for a program");
        if (waited>=milliseconds) return {};
        usleep(5000);
    }
    process_=0;
    return WIFEXITED(status) ? WEXITSTATUS(status) : 128+(WIFSIGNALED(status) ? WTERMSIG(status) : 0);
}

FileInfo file_info(Handle handle) {
    struct stat info{};
    system_ok(fstat(descriptor(handle),&info)==0,"fstat");
    return status(info);
}

size_t read_at(Handle handle,uint64_t offset,uint8_t* data,size_t size) {
    ssize_t read;
    do {
        read=pread(descriptor(handle),data,size,off_t(offset));
    } while (read<0 && errno==EINTR);
    system_ok(read>=0,"pread");
    return size_t(read);
}

size_t append(Handle handle,const uint8_t* data,size_t size) {
    // The single writer appends in order. Keep the native file position for short writes.
    ssize_t written;
    do {
        written=write(descriptor(handle),data,size);
    } while (written<0 && errno==EINTR);
    system_ok(written>=0,"write");
    return size_t(written);
}

void flush_file(Handle handle) {
    int fd=descriptor(handle);
#ifdef __APPLE__
    if (fcntl(fd,F_FULLFSYNC)==0) return;
    if (errno!=ENOTSUP && errno!=EOPNOTSUPP && errno!=ENOTTY && errno!=EINVAL && errno!=ENOSYS)
        system_ok(false,"flush verified media (F_FULLFSYNC)");
#endif
    system_ok(fsync(fd)==0,"flush verified media");
}

#ifdef __APPLE__
Sha256::Sha256() : state_(new CC_SHA256_CTX) { CC_SHA256_Init(static_cast<CC_SHA256_CTX*>(state_)); }
Sha256::~Sha256() { delete static_cast<CC_SHA256_CTX*>(state_); }
void Sha256::update(const uint8_t* data,size_t size) {
    CC_SHA256_Update(static_cast<CC_SHA256_CTX*>(state_),data,static_cast<CC_LONG>(size));
}
std::array<uint8_t,32> Sha256::finish() {
    std::array<uint8_t,32> value{};
    CC_SHA256_Final(value.data(),static_cast<CC_SHA256_CTX*>(state_));
    return value;
}
#else
Sha256::Sha256() : state_(av_sha_alloc()) {
    if (!state_) throw std::bad_alloc();
    if (av_sha_init(static_cast<AVSHA*>(state_),256)<0) {
        av_free(state_);
        throw std::runtime_error("initialize SHA-256");
    }
}
Sha256::~Sha256() { av_free(state_); }
void Sha256::update(const uint8_t* data,size_t size) {
    av_sha_update(static_cast<AVSHA*>(state_),data,size);
}
std::array<uint8_t,32> Sha256::finish() {
    std::array<uint8_t,32> value{};
    av_sha_final(static_cast<AVSHA*>(state_),value.data());
    return value;
}
#endif

std::vector<Attribute> attributes(Handle handle) {
    int fd=descriptor(handle);
    ssize_t size=list_attributes(fd,nullptr,0);
    system_ok(size>=0,"list extended attributes");
    std::string names(size_t(size),'\0');
    if (size) {
        ssize_t actual=list_attributes(fd,names.data(),names.size());
        system_ok(actual>=0,"read extended attribute names");
        if (actual!=size) throw std::runtime_error("extended attribute names changed during read");
    }
    std::vector<Attribute> result;
    for (size_t start=0;start<names.size();) {
        auto end=names.find('\0',start);
        if (end==std::string::npos || end==start)
            throw std::runtime_error("invalid extended attribute name list");
        auto name=names.substr(start,end-start);
#ifdef __APPLE__
        // macOS sets this on new files itself and lets no program copy or remove it.
        if (name=="com.apple.provenance") {
            start=end+1;
            continue;
        }
#endif
        ssize_t count=read_attribute(fd,name.c_str(),nullptr,0);
        system_ok(count>=0,"size extended attribute "+name);
        std::vector<uint8_t> value(size_t(count),0);
        ssize_t actual=read_attribute(fd,name.c_str(),value.data(),value.size());
        system_ok(actual>=0,"read extended attribute "+name);
        if (actual!=count) throw std::runtime_error("extended attribute changed during read: "+name);
#ifdef __linux__
        bool controls_permissions=name=="system.posix_acl_access";
#else
        constexpr bool controls_permissions=false;
#endif
        result.push_back({std::move(name),std::move(value),0,0,controls_permissions});
        start=end+1;
    }
    std::sort(result.begin(),result.end(),[](const Attribute& a,const Attribute& b){return a.name<b.name;});
    return result;
}

void set_attributes(Handle handle,const std::vector<Attribute>& values) {
    int fd=descriptor(handle);
    for (const auto& attr : values) {
#ifdef __APPLE__
        int result=fsetxattr(fd,attr.name.c_str(),attr.value.data(),attr.value.size(),0,0);
#else
        int result=fsetxattr(fd,attr.name.c_str(),attr.value.data(),attr.value.size(),0);
#endif
        system_ok(result==0,"copy extended attribute "+attr.name);
    }
}

uint64_t random_name_value() {
#ifdef __APPLE__
    return uint64_t(arc4random())<<32 | arc4random();
#else
    uint64_t value{};
    size_t done=0;
    while (done<sizeof value) {
        ssize_t count=getrandom(reinterpret_cast<uint8_t*>(&value)+done,sizeof value-done,0);
        if (count<0 && errno==EINTR) continue;
        system_ok(count>0,"get random temporary name");
        done+=size_t(count);
    }
    return value;
#endif
}

Directory::Directory(const std::filesystem::path& path) {
    handle_=open(path.c_str(),O_RDONLY|O_CLOEXEC|O_DIRECTORY);
    system_ok(handle_!=invalid_handle,"open destination directory");
}

Directory::~Directory() {
#ifdef __APPLE__
    if (public_acl_) acl_free(public_acl_);
#endif
    if (staging_!=invalid_handle) {
        struct stat opened{};
        if (fstat(descriptor(staging_),&opened)==0)
            remove_staging_directory(descriptor(handle_),staging_name_,opened);
        close(staging_);
    }
    close(handle_);
}

bool Directory::exists(std::string_view name) const {
    struct stat info{};
    if (fstatat(descriptor(handle_),std::string(name).c_str(),&info,AT_SYMLINK_NOFOLLOW)==0) return true;
    system_ok(errno==ENOENT,"check destination");
    return false;
}

Handle Directory::create(std::string_view name,bool private_file) const {
    int fd=openat(descriptor(source_directory()),std::string(name).c_str(),
                  O_RDWR|O_APPEND|O_CREAT|O_EXCL|O_CLOEXEC|O_NOFOLLOW,
                  private_file?0600:0666);
    if (fd<0) system_ok(errno==EEXIST,"create sibling temporary file");
    return fd;
}

void Directory::begin_staging() {
    const auto parent=descriptor(handle_);
    for (int attempt=0;attempt<16;++attempt) {
        auto name=".media-patch-stage-"+std::to_string(random_name_value());
        if (mkdirat(parent,name.c_str(),0700)!=0) {
            system_ok(errno==EEXIST,"create private output staging directory");
            continue;
        }
        staging_name_=std::move(name);
        struct stat created{};
        system_ok(fstatat(parent,staging_name_.c_str(),&created,AT_SYMLINK_NOFOLLOW)==0,
                  "identify private output staging directory for safe cleanup");
        if (!S_ISDIR(created.st_mode) || created.st_uid!=geteuid())
            throw std::runtime_error("The staging name changed before it could be opened. Check the output directory.");
        try {
            staging_=openat(parent,staging_name_.c_str(),O_RDONLY|O_CLOEXEC|O_DIRECTORY|O_NOFOLLOW);
            system_ok(staging_!=invalid_handle,"open private output staging directory");
            struct stat opened{};
            system_ok(fstat(descriptor(staging_),&opened)==0,"check private output staging directory");
            if (!same_directory(created,opened) || opened.st_uid!=geteuid() || (opened.st_mode&0777)!=0700)
                throw std::runtime_error("The staging directory does not have private ownership and permissions.");
#ifdef __APPLE__
            auto empty_acl=acl_init(0);
            system_ok(empty_acl!=nullptr,"allocate a private staging ACL");
            const auto changed=acl_set_fd(descriptor(staging_),empty_acl);
            const auto error=errno;
            acl_free(empty_acl);
            errno=error;
            system_ok(changed==0 || error==ENOTSUP,"make the staging directory private");
#endif
        } catch (...) {
            close(staging_);
            staging_=invalid_handle;
            if (!remove_staging_directory(parent,staging_name_,created))
                throw std::runtime_error("Could not prepare or safely remove the staging directory. Check the output directory.");
            throw;
        }
        return;
    }
    throw std::runtime_error("private output staging name collision limit");
}

bool Directory::remove_if_owned(const std::string& name,Handle owner) const noexcept {
    struct stat opened{},named{};
    const auto dir=descriptor(source_directory());
    return fstat(descriptor(owner),&opened)==0 &&
           fstatat(dir,name.c_str(),&named,AT_SYMLINK_NOFOLLOW)==0 &&
           S_ISREG(named.st_mode) && opened.st_dev==named.st_dev && opened.st_ino==named.st_ino &&
           unlinkat(dir,name.c_str(),0)==0;
}

FileInfo Directory::identity() const {
    struct stat info{};
    system_ok(fstat(descriptor(handle_),&info)==0,"stat destination directory");
    return {.device=uint64_t(info.st_dev),.inode=uint64_t(info.st_ino)};
}

FileInfo Directory::info(std::string_view name) const {
    struct stat named{};
    system_ok(fstatat(descriptor(source_directory()),std::string(name).c_str(),&named,AT_SYMLINK_NOFOLLOW)==0,
              "stat temporary name");
    return status(named);
}

void Directory::remember_public_permissions(Handle normal_file) {
    struct stat info{};
    system_ok(fstat(descriptor(normal_file),&info)==0,"get normal output permissions");
    mode_=info.st_mode & 0666;
#ifdef __APPLE__
    public_acl_=acl_get_fd(descriptor(normal_file));
    system_ok(public_acl_ || errno==ENOENT || errno==ENOTSUP,"read normal output ACL");
#endif
}

void Directory::make_public(Handle file,const std::vector<Attribute>& permission_attributes) const {
    system_ok(fchmod(descriptor(file),mode_)==0,"set verified output permissions");
#ifdef __APPLE__
    if (public_acl_)
        system_ok(acl_set_fd(descriptor(file),static_cast<acl_t>(public_acl_))==0,"set verified output ACL");
#endif
    if (permission_attributes.empty()) return;
    set_attributes(file,permission_attributes);
    struct stat info{};
    system_ok(fstat(descriptor(file),&info)==0,"check verified output permissions");
    if ((info.st_mode&0777)!=mode_)
        throw std::runtime_error("master access ACL conflicts with normal destination permissions");
}

void Directory::check_space(uint64_t bytes) const {
#ifdef __APPLE__
    struct statfs space{};
    system_ok(fstatfs(descriptor(handle_),&space)==0,"check destination free space");
    uint64_t block=space.f_bsize;
#else
    struct statvfs space{};
    system_ok(fstatvfs(descriptor(handle_),&space)==0,"check destination free space");
    uint64_t block=space.f_frsize;
#endif
    if (!block) throw std::runtime_error("invalid destination filesystem block size");
    if (bytes/block+(bytes%block!=0)>space.f_bavail)
        throw std::system_error(ENOSPC,std::generic_category(),"preflight destination free space");
}

void Directory::check_preview(uint64_t bytes) const {
    const auto dir=descriptor(handle_);
    system_ok(faccessat(dir,".",W_OK|X_OK,AT_EACCESS)==0,"check destination write access");
#ifdef __APPLE__
    struct statfs volume{};
    system_ok(fstatfs(dir,&volume)==0,"check destination filesystem");
    if (std::strcmp(volume.f_fstypename,"exfat")==0)
        throw std::system_error(ENOTSUP,std::generic_category(),
            "This exFAT destination cannot safely publish a new file. Choose an APFS destination");
#endif
    check_space(bytes);
}

bool Directory::rename_exclusive(std::string_view from,std::string_view to,Handle owner,std::string_view operation) const {
    auto source=std::string(from);
    auto destination=std::string(to);
    const auto identity=file_info(owner);
    if (!info(source).same_file(identity)) throw std::runtime_error("The staged name no longer refers to the verified file.");
    const auto dir=descriptor(handle_);
#ifdef __APPLE__
    auto result=renameatx_np(descriptor(source_directory()),source.c_str(),dir,destination.c_str(),RENAME_EXCL);
#else
    const auto source_handle="/proc/self/fd/"+std::to_string(descriptor(owner));
    auto result=linkat(AT_FDCWD,source_handle.c_str(),dir,destination.c_str(),AT_SYMLINK_FOLLOW);
#endif
    if (result==0) {
#ifndef __APPLE__
        if (!remove_if_owned(source,owner))
            throw std::runtime_error("The verified output was published, but its temporary entry could not be removed.");
#endif
        struct stat named{};
        const bool verified=fstatat(dir,destination.c_str(),&named,AT_SYMLINK_NOFOLLOW)==0 && status(named).same_file(identity);
        if (!verified) throw std::runtime_error("The destination name changed during publication. Check the output before use.");
        return true;
    }
    if (errno==ENOTSUP || errno==ENOSYS || errno==EINVAL) {
#ifdef __APPLE__
        throw std::system_error(errno,std::generic_category(),
            "This destination cannot publish a new file without risking overwrite. Choose an APFS destination");
#else
        throw std::system_error(errno,std::generic_category(),
            "This destination cannot publish a new file without risking overwrite. Choose an ext4 destination");
#endif
    }
    system_ok(errno==EEXIST,operation);
    return false;
}

void Directory::flush() const {
    system_ok(fsync(descriptor(handle_))==0,"flush destination directory after publication");
}

}
