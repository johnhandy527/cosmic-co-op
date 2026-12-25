// Interpreter-only implementation of the x86-64 JIT interface.
// This keeps host/runtime diagnostics source-compatible while ensuring ARM64 builds never
// include or instantiate executable x86 code. A future native ARM64 JIT can replace this file.
#include "jit.hpp"
#include "interpreter.hpp"

namespace g2c {

// The stub never allocates an emitter, but Jit's unique_ptr member needs a complete type here.
struct JitEmitter {};

u64 gJitFallbackHist[65536] = {};

u32 jitOpKey(u32 word) {
    return ((word >> 26) << 10) | ((word >> 1) & 0x3FF);
}

std::string jitOpName(u32) { return "interpreter"; }

Jit::Jit(CpuContext& cpu, Interpreter& interpreter) : c(cpu), mInterp(interpreter) {}
Jit::~Jit() = default;

Jit::Block* Jit::lookup(u32) { return nullptr; }
void Jit::invalidateAll() {}
void Jit::invalidateRange(u32, u32) {}
Jit::Block* Jit::compileWords(u32, const u32*, u32) { return nullptr; }
u32 Jit::guestAt(const void*) const { return 0; }

// Preserve the existing diagnostic entry point on interpreter-only targets. This is a real
// interpreter sanity check (two dependent addi instructions), not a skipped-success JIT test.
int runJitSelfTest(u32) {
    WiiMemory mem;
    CpuContext cpu(mem);
    Interpreter interpreter(cpu);
    constexpr u32 pc = 0x80004000;
    mem.write32(pc, (14u << 26) | (3u << 21) | 42u);                    // addi r3, r0, 42
    mem.write32(pc + 4, (14u << 26) | (4u << 21) | (3u << 16) | 1u); // addi r4, r3, 1
    cpu.pc = pc;
    const Interpreter::Stop stop = interpreter.run(2);
    return stop == Interpreter::Stop::Budget && cpu.gpr[3] == 42 && cpu.gpr[4] == 43 ? 0 : 1;
}

}  // namespace g2c
