#include "PathInfo.h"
#include <algorithm>
#include <chrono>
#include <utility>
#include <memory>
#include <cstdlib>
#include <utf8proc.h>
#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include "CanonicalPath.h"
#else
#include <sys/stat.h>
#endif

namespace iiFileProvider::fsio {
namespace fs=std::filesystem;
namespace {
/// The returned buffer belongs to this conversion even when the input was
/// normal already. Do not pass null-terminated text across the path boundary.
std::string transformName(std::string_view name,int flags) {
    if (name.empty()) return {};
    utf8proc_uint8_t* data=nullptr;
    const auto n=utf8proc_map(reinterpret_cast<const utf8proc_uint8_t*>(name.data()),
        static_cast<utf8proc_ssize_t>(name.size()),&data,static_cast<utf8proc_option_t>(UTF8PROC_STABLE|flags));
    const std::unique_ptr<utf8proc_uint8_t,decltype(&std::free)> owned(data,std::free);
    if(n<0)throw native::FileError("Cannot normalize UTF-8 text",native::FileCode::InvalidPath);
    return n==0 ? std::string{} : std::string(reinterpret_cast<const char*>(data),static_cast<std::size_t>(n));
}
}
std::string normalizeName(std::string_view name,bool caseFold,bool decomposed) {
    return transformName(name,(decomposed?UTF8PROC_DECOMPOSE:UTF8PROC_COMPOSE)|(caseFold?UTF8PROC_CASEFOLD:0));
}
std::vector<std::string> searchTerms(std::string_view text) {
    const auto folded=transformName(text,UTF8PROC_DECOMPOSE|UTF8PROC_CASEFOLD|UTF8PROC_STRIPMARK);
    std::vector<std::string> words;
    std::size_t start=0;
    for(std::size_t offset=0;offset<folded.size();) {
        utf8proc_int32_t code=0;
        const auto n=utf8proc_iterate(reinterpret_cast<const utf8proc_uint8_t*>(folded.data()+offset),
                static_cast<utf8proc_ssize_t>(folded.size()-offset),&code);
        if(n<=0)throw native::FileError("Invalid normalized UTF-8",native::FileCode::InvalidPath);
        const auto category=utf8proc_category(code);
        if (!((category>=UTF8PROC_CATEGORY_LU && category<=UTF8PROC_CATEGORY_LO) ||
              (category>=UTF8PROC_CATEGORY_ND && category<=UTF8PROC_CATEGORY_NO))) {
            if(offset>start)words.push_back(folded.substr(start,offset-start));
            start=offset+n;
        }
        offset+=n;
    }
    if(start<folded.size())words.push_back(folded.substr(start));
    return words;
}
std::optional<std::int64_t> PathInfo::changeStamp() const {
#ifdef _WIN32
    const auto handle=CreateFileW(value_.c_str(),FILE_READ_ATTRIBUTES,
        FILE_SHARE_READ|FILE_SHARE_WRITE|FILE_SHARE_DELETE,nullptr,OPEN_EXISTING,
        FILE_FLAG_BACKUP_SEMANTICS|FILE_FLAG_OPEN_REPARSE_POINT,nullptr);
    if(handle==INVALID_HANDLE_VALUE) return {};
    FILE_BASIC_INFO info{};
    const auto status=GetFileInformationByHandleEx(handle,FileBasicInfo,&info,sizeof(info));
    CloseHandle(handle);
    if(!status || (info.FileAttributes&FILE_ATTRIBUTE_REPARSE_POINT)) return {};
    return info.ChangeTime.QuadPart;
#else
    struct stat status{};
    if(::lstat(value_.c_str(),&status)!=0 || S_ISLNK(status.st_mode))return {};
#if defined(__APPLE__)
    const auto stamp=status.st_ctimespec;
#elif defined(__EMSCRIPTEN__)
    return static_cast<std::int64_t>(status.st_ctime);
#else
    const auto stamp=status.st_ctim;
#endif
#if !defined(__EMSCRIPTEN__)
    return static_cast<std::int64_t>(stamp.tv_sec)*1000000000LL+stamp.tv_nsec;
#endif
#endif
}
std::optional<std::int64_t> PathInfo::modifiedMillis() const {
    if (linked()) return {};
    std::error_code error;
    const auto stamp=fs::last_write_time(value_,error);
    if(error) return {};
    using namespace std::chrono;
#if defined(_MSC_VER)
    // MSVC's file_clock exposes to_utc, not to_sys. Let chrono select the conversion.
    const auto time = clock_cast<system_clock>(stamp);
#else
    const auto time = fs::file_time_type::clock::to_sys(stamp);
#endif
    return duration_cast<milliseconds>(time.time_since_epoch()).count();
}
std::string PathInfo::suffix() const {
    const auto ext=text(value_.extension());
    return ext.empty() ? ext : ext.substr(1);
}
std::string PathInfo::canonical() const {
    if(value_.empty()) return {};
    std::error_code error;
    const auto resolved=fs::canonical(value_,error);
    return error ? std::string{} : text(resolved);
}
std::string PathInfo::absolute() const {
    if(value_.empty()) return {};
    std::error_code error;
    const auto result=fs::absolute(value_,error);
    return error ? std::string{} : text(result.lexically_normal());
}
std::string PathInfo::parent() const { return text(path(absolute()).parent_path()); }
bool PathInfo::root() const {
    const auto result=path(absolute());
    return !result.empty() && result==result.root_path();
}
bool PathInfo::exists() const { std::error_code ec; return fs::exists(value_,ec); }
bool PathInfo::regular() const { std::error_code ec; return fs::is_regular_file(value_,ec); }
bool PathInfo::directory() const { std::error_code ec; return fs::is_directory(value_,ec); }
std::int64_t PathInfo::bytes() const {
    std::error_code ec;
    const auto length=fs::file_size(value_,ec);
    return !ec && std::in_range<std::int64_t>(length) ? static_cast<std::int64_t>(length) : -1;
}
fs::perms PathInfo::permissions() const {
    std::error_code ec;
    const auto status=fs::symlink_status(value_,ec);
    return ec ? fs::perms::none : status.permissions();
}
std::string PathInfo::join(std::string_view part) const { return text(value_/path(part)); }
std::string PathInfo::relative(std::string_view child) const {
    const auto entry=path(child);
    if(!entry.is_absolute()) return text(entry);
    auto relative=entry.lexically_relative(path(absolute()));
    return text(relative.empty()?entry:relative);
}
std::vector<PathInfo> PathInfo::children(const Listing& filter) const {
    std::vector<PathInfo> out;
    std::error_code error;
    auto it=fs::directory_iterator(value_, error);
    if(error == std::errc::no_such_file_or_directory) return out;
    if(error) throw fs::filesystem_error("Cannot enumerate directory",value_,error);
    for (const auto& entry:it) {
        const auto name=text(entry.path().filename());
        if((!filter.hidden && name.starts_with('.')) || !name.starts_with(filter.prefix) || !name.ends_with(filter.suffix)) continue;
        PathInfo item(text(entry.path()));
        if(filter.rejectLinks && item.linked()) continue;
        if(filter.kind==Listing::Kind::files && !item.regular()) continue;
        if(filter.kind==Listing::Kind::directories && !item.directory()) continue;
        out.push_back(std::move(item));
    }
    std::ranges::sort(out,{},&PathInfo::name);
    return out;
}
std::vector<std::string> PathInfo::names(const Listing& filter) const {
    std::vector<std::string> out;
    for(const auto& entry:children(filter)) out.push_back(entry.name());
    return out;
}
bool ensureDirectory(std::string_view name) {
    try { const auto p=path(name); native::File::createDirectories(p); return ordinary(p,true); }
    catch(const std::exception&) {return false;}
}
bool setMode(std::string_view name, fs::perms mode) {
    const auto p=path(name);
    if(!ordinary(p) && !ordinary(p,true)) return false;
    std::error_code error;
    fs::permissions(p, mode, fs::perm_options::replace | fs::perm_options::nofollow, error);
    return !error;
}
bool removeFile(std::string_view name) {
    const auto p=path(name);
    std::error_code error;
    const auto status=fs::symlink_status(p,error);
    if(error || (!fs::is_regular_file(status) && !fs::is_symlink(status)))return false;
    return fs::remove(p,error) && !error;
}
} // namespace iiFileProvider::fsio
