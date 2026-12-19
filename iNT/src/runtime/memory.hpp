#pragma once
#include "types.hpp"
#include <stdexcept>

namespace iuwp {
class Memory {
public:
    virtual void map(uint64_t base, uint64_t length, unsigned prot, Bytes data) = 0;
    virtual void unmap(uint64_t base, uint64_t length) = 0;
    virtual void protect(uint64_t base, uint64_t length, unsigned prot) = 0;
    virtual void read(uint64_t base, void* data, size_t length) = 0;
    virtual void write(uint64_t base, const void* data, size_t length) = 0;
    virtual bool onStack(uint64_t, uint64_t) const { return false; }
    virtual bool hasThreadPointer() const { return false; }
    virtual bool canMapGuestCode() const { return false; }
    virtual bool canPageIn() const { return false; }
    virtual bool supportsSharedFiles() const { return false; }
    virtual void mapShared(uint64_t, uint64_t, unsigned, void*) {
        throw std::runtime_error("shared file mapping unavailable");
    }
    virtual bool supportsPthreads() const { return false; }
    virtual bool supportsChildWait() const { return false; }
    virtual void threadPointer(uint64_t) { throw std::runtime_error("guest TLS unavailable"); }
    virtual ~Memory() = default;
};
}
