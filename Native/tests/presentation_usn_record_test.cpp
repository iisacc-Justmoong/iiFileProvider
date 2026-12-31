#include "../../src/Presentation/UsnRecord.h"
#include <array>
#include <cstdint>
#include <span>
#include <stdexcept>

using iiFileProvider::native::detail::readFileUsn;

namespace {
// The synthetic buffers follow the published Windows wire layout and grant
// the parser only the indicated span. No operating-system resource is used.
void put(std::span<unsigned char> bytes, std::size_t offset, std::uint64_t value, unsigned size) {
    for(unsigned i=0;i<size;++i)bytes[offset+i]=static_cast<unsigned char>(value>>(8*i));
}
void require(bool value, const char* message) {if(!value)throw std::runtime_error(message);}
}

int main() {
    for(const auto version:{2u,3u}) {
        const std::size_t length=version==2 ? 60 : 76;
        const std::size_t offset=version==2 ? 24 : 40;
        // Start at an unaligned address to make the parser independent of
        // alignment and of SDK-specific C struct definitions.
        std::array<unsigned char,81> storage{};
        std::span<unsigned char> bytes(storage.data()+1,length);
        put(bytes,0,length,4);put(bytes,4,version,2);put(bytes,offset,0x0102030405060708ULL,8);
        require(readFileUsn(bytes)==0x0102030405060708LL,"valid USN was not decoded");
        require(!readFileUsn(bytes.first(7)),"truncated header accepted");
        put(bytes,0,length-1,4);
        require(!readFileUsn(bytes),"short record length accepted");
        put(bytes,0,length+1,4);
        require(!readFileUsn(bytes),"record beyond returned bytes accepted");
        put(bytes,0,length,4);put(bytes,4,4,2);
        require(!readFileUsn(bytes),"unsupported version accepted");
        put(bytes,4,version,2);put(bytes,offset,0,8);
        require(!readFileUsn(bytes),"zero sequence accepted");
        put(bytes,offset,0x8000000000000000ULL,8);
        require(!readFileUsn(bytes),"negative sequence accepted");
    }
}
