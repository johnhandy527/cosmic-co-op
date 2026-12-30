// Interpreter-only implementation of the JIT interface (no JIT backend for this target, or
// G2C_ENABLE_PPC_JIT=OFF). The fallback histogram and its names live in jit_common.cpp.
#include "jit.hpp"
#include "interpreter.hpp"

namespace g2c {

// The stub never allocates an emitter, but Jit's unique_ptr member needs a complete type here.
struct JitEmitter {};

Jit::Jit(CpuContext& cpu, Interpreter& interpreter) : c(cpu), mInterp(interpreter) {}
Jit::~Jit() = default;

bool Jit::usable() const { return false; }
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
