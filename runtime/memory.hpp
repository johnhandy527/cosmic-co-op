#pragma once

// Flat host-side model of the Wii's physical RAM as seen through the
// PowerPC's default BAT mappings:
//   MEM1  24 MiB  0x80000000-0x817FFFFF (cached)   0xC0000000-0xC17FFFFF (uncached)
//   MEM2 128 MiB  0x90000000-0x97FFFFFF (cached)   0xD0000000-0xD7FFFFFF (uncached)
// (MEM2 is 64 MiB on a retail Wii and 128 MiB on a development kit; the PC gives the game the
// kit's size. Hollywood's address registers reach it: texture bases are 24 bits of a 32-byte
// unit, up to physical 0x1FFFFFFF, vertex arrays 30 bits.)
// All multi-byte accessors are big-endian, like the guest.

#include <bit>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>

#if defined(_MSC_VER)
#include <stdlib.h>
#endif

namespace g2c {

using u8 = std::uint8_t;
using u16 = std::uint16_t;
using u32 = std::uint32_t;
using u64 = std::uint64_t;
using s8 = std::int8_t;
using s16 = std::int16_t;
using s32 = std::int32_t;
using s64 = std::int64_t;
using f32 = float;
using f64 = double;

inline u16 bswap16(u16 v) {
#if defined(_MSC_VER)
    return _byteswap_ushort(v);
#else
    return __builtin_bswap16(v);
#endif
}

inline u32 bswap32(u32 v) {
#if defined(_MSC_VER)
    return _byteswap_ulong(v);
#else
    return __builtin_bswap32(v);
#endif
}

inline u64 bswap64(u64 v) {
#if defined(_MSC_VER)
    return _byteswap_uint64(v);
#else
    return __builtin_bswap64(v);
#endif
}

// The JIT's gather-pipe path: a store to 0xCC008000 appends its bytes (big-endian) at `cur` while
// they fit before `end` (null while the path is off), and counts itself in `writes`. Mmio moves the
// bytes into its GX FIFO, and the PI write pointer on, before anything else can see them.
struct GatherPipeFast {
    u8* cur = nullptr;
    u8* end = nullptr;
    u64 writes = 0;
};

// Hardware register window 0xCC000000-0xCDFFFFFF (Flipper/Hollywood MMIO, write-gather pipe).
class MmioHandler {
public:
    virtual ~MmioHandler() = default;
    virtual u32 mmioRead(u32 addr, u32 size) = 0;
    virtual void mmioWrite(u32 addr, u32 value, u32 size) = 0;
};

struct GuestFault {
    u32 addr;
};

// Optional observer for writes which reach guest RAM. The interpreter uses it to invalidate cached
// instruction blocks without treating every data write as a code-cache flush.
class WriteObserver {
public:
    virtual ~WriteObserver() = default;
    virtual void onGuestWrite(u32 addr, u32 len) = 0;
};

class WiiMemory {
public:
    static constexpr u32 MEM1_SIZE = 24u * 1024 * 1024;
    static constexpr u32 MEM2_SIZE = 128u * 1024 * 1024;

    static constexpr u32 LOCKED_CACHE_SIZE = 16u * 1024;

    // Each buffer has 8 spare bytes: an access is checked at its first byte only, so one that starts
    // in the last bytes of a region must not run past the allocation.
    WiiMemory() : mMem1(new u8[MEM1_SIZE + 8]()), mMem2(new u8[MEM2_SIZE + 8]()), mLc(new u8[LOCKED_CACHE_SIZE + 8]()) {
        // The region table region() reads, by the address's top nibble: 8/C -> MEM1, 9/D -> MEM2,
        // E -> locked cache, 0/1 -> physical MEM1/MEM2 (real-mode accesses). Everything else is unmapped.
        for (u32 n : {0x0u, 0x8u, 0xCu}) mRegBase[n] = mMem1.get(), mRegSize[n] = MEM1_SIZE;
        for (u32 n : {0x1u, 0x9u, 0xDu}) mRegBase[n] = mMem2.get(), mRegSize[n] = MEM2_SIZE;
        mRegBase[0xE] = mLc.get(), mRegSize[0xE] = LOCKED_CACHE_SIZE;
    }

