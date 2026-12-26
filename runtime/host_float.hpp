#pragma once

#if defined(__x86_64__) || defined(_M_X64)
#include <xmmintrin.h>
#define G2C_HOST_X64 1
#else
#define G2C_HOST_X64 0
#endif

#include <cstdint>

namespace g2c {

inline std::uint64_t hostFloatControl() {
#if G2C_HOST_X64
    return _mm_getcsr();
#elif defined(__aarch64__) && !defined(_MSC_VER)
    std::uint64_t fpcr;
    __asm__ volatile("mrs %0, fpcr" : "=r"(fpcr));
    return fpcr;
#else
    return 0;
#endif
}

inline void setHostFloatControl(std::uint64_t control) {
#if G2C_HOST_X64
    _mm_setcsr(static_cast<unsigned>(control));
#elif defined(__aarch64__) && !defined(_MSC_VER)
    __asm__ volatile("msr fpcr, %0" : : "r"(control));
#else
    (void)control;
#endif
}

inline void setHostFlushToZero(bool on) {
    constexpr std::uint64_t mask = G2C_HOST_X64 ? 0x8040u : (1u << 24);  // MXCSR FTZ/DAZ or ARM FPCR.FZ
    const auto control = hostFloatControl();
    setHostFloatControl(on ? control | mask : control & ~mask);
}

}  // namespace g2c
