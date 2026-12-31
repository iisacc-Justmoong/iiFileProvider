#include "FileOperations.h"
#include "PathInfo.h"
#include "iiFileProviderNativeDevice.h"
#include "CanonicalPath.h"
#include <algorithm>
#include <array>
#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace iiFileProvider::fsio {
namespace fs=std::filesystem;
namespace {
/// A reparse point can redirect even when reported as a directory.
bool redirect(const fs::path& value,const fs::file_status& status) {
#ifdef _WIN32
    auto flags=GetFileAttributesW(native::detail::extendedForIo(value).c_str());
    if(flags==INVALID_FILE_ATTRIBUTES || (flags&FILE_ATTRIBUTE_REPARSE_POINT)) return true;
#else
    (void)value;
#endif
    return fs::is_symlink(status);
}
}
bool PathInfo::linked() const {
    std::error_code error;
    const auto status=fs::symlink_status(value_,error);
    return !error && fs::exists(status) && redirect(value_,status);
}
bool ordinary(const fs::path& value,bool directory) {
    std::error_code error;
    const auto status=fs::symlink_status(value,error);
    return !error && !redirect(value,status) && (directory?fs::is_directory(status):fs::is_regular_file(status));
}
bool confined(const fs::path& root,const fs::path& child) {
    if(root.empty() || child.empty() || !ordinary(root,true)) return false;
    const auto relative=child.lexically_relative(root);
    if(relative.empty() || relative.has_root_path()) return false;
    auto current=root;
    bool missing=false;
    for(const auto& part:relative) {
        if(part==".." || part.has_root_path()) return false;
        if(part=="." || part.empty()) continue;
        if(missing) continue;
        current/=part;
        std::error_code error;
        const auto status=fs::symlink_status(current,error);
        if(status.type()==fs::file_type::not_found && (!error || error==std::errc::no_such_file_or_directory)) {
            missing=true;
            continue;
        }
        if(error || redirect(current,status)) return false;
        if(!fs::is_directory(status) && (!fs::is_regular_file(status) || current!=child)) return false;
    }
    return true;
}
bool copyFile(const fs::path& from,const fs::path& to,bool replace,std::uint64_t limit,std::stop_token stop) {
    try {
        if(stop.stop_requested() || !ordinary(from,false)) return false;
        native::Device in(false);
        in.open(from,{.read=true,.existing=true,.noFollow=true});
        const auto length=in.size();
        if(length<0 || std::uint64_t(length)>limit) return false;
        native::AtomicSave out;
        out.open(to);
        std::array<char,65536> buffer{};
        for(auto remaining=length;remaining>0;) {
            if(stop.stop_requested()) return false;
            const auto n=in.read(buffer.data(),std::min<std::int64_t>(remaining,buffer.size()));
            if(n<=0 || out.device().write(buffer.data(),n)!=n) return false;
            remaining-=n;
        }
        if(stop.stop_requested() || in.read(buffer.data(),1)!=0) return false;
        return out.commit(replace).succeeded;
    } catch(const native::FileError&) { return false; }
      catch(const fs::filesystem_error&) { return false; }
}
} // namespace iiFileProvider::fsio