    // The region table by the address's top nibble (host base, size; size 0 = unmapped), for the
    // JIT's inline RAM path: an address a is RAM exactly when (a & 0x0FFFFFFF) < regionSizes()[a >> 28].
    u8* const* regionBases() const { return mRegBase; }
    const u32* regionSizes() const { return mRegSize; }

    // Hardware registers (0xCC/0xCD) and the CPU's direct EFB window (0xC8: GXPeek*/GXPoke*).
    static bool isMmio(u32 a) { return (a & 0xFE000000u) == 0xCC000000u || (a & 0xFF000000u) == 0xC8000000u; }
    void setMmio(MmioHandler* h) { mMmio = h; }

    WriteObserver* setWriteObserver(WriteObserver* observer) {
        WriteObserver* previous = mWriteObserver;
        mWriteObserver = observer;
        return previous;
    }
    WriteObserver* writeObserver() const { return mWriteObserver; }

    WiiMemory(const WiiMemory&) = delete;
    WiiMemory& operator=(const WiiMemory&) = delete;

    // Returns true if [addr, addr+len) lies inside one mapped region.
    bool isMapped(u32 addr, u32 len = 1) const {
        u32 off;
        u32 size;
        return region(addr, off, size) != nullptr && off + len <= size && off + len >= off;
    }

    // Host pointer for a guest address; faults on unmapped addresses.
    u8* translate(u32 addr) {
        u32 off;
        u32 size;
        u8* base = region(addr, off, size);
        if (base == nullptr) {
            fault(addr);
        }
        return base + off;
    }

    const u8* translate(u32 addr) const { return const_cast<WiiMemory*>(this)->translate(addr); }

    // Host pointer for a guest address and the bytes mapped after it; nullptr if unmapped.
    const u8* hostRange(u32 addr, u32& avail) const {
        u32 off, size;
        u8* base = const_cast<WiiMemory*>(this)->region(addr, off, size);
        if (!base || isMmio(addr)) return nullptr;
        avail = size - off;
        return base + off;
    }

    // Host pointer for the guest instruction word at addr, or nullptr unless all four bytes are
    // mapped (isMapped(addr, 4); never MMIO): the interpreter's instruction fetch.
    const u8* codePtr(u32 addr) const {
        const u32 n = addr >> 28, off = addr & 0x0FFFFFFFu;
        return off + 4 <= mRegSize[n] ? mRegBase[n] + off : nullptr;
    }

    // RAM is looked up first: the MMIO windows (0xC8/0xCC/0xCD) lie past the end of every region,
    // so an address is RAM or MMIO, never both, and RAM (nearly every access) takes one table lookup.
    u8 read8(u32 a) const {
        if (const u8* p = ram(a)) return *p;
        return isMmio(a) ? static_cast<u8>(mmioRead(a, 1)) : *translate(a);
    }
    u16 read16(u32 a) const {
        if (const u8* p = ram(a)) return bswap16(loadAt<u16>(p));
        return isMmio(a) ? static_cast<u16>(mmioRead(a, 2)) : bswap16(load<u16>(a));
    }
    u32 read32(u32 a) const {
        if (const u8* p = ram(a)) return bswap32(loadAt<u32>(p));
        return isMmio(a) ? mmioRead(a, 4) : bswap32(load<u32>(a));
    }
    u64 read64(u32 a) const {
        if (const u8* p = ram(a)) return bswap64(loadAt<u64>(p));
        return isMmio(a) ? (static_cast<u64>(mmioRead(a, 4)) << 32) | mmioRead(a + 4, 4) : bswap64(load<u64>(a));
    }
    f32 read_f32(u32 a) const { return std::bit_cast<f32>(read32(a)); }
    f64 read_f64(u32 a) const { return std::bit_cast<f64>(read64(a)); }

