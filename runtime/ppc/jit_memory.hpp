#pragma once

// Executable memory for the arm64 JIT, and whether the platform gives any (runtime/ppc/jit_memory.cpp).
//
//   Linux (and other POSIX)  one read/write/execute mapping
//   macOS                    MAP_JIT, with pthread_jit_write_protect_np around writes
//   iOS                      only while the process is (or was) debugged (CS_DEBUGGED): an RX mapping
//                            and an RW alias of it (vm_remap). On devices with TXM (iOS 26 on A15 / M2
//                            and later) the attached debugger must also prepare the RX pages before
//                            they run: StikDebug's universal.js protocol (brk #0xf00d, x16 = 1), then
//                            x16 = 0 lets the debugger detach.
//
// Nothing here ever executes code from memory the platform has not made executable: when any step
// fails, acquire() says why and the caller runs the interpreter instead.

#include <cstddef>
#include <cstdint>
#include <string>

namespace g2c {

struct JitCode {
    std::uint8_t* rx = nullptr;  // where code runs
    std::uint8_t* rw = nullptr;  // where it is written (== rx with a single mapping)
    std::size_t size = 0;
    bool pooled = false;  // the process-wide iOS region: handed back, never unmapped
};

// Executable memory of `bytes` (rounded to pages) or false with `why` set. `how` says which method
// gave it, for the log and the perf line.
bool jitAcquireCode(std::size_t bytes, JitCode& out, std::string& how, std::string& why);
void jitReleaseCode(JitCode& code);

// Around writing code: makes it writable for this thread (macOS MAP_JIT), then executable again and
// the instruction cache coherent for [rx, rx + n).
void jitBeginWrite(const JitCode& code);
void jitEndWrite(const JitCode& code, const void* rx, std::size_t n);

// What the last acquisition did, one line ("arm64 JIT (dual-mapped, debugger)", "interpreter: ...").
std::string jitAcquireStatus();

}  // namespace g2c
