// Interpreter-only implementation of the x86-64 JIT interface.
// This keeps host/runtime diagnostics source-compatible while ensuring ARM64 builds never
// include or instantiate executable x86 code. A future native ARM64 JIT can replace this file.
#include "jit.hpp"

namespace g2c {

// The stub never allocates an emitter, but Jit's unique_ptr member needs a complete type here.
struct JitEmitter {};

u64 gJitFallbackHist[65536] = {};

u32 jitOpKey(u32 word) {
    return ((word >> 26) << 10) | ((word >> 1) & 0x3FF);
}

std::string jitOpName(u32) { return "interpreter"; }

Jit::Jit(CpuContext&, Interpreter&) {}
Jit::~Jit() = default;

Jit::Block* Jit::lookup(u32) { return nullptr; }
void Jit::invalidateAll() {}
void Jit::invalidateRange(u32, u32) {}
Jit::Block* Jit::compileWords(u32, const u32*, u32) { return nullptr; }
u32 Jit::guestAt(const void*) const { return 0; }

}  // namespace g2c