    void write8(u32 a, u8 v) {
        if (u8* p = ram(a)) {
            *p = v;
            noteWrite(a, 1);
            return;
        }
        if (isMmio(a)) {
            return mmioWrite(a, v, 1);
        }
        *translate(a) = v;
        noteWrite(a, 1);
    }
    void write16(u32 a, u16 v) {
        if (u8* p = ram(a)) {
            const u16 be = bswap16(v);
            std::memcpy(p, &be, sizeof be);
            noteWrite(a, 2);
            return;
        }
        if (isMmio(a)) {
            return mmioWrite(a, v, 2);
        }
        store<u16>(a, bswap16(v));
    }
    void write32(u32 a, u32 v) {
        if (u8* p = ram(a)) {
            const u32 be = bswap32(v);
            std::memcpy(p, &be, sizeof be);
            noteWrite(a, 4);
            return;
        }
        if (isMmio(a)) {
            return mmioWrite(a, v, 4);
        }
        store<u32>(a, bswap32(v));
    }
    void write64(u32 a, u64 v) {
        if (u8* p = ram(a)) {
            const u64 be = bswap64(v);
            std::memcpy(p, &be, sizeof be);
            noteWrite(a, 8);
            return;
        }
        if (isMmio(a)) {
            mmioWrite(a, static_cast<u32>(v >> 32), 4);
            return mmioWrite(a + 4, static_cast<u32>(v), 4);
        }
        store<u64>(a, bswap64(v));
    }
    void write_f32(u32 a, f32 v) { write32(a, std::bit_cast<u32>(v)); }
    void write_f64(u32 a, f64 v) { write64(a, std::bit_cast<u64>(v)); }

    void copy_in(u32 dst, const void* src, u32 len) {
        if (len == 0) {
            return;
        }
        check(dst, len);
        std::memcpy(translate(dst), src, len);
        noteWrite(dst, len);
    }

    void copy_out(void* dst, u32 src, u32 len) const {
        if (len == 0) {
            return;
        }
        check(src, len);
        std::memcpy(dst, translate(src), len);
    }

    void fill(u32 dst, u8 value, u32 len) {
        if (len == 0) {
            return;
        }
        check(dst, len);
        std::memset(translate(dst), value, len);
        noteWrite(dst, len);
    }

    // Unmapped guest access (a DSI on hardware): thrown so the CPU core can stop cleanly.
    [[noreturn]] static void fault(u32 addr) { throw GuestFault{addr}; }

private:
    u32 mmioRead(u32 a, u32 size) const {
        if (mMmio == nullptr) {
            fault(a);
        }
        return mMmio->mmioRead(a, size);
    }
    void mmioWrite(u32 a, u32 v, u32 size) {
        if (mMmio == nullptr) {
            fault(a);
        }
        mMmio->mmioWrite(a, v, size);
    }

    // Region lookup by the top nibble (the table set up in the constructor): 0/8/C -> MEM1,
    // 1/9/D -> MEM2, E -> locked cache; the offset is the low 28 bits.
    u8* region(u32 addr, u32& off, u32& size) const {
        const u32 n = addr >> 28;
        off = addr & 0x0FFFFFFFu;
        size = mRegSize[n];
        return off < size ? mRegBase[n] : nullptr;
    }
    // The host byte for a RAM address (MEM1, MEM2, locked cache), or nullptr (MMIO or unmapped).
    u8* ram(u32 addr) const {
        const u32 n = addr >> 28, off = addr & 0x0FFFFFFFu;
        return off < mRegSize[n] ? mRegBase[n] + off : nullptr;
    }
    template <typename T>
    static T loadAt(const u8* p) {
        T v;
        std::memcpy(&v, p, sizeof(T));
        return v;
    }

    void noteWrite(u32 addr, u32 len) {
        if (mWriteObserver) mWriteObserver->onGuestWrite(addr, len);
    }

    void check(u32 addr, u32 len) const {
        if (!isMapped(addr, len)) {
            fault(addr);
        }
    }

    template <typename T>
    T load(u32 a) const {
        T v;
        std::memcpy(&v, translate(a), sizeof(T));
        return v;
    }

    template <typename T>
    void store(u32 a, T v) {
        std::memcpy(translate(a), &v, sizeof(T));
        noteWrite(a, sizeof(T));
    }

    std::unique_ptr<u8[]> mMem1;
    std::unique_ptr<u8[]> mMem2;
    std::unique_ptr<u8[]> mLc;
    MmioHandler* mMmio = nullptr;
    WriteObserver* mWriteObserver = nullptr;
    u8* mRegBase[16] = {};
    u32 mRegSize[16] = {};
};

}  // namespace g2c
