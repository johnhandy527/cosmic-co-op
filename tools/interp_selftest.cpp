// Disc-free self-test and micro-benchmark for the PowerPC interpreter (runtime/ppc/interpreter.cpp).
//
//   g2c_interp_selftest                 known-answer programs + random-instruction digest
//   g2c_interp_selftest --bench [M]     also time three synthetic workloads (M million instructions each, default 100)
//   g2c_interp_selftest --cases N       number of random cases (default 200000)
//   g2c_interp_selftest --trace FILE    write each random case's running digest to FILE
//   g2c_interp_selftest --jit N         also run the x86-64 JIT's differential self-test (N cases; skipped without the JIT)
//   g2c_interp_selftest --with-jit      run the known-answer programs through the JIT dispatcher too
//   g2c_interp_selftest --jit-blocks N  differential test of whole blocks: N random blocks (2-16 words with
//                                       branches inside the block, loads, stores, FP) run through the JIT
//                                       dispatcher and through the interpreter from identical states
//                                       (x86-64 and arm64 JIT builds; skipped without a JIT)
//
// The known-answer programs (loops, calls, loads and stores, paired singles, the decrementer
// interrupt, hooks, rewritten code, unmapped fetches, unimplemented words) must give the values
// written here. The random part runs single instructions and short straight-line blocks from
// random states and folds every resulting register, the stop reason and a scratch memory window
// into one 64-bit digest: build this tool from two revisions of the interpreter and the digests
// must be identical (same host, same compiler flags). Exit code 0 = all known answers right.
//
// Builds from the SDL-free guest CPU target only (CMake: G2C_BUILD_GUEST_CPU_ONLY=ON).

#include "ppc/interpreter.hpp"
#include "ppc/icube_interpreter.hpp"
#include "ppc/jit.hpp"

#include <bit>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <random>
#include <string>
#include <vector>

using namespace g2c;

namespace g2c {
int runJitSelfTest(u32 iterations);  // runtime/ppc/jit_test.cpp (jit_stub.cpp: a two-instruction check)
}

namespace {

// ---- encoders
u32 D(u32 op, u32 d, u32 a, u32 imm) { return (op << 26) | (d << 21) | (a << 16) | (imm & 0xFFFF); }
u32 X(u32 d, u32 a, u32 b, u32 xo, u32 rc = 0) { return (31u << 26) | (d << 21) | (a << 16) | (b << 11) | (xo << 1) | rc; }
u32 addi(u32 d, u32 a, s32 v) { return D(14, d, a, static_cast<u32>(v)); }
u32 addis(u32 d, u32 a, u32 v) { return D(15, d, a, v); }
u32 ori(u32 a, u32 s, u32 v) { return D(24, s, a, v); }
u32 lwz(u32 d, s32 off, u32 a) { return D(32, d, a, static_cast<u32>(off)); }
u32 lwzu(u32 d, s32 off, u32 a) { return D(33, d, a, static_cast<u32>(off)); }
u32 stw(u32 s, s32 off, u32 a) { return D(36, s, a, static_cast<u32>(off)); }
u32 stwu(u32 s, s32 off, u32 a) { return D(37, s, a, static_cast<u32>(off)); }
u32 lbz(u32 d, s32 off, u32 a) { return D(34, d, a, static_cast<u32>(off)); }
u32 sth(u32 s, s32 off, u32 a) { return D(44, s, a, static_cast<u32>(off)); }
u32 lfs(u32 d, s32 off, u32 a) { return D(48, d, a, static_cast<u32>(off)); }
u32 stfs(u32 s, s32 off, u32 a) { return D(52, s, a, static_cast<u32>(off)); }
u32 cmpwi(u32 bf, u32 a, s32 v) { return D(11, bf << 2, a, static_cast<u32>(v)); }
u32 cmpw(u32 bf, u32 a, u32 b) { return X(bf << 2, a, b, 0); }
u32 add(u32 d, u32 a, u32 b) { return X(d, a, b, 266); }
u32 subf(u32 d, u32 a, u32 b) { return X(d, a, b, 40); }
u32 mullw(u32 d, u32 a, u32 b) { return X(d, a, b, 235); }
u32 xor_(u32 a, u32 s, u32 b) { return X(s, a, b, 316); }
u32 rlwinm(u32 a, u32 s, u32 sh, u32 mb, u32 me) { return (21u << 26) | (s << 21) | (a << 16) | (sh << 11) | (mb << 6) | (me << 1); }
u32 spr(u32 s, u32 n, u32 xo) { return (31u << 26) | (s << 21) | ((n & 31) << 16) | ((n >> 5) << 11) | (xo << 1); }
u32 mtspr(u32 n, u32 s) { return spr(s, n, 467); }
u32 mfspr(u32 d, u32 n) { return spr(d, n, 339); }
u32 mtmsr(u32 s) { return X(s, 0, 0, 146); }
u32 b(s32 rel) { return (18u << 26) | (static_cast<u32>(rel) & 0x03FFFFFC); }
u32 bl(s32 rel) { return b(rel) | 1; }
u32 bc(u32 bo, u32 bi, s32 rel) { return (16u << 26) | (bo << 21) | (bi << 16) | (static_cast<u32>(rel) & 0xFFFC); }
u32 bdnz(s32 rel) { return bc(16, 0, rel); }
u32 blr() { return (19u << 26) | (20u << 21) | (16u << 1); }
u32 rfi() { return (19u << 26) | (50u << 1); }
u32 fmadds(u32 d, u32 a, u32 c, u32 bb) { return (59u << 26) | (d << 21) | (a << 16) | (bb << 11) | (c << 6) | (29u << 1); }
u32 psq_l(u32 d, s32 off, u32 a, u32 w, u32 i) { return (56u << 26) | (d << 21) | (a << 16) | (w << 15) | (i << 12) | (static_cast<u32>(off) & 0xFFF); }
u32 psq_st(u32 s, s32 off, u32 a, u32 w, u32 i) { return (60u << 26) | (s << 21) | (a << 16) | (w << 15) | (i << 12) | (static_cast<u32>(off) & 0xFFF); }
u32 ps_madd(u32 d, u32 a, u32 c, u32 bb) { return (4u << 26) | (d << 21) | (a << 16) | (bb << 11) | (c << 6) | (29u << 1); }
u32 ps_add(u32 d, u32 a, u32 bb) { return (4u << 26) | (d << 21) | (a << 16) | (bb << 11) | (21u << 1); }

u32 nop() { return ori(0, 0, 0); }

// a 32-bit constant in two instructions
void li32(std::vector<u32>& p, u32 r, u32 v) {
    p.push_back(addis(r, 0, v >> 16));
    p.push_back(ori(r, r, v & 0xFFFF));
}

bool gWithJit = false;  // --with-jit

struct Rig {
    WiiMemory mem;
    CpuContext c{mem};
    Interpreter in{c};
    Rig() {
        c.msr = 0x2000;  // FP on, interrupts off
        if (const char* icube = std::getenv("G2C_ICUBE_INTERPRETER"); icube && std::string(icube) == "1") {
            in.enableICubeInterpreter(true);
        }
        if (gWithJit) in.enableJit(true);
    }
    void load(u32 at, const std::vector<u32>& p) {
        for (std::size_t i = 0; i < p.size(); i++) mem.write32(at + static_cast<u32>(i) * 4, p[i]);
    }
};

int gFails = 0;
FILE* gTrace = nullptr;  // --trace <file>: each random case's running digest, to find where two builds part
void check(bool ok, const char* what, unsigned long long got, unsigned long long want) {
    std::printf("  %-44s %s", what, ok ? "ok" : "FAIL");
    if (!ok) std::printf(" (got %llu / 0x%llX, want %llu / 0x%llX)", got, got, want, want), gFails++;
    std::printf("\n");
}

constexpr u32 kProg = 0x80010000;  // inside the hookable code range
constexpr u32 kData = 0x80400000;

// ---- programs (each ends at an endless "b ." whose address is the stop PC)

// Sum of i*i for i = n..1 with a store/load per step, through a counted loop.
std::vector<u32> progSquares(u32 n, u32& end) {
    std::vector<u32> p;
    li32(p, 5, kData);
    p.push_back(addi(3, 0, 0));
    p.push_back(addi(4, 0, static_cast<s32>(n)));
    p.push_back(mtspr(9, 4));  // mtctr
    // loop:
    p.push_back(mullw(6, 4, 4));
    p.push_back(stw(6, 0, 5));
    p.push_back(lwz(7, 0, 5));
    p.push_back(add(3, 3, 7));
    p.push_back(addi(4, 4, -1));
    p.push_back(bdnz(-5 * 4));
    end = kProg + static_cast<u32>(p.size()) * 4;
    p.push_back(b(0));
    return p;
}

// Copy n words MEM1 -> MEM2 with update forms, then xor-fold them back.
std::vector<u32> progCopy(u32 n, u32& end) {
    std::vector<u32> p;
    li32(p, 5, kData - 4);
    li32(p, 6, 0x90100000u - 4);
    p.push_back(addi(4, 0, static_cast<s32>(n)));
    p.push_back(mtspr(9, 4));
    p.push_back(lwzu(7, 4, 5));
    p.push_back(stwu(7, 4, 6));
    p.push_back(bdnz(-2 * 4));
    li32(p, 6, 0x90100000u - 4);
    p.push_back(mtspr(9, 4));
    p.push_back(addi(3, 0, 0));
    p.push_back(lwzu(7, 4, 6));
    p.push_back(xor_(3, 3, 7));
    p.push_back(rlwinm(3, 3, 1, 0, 31));  // rotlwi r3, r3, 1
    p.push_back(bdnz(-3 * 4));
    end = kProg + static_cast<u32>(p.size()) * 4;
    p.push_back(b(0));
    return p;
}

// n calls to a leaf with a stack frame: f(x) = x * 3 + 1, accumulated in r3.
std::vector<u32> progCalls(u32 n, u32& end) {
    std::vector<u32> p;
    li32(p, 1, 0x80700000);  // stack
    p.push_back(addi(3, 0, 0));
    p.push_back(addi(31, 0, static_cast<s32>(n)));
    // loop (index 5):
    const std::size_t loop = p.size();
    p.push_back(stwu(1, -16, 1));
    p.push_back(mfspr(0, 8));
    p.push_back(stw(0, 20, 1));
    p.push_back(stw(3, 8, 1));
    p.push_back(0);  // bl f (patched)
    const std::size_t call = p.size() - 1;
    p.push_back(lwz(0, 20, 1));
    p.push_back(mtspr(8, 0));
    p.push_back(addi(1, 1, 16));
    p.push_back(addi(31, 31, -1));
    p.push_back(cmpwi(0, 31, 0));
    p.push_back(bc(4, 2, static_cast<s32>((loop - p.size()) * 4)));  // bne loop
    end = kProg + static_cast<u32>(p.size()) * 4;
    p.push_back(b(0));
    const std::size_t f = p.size();
    p.push_back(lwz(4, 8, 1));
    p.push_back(mullw(4, 4, 30));  // r30 = 3
    p.push_back(addi(3, 4, 1));
    p.push_back(blr());
    p[call] = bl(static_cast<s32>((f - call) * 4));
    p.insert(p.begin(), addi(30, 0, 3));
    end += 4;
    // the inserted word moved everything by one: the relative branches stay right
    return p;
}

// Paired singles and single-precision FP: v = v * k + c over n steps, stored each step.
std::vector<u32> progFloat(u32 n, u32& end) {
    std::vector<u32> p;
    li32(p, 5, kData);
    p.push_back(psq_l(1, 0, 5, 0, 0));   // f1 = {k, k}
    p.push_back(psq_l(2, 8, 5, 0, 0));   // f2 = {c0, c1}
    p.push_back(psq_l(3, 16, 5, 0, 0));  // f3 = {v0, v1}
    p.push_back(lfs(4, 24, 5));
    p.push_back(addi(4, 0, static_cast<s32>(n)));
    p.push_back(mtspr(9, 4));
    p.push_back(ps_madd(3, 3, 1, 2));
    p.push_back(psq_st(3, 32, 5, 0, 0));
    p.push_back(fmadds(4, 4, 1, 2));
    p.push_back(stfs(4, 40, 5));
    p.push_back(ps_add(5, 3, 3));
    p.push_back(bdnz(-5 * 4));
    end = kProg + static_cast<u32>(p.size()) * 4;
    p.push_back(b(0));
    return p;
}

u64 fnv(u64 h, const void* p, std::size_t n) {
    const u8* b8 = static_cast<const u8*>(p);
    for (std::size_t i = 0; i < n; i++) h = (h ^ b8[i]) * 0x100000001B3ull;
    return h;
}

void knownAnswers() {
    std::printf("known-answer programs:\n");
    {
        Rig r;
        u32 end;
        r.load(kProg, progSquares(1000, end));
        r.c.pc = kProg;
        const auto st = r.in.run(100000, end);
        u32 want = 0;
        for (u32 i = 1; i <= 1000; i++) want += i * i;
        check(st == Interpreter::Stop::StopPc && r.c.gpr[3] == want, "counted loop with load/store", r.c.gpr[3], want);
        check(r.c.insns == 5 + 6 * 1000, "retired instruction count", r.c.insns, 5 + 6 * 1000);
        check(r.c.tb == (5 + 6 * 1000) / 12, "timebase ticks (1 per 12 instructions)", r.c.tb, (5 + 6 * 1000) / 12);
    }
    {
        Rig r;
        for (u32 i = 0; i < 4096; i++) r.mem.write32(kData + i * 4, i * 2654435761u);
        u32 end;
        r.load(kProg, progCopy(4096, end));
        r.c.pc = kProg;
        const auto st = r.in.run(1000000, end);
        u32 want = 0;
        for (u32 i = 0; i < 4096; i++) want = std::rotl(want ^ (i * 2654435761u), 1);
        check(st == Interpreter::Stop::StopPc && r.c.gpr[3] == want, "MEM1 -> MEM2 copy and fold", r.c.gpr[3], want);
    }
    {
        Rig r;
        u32 end;
        r.load(kProg, progCalls(500, end));
        r.c.pc = kProg;
        const auto st = r.in.run(1000000, end);
        u32 want = 0;
        for (u32 i = 0; i < 500; i++) want = want * 3 + 1;
        check(st == Interpreter::Stop::StopPc && r.c.gpr[3] == want && r.c.gpr[1] == 0x80700000, "calls with stack frames", r.c.gpr[3], want);
    }
    {
        Rig r;
        const float k = 0.75f, c0 = 1.5f, c1 = -2.25f, v0 = 3.0f, v1 = 10.0f, s = 0.5f;
        r.mem.write_f32(kData, k), r.mem.write_f32(kData + 4, k), r.mem.write_f32(kData + 8, c0), r.mem.write_f32(kData + 12, c1);
        r.mem.write_f32(kData + 16, v0), r.mem.write_f32(kData + 20, v1), r.mem.write_f32(kData + 24, s);
        u32 end;
        r.load(kProg, progFloat(300, end));
        r.c.pc = kProg;
        const auto st = r.in.run(1000000, end);
        double a = v0, bb = v1, f = s;
        auto sgl = [](double x) { return static_cast<double>(static_cast<float>(x)); };
        for (int i = 0; i < 300; i++) a = sgl(a * k + c0), bb = sgl(bb * k + c1), f = sgl(f * k + c0);
        const bool ok = st == Interpreter::Stop::StopPc && r.c.fpr[3].ps0 == a && r.c.fpr[3].ps1 == bb && r.c.fpr[4].ps0 == f &&
                        r.mem.read_f32(kData + 32) == static_cast<float>(a) && r.mem.read_f32(kData + 40) == static_cast<float>(f);
        check(ok, "paired singles and fmadds", std::bit_cast<u64>(r.c.fpr[3].ps0), std::bit_cast<u64>(a));
    }
    {
        // Decrementer: a handler at 0x900 counts in r20, re-arms DEC to 99 and returns.
        Rig r;
        std::vector<u32> h = {addi(20, 20, 1), addi(21, 0, 99), mtspr(22, 21), rfi()};
        r.load(0x80000900, h);
        std::vector<u32> p;
        li32(p, 9, 0x8000);  // EE
        p.push_back(ori(9, 9, 0x2000));
        p.push_back(mtmsr(9));
        p.push_back(addi(21, 0, 99));
        p.push_back(mtspr(22, 21));
        p.push_back(addi(3, 3, 1));
        p.push_back(b(-4));
        r.load(kProg, p);
        r.c.pc = kProg;
        r.in.run(120000);
        // DEC 99 underflows after 100 ticks = 1200 instructions; each round also runs the 4 handler words
        check(r.c.gpr[20] >= 95 && r.c.gpr[20] <= 100, "decrementer interrupts taken", r.c.gpr[20], 99);
        check(r.c.srr0 >= kProg + 6 * 4 && r.c.srr0 <= kProg + 7 * 4, "interrupted PC in SRR0", r.c.srr0, kProg + 6 * 4);
    }
    {
        // A native hook replaces a function; declining hooks run the guest code.
        Rig r;
        std::vector<u32> p = {bl(4 * 4), addi(4, 3, 0), bl(5 * 4), b(0), addi(3, 0, 7), blr(), b(0), addi(3, 0, 9), blr()};
        // 0: bl f(+16)  1: mr r4,r3  2: bl g(+28)  3: b .   4: f: li r3,7  5: blr  6: -  7: g: li r3,9  8: blr
        r.load(kProg, p);
        int calls = 0;
        r.in.setHook(kProg + 16, [&](CpuContext& c) { c.gpr[3] = 1234; calls++; return true; });
        r.in.setHook(kProg + 28, [&](CpuContext&) { calls += 10; return false; });
        r.c.pc = kProg;
        const auto st = r.in.run(100, kProg + 12);
        check(st == Interpreter::Stop::StopPc && r.c.gpr[4] == 1234 && r.c.gpr[3] == 9 && calls == 11, "hooks (replace, decline)", r.c.gpr[4], 1234);
    }
    {
        // Code rewritten between runs must run as rewritten.
        Rig r;
        r.load(kProg, {addi(3, 0, 1), b(0)});
        r.c.pc = kProg;
        r.in.run(10, kProg + 4);
        const u32 first = r.c.gpr[3];
        r.mem.write32(kProg, addi(3, 0, 2));
        r.c.pc = kProg;
        r.in.run(10, kProg + 4);
        // (the JIT keeps compiled code until icbi, as the hardware's instruction cache would: these
        // three answers are the interpreter's own and are left out with --with-jit)
        if (!gWithJit) check(first == 1 && r.c.gpr[3] == 2, "rewritten code", r.c.gpr[3], 2);
        // ... also when the code rewrites the next word itself
        Rig s;
        std::vector<u32> q;
        li32(q, 5, kProg + 6 * 4);
        li32(q, 6, addi(3, 0, 42));
        q.push_back(stw(6, 0, 5));
        q.push_back(nop());
        q.push_back(addi(3, 0, 1));  // overwritten before it runs
        q.push_back(b(0));
        s.load(kProg, q);
        s.c.pc = kProg;
        s.in.run(100, kProg + 7 * 4);
        if (!gWithJit) check(s.c.gpr[3] == 42, "self-modifying store ahead of PC", s.c.gpr[3], 42);
        // ... also when the rewrite goes through the physical or uncached alias of the code
        Rig t;
        t.load(kProg, {addi(3, 0, 1), b(0)});
        u32 seen[3] = {};
        const u32 aliases[2] = {kProg & 0x0FFFFFFFu, (kProg & 0x0FFFFFFFu) | 0xC0000000u};
        t.c.pc = kProg;
        t.in.run(10, kProg + 4);
        seen[0] = t.c.gpr[3];
        for (u32 i = 0; i < 2; i++) {
            t.mem.write32(aliases[i], addi(3, 0, static_cast<s32>(i + 2)));
            t.c.pc = kProg;
            t.in.run(10, kProg + 4);
            seen[i + 1] = t.c.gpr[3];
        }
        if (!gWithJit) check(seen[0] == 1 && seen[1] == 2 && seen[2] == 3, "code rewritten through its aliases", seen[2], 3);
        if (const ICubeInterpreter* ic = t.in.icubeInterpreter(); ic && !gWithJit) {  // (the JIT owns run())
            check(ic->blocksCompiled() > 0, "cached interpreter compiled blocks", ic->blocksCompiled(), 1);
        }
    }
    {
        Rig r;
        r.c.pc = 0x70000000;
        const auto st = r.in.run(10);
        check(st == Interpreter::Stop::Halted && r.in.lastUnimplementedPc() == 0x70000000, "unmapped fetch halts", static_cast<u64>(st), 2);
        Rig u;
        u.load(kProg, {addi(3, 0, 5), 0x00000000u, addi(3, 0, 6)});
        u.c.pc = kProg;
        const auto su = u.in.run(10);
        check(su == Interpreter::Stop::Unimplemented && u.in.lastUnimplementedPc() == kProg + 4 && u.c.pc == kProg + 4 && u.c.gpr[3] == 5 && u.c.insns == 1,
              "unimplemented word stops before it", u.c.pc, kProg + 4);
        Rig f;
        f.load(kProg, {addi(3, 0, 5), lwz(4, 0, 0) | (0u << 16), b(0)});
        f.mem.write32(kProg + 4, D(32, 4, 6, 0));  // lwz r4, 0(r6), r6 unmapped
        f.c.gpr[6] = 0x70000000;
        f.c.pc = kProg;
        const auto sf = f.in.run(10);
        check(sf == Interpreter::Stop::Halted && f.c.gpr[3] == 5 && f.c.insns == 1, "data fault halts", static_cast<u64>(sf), 2);
        Rig m;
        m.load(kProg, {addi(3, 0, 1), addi(3, 3, 1), addi(3, 3, 1), addi(3, 3, 1)});
        m.c.pc = kProg;
        const auto sm = m.in.run(3);
        if (!gWithJit)  // (a compiled block runs to its end)
            check(sm == Interpreter::Stop::Budget && m.c.gpr[3] == 3 && m.c.pc == kProg + 12, "budget stops exactly", m.c.gpr[3], 3);
    }
}

// One random instruction word, from the mix the random digest uses.
u32 randomInsn(std::mt19937& rng) {
    static const u32 kOps[] = {14, 15, 12, 13, 8, 7, 11, 10, 24, 25, 26, 27, 28, 29, 20, 21, 23, 32, 33, 34, 35, 40, 41, 42, 43,
                               36, 37, 38, 39, 44, 45, 46, 47, 18, 16, 19, 19, 31, 31, 31, 31, 31, 31, 31, 31,
                               48, 49, 50, 51, 52, 53, 54, 55, 56, 57, 60, 61, 59, 59, 59, 63, 63, 63, 63, 4, 4, 4, 4, 4, 3, 17, 0, 1};
    static const u32 kXo31[] = {266, 40, 104, 235, 75, 11, 10, 138, 202, 234, 8, 136, 200, 232, 491, 459, 28, 60, 444, 412, 316, 476,
                                124, 284, 24, 536, 26, 954, 922, 792, 824, 0, 32, 19, 339, 467, 23, 55, 87, 119, 279, 311, 343, 375,
                                83, 144, 146, 86, 54, 278, 246, 470, 854, 534, 790, 662, 918, 595, 210, 659, 242, 371,
                                151, 183, 215, 247, 407, 439, 535, 567, 599, 631, 663, 695, 727, 759, 983, 598, 1014, 4, 982, 777};
    auto r32 = [&] { return static_cast<u32>(rng()); };
        const u32 op = kOps[rng() % (sizeof(kOps) / sizeof(kOps[0]))];
        u32 w = (op << 26) | (r32() & 0x03FFFFFF);
        if (op == 19) {
            static const u32 kXo19[] = {16, 528, 0, 257, 129, 449, 417, 193, 289, 225, 33, 150, 50, 999};
            w = (w & ~(0x3FFu << 1)) | (kXo19[rng() % 14] << 1);
        }
        if (op == 31) {
            const u32 xo = kXo31[rng() % (sizeof(kXo31) / sizeof(kXo31[0]))];
            w = (w & ~(0x3FFu << 1)) | (xo << 1);
            if (xo == 339 || xo == 467) {
                static const u32 kSpr[] = {8, 9, 1, 912, 915, 919, 26, 27, 272, 275, 1008, 22, 268, 269, 284, 285};
                const u32 s = kSpr[rng() % 16];
                w = (w & ~(0x3FFu << 11)) | ((s & 31) << 16) | ((s >> 5) << 11);
            }
        }
        if (op == 63 && (rng() & 1)) {
            static const u32 kXo63[] = {72, 40, 264, 136, 12, 0, 32, 14, 15, 583, 711, 38, 70, 134, 64};
            w = (w & ~(0x3FFu << 1)) | (kXo63[rng() % 15] << 1);
        }
        if (op == 4 && (rng() & 1)) {
            static const u32 kXo4[] = {528, 560, 592, 624, 72, 40, 264, 136, 0, 32, 64, 96, 1014, 6 << 0, 38, 7, 39};
            const u32 x = kXo4[rng() % (sizeof(kXo4) / sizeof(kXo4[0]))];
            if (x < 64 && (x & 6) == 6) w = (w & ~(0x3Fu << 1)) | (x << 1);
            else w = (w & ~(0x3FFu << 1)) | (x << 1);
        }
        return w;
    }

// ---- random cases
u64 randomDigest(u32 cases) {
    Rig r;
    std::mt19937 rng(20261226);
    auto r32 = [&] { return static_cast<u32>(rng()); };
    constexpr u32 kScratch = 0x800F0000, kScratchLen = 0x30000, kPc = 0x80200000;
    std::vector<u8> init(kScratchLen), after(kScratchLen);
    auto randomWord = [&]() { return randomInsn(rng); };
    u64 h = 0xCBF29CE484222325ull;
    for (auto& x : init) x = static_cast<u8>(rng());
    r.mem.copy_in(kScratch, init.data(), kScratchLen);
    for (u32 it = 0; it < cases; it++) {
        CpuContext& c = r.c;
        const bool block = it % 4 == 3;  // a straight-line block of 2-12 words, or one word
        const u32 n = block ? 2 + rng() % 11 : 1;
        for (u32 i = 0; i < 32; i++) {
            c.gpr[i] = (rng() & 1) ? r32() : (kScratch + 0x10000 + (r32() & 0xFFFC));
            if (rng() % 4 == 0) c.gpr[i] = r32() & 0xFF;
        }
        for (u32 i = 0; i < 32; i++) {
            const u32 k = rng() % 5;
            f64 v;
            if (k == 0) v = static_cast<f64>(std::bit_cast<f32>(r32()));
            else if (k == 1) v = std::bit_cast<f64>((static_cast<u64>(r32()) << 32) | r32());
            else if (k == 2) v = static_cast<f64>(static_cast<s32>(r32() % 2001) - 1000) / 8.0;
            else if (k == 3) { static const f64 kSp[] = {0.0, -0.0, 1.0, -1.0, 1e300, -1e-300, 3.4e38, 1e-45}; v = kSp[rng() % 8]; }
            else v = static_cast<f64>(static_cast<f32>((static_cast<s32>(r32() % 20001) - 10000) / 77.0));
            c.fpr[i].ps0 = v;
            c.fpr[i].ps1 = (rng() & 1) ? v * 0.5 : static_cast<f64>(std::bit_cast<f32>(r32()));
        }
        for (u32 i = 0; i < 8; i++) c.gqr[i] = (rng() & 1) ? 0 : (r32() & 0x3F073F07);
        c.setCrValue(r32());
        c.xer = r32() & 0xE0000000u;
        c.lr = r32(), c.ctr = (rng() & 1) ? (r32() & 3) : r32();
        c.msr = (rng() % 8 == 0) ? 0x0032u : 0x2032u;  // sometimes FP off: FP words take vector 0x800
        c.srr0 = r32(), c.srr1 = r32() | 0x2000u;
        c.fpscr = r32() & 0xFFFFF0FFu;
        c.dec = static_cast<s32>(r32() & 0xFF), c.tb = r32();
        c.spr[272] = r32(), c.spr[275] = r32(), c.spr[1008] = r32();
        c.pc = kPc;
        c.insns = rng() % 24;
        for (u32 i = 0; i < n; i++) r.mem.write32(kPc + i * 4, randomWord());
        r.in.clearHalt();
        const auto st = r.in.run(n);
        r.mem.copy_out(after.data(), kScratch, kScratchLen);
        const u32 stv = static_cast<u32>(st);
        h = fnv(h, &stv, 4);
        h = fnv(h, c.gpr, sizeof(c.gpr));
        // NaNs count as one value: the sign and payload of a NaN the host's arithmetic makes can depend on
        // how the compiler arranged that arithmetic (e.g. -(a*c - b)), not on the interpreter's logic.
        for (const PairedSingle& f : c.fpr) {
            const f64 v[2] = {std::isnan(f.ps0) ? NAN : f.ps0, std::isnan(f.ps1) ? NAN : f.ps1};
            h = fnv(h, v, sizeof v);
        }
        const u32 cr = c.crValue();
        const u32 regs[] = {cr, c.xer, c.lr, c.ctr, c.msr, c.srr0, c.srr1, c.fpscr, c.pc};
        h = fnv(h, regs, sizeof(regs));
        h = fnv(h, c.gqr, sizeof(c.gqr));
        h = fnv(h, &c.insns, 8), h = fnv(h, &c.tb, 8), h = fnv(h, &c.dec, 8);
        h = fnv(h, &c.spr[272], 4), h = fnv(h, &c.spr[275], 4), h = fnv(h, &c.spr[1008], 4);
        // the scratch bytes this case changed (by 64-byte chunk), then put back for the next case
        for (u32 off = 0; off < kScratchLen; off += 64) {
            if (std::memcmp(after.data() + off, init.data() + off, 64) == 0) continue;
            h = fnv(h, &off, 4), h = fnv(h, after.data() + off, 64);
            r.mem.copy_in(kScratch + off, init.data() + off, 64);
        }
        if (st == Interpreter::Stop::Unimplemented || st == Interpreter::Stop::Halted) {
            const u32 bad[2] = {r.in.lastUnimplementedPc(), r.in.lastUnimplementedWord()};
            h = fnv(h, bad, sizeof(bad));
        }
        if (gTrace) std::fprintf(gTrace, "%u %016llX st%u pc %08X insns %llu w0 %08X\n", it, static_cast<unsigned long long>(h), stv, c.pc,
                                 static_cast<unsigned long long>(c.insns), r.mem.read32(kPc));
    }
    return h;
}


// ---- JIT differential, whole blocks (--jit-blocks)
// Two machines from identical states: one runs the interpreter, the other the JIT dispatcher (blocks
// linked to each other, budget, exits and fallbacks as in the game). The JIT runs first with a budget;
// the interpreter then runs exactly as many instructions as the JIT retired (a compiled block may run
// past the budget to its end), and one more step when the JIT stopped at a halt, which must stop it too. Every register,
// the stop reason, the retired count, the timebase and a scratch memory window must match bit for bit.
int jitBlocks(u32 cases) {
    if (!G2C_HAS_JIT) {
        std::printf("JIT block differential: skipped (no JIT in this build)\n");
        return 0;
    }
    Rig ra, rb;
    ra.in.enableJit(false);  // (--with-jit gives every Rig one)
    rb.in.enableJit(true);
    if (!rb.in.jit()) {
        std::printf("JIT block differential: skipped (%s)\n", jitStatus().c_str());
        return 0;
    }
    std::mt19937 rng(20261229);
    auto r32 = [&] { return static_cast<u32>(rng()); };
    constexpr u32 kScratch = 0x800F0000, kScratchLen = 0x30000, kPc = 0x80200000;
    std::vector<u8> init(kScratchLen), afterA(kScratchLen), afterB(kScratchLen);
    u32 fails = 0, compared = 0, halted = 0;
    u64 insnsRun = 0;
    for (u32 it = 0; it < cases && fails < 20; it++) {
        const u32 n = 2 + rng() % 15;
        u32 words[17];
        // Every other case keeps to words the interpreter runs and branches that stay in the block, so
        // blocks run longer (loops included) before anything halts.
        const bool clean = it & 1;
        for (u32 i = 0; i < n; i++) {
            u32 w = randomInsn(rng);
            u32 op = w >> 26;
            while (clean && (op == 0 || op == 1 || op == 17 || (op == 19 && ((w >> 1) & 0x3FF) == 999) ||
                             (op == 19 && ((w >> 1) & 0x3FF) == 50) || (op == 31 && ((w >> 1) & 0x3FF) == 777) ||
                             (op == 31 && ((w >> 1) & 0x3FF) == 146))) {
                w = randomInsn(rng);
                op = w >> 26;
            }
            const s32 span = static_cast<s32>(n) + 1;
            const s32 rel = clean ? (static_cast<s32>(rng() % (n + 1)) - static_cast<s32>(i)) * 4
                                  : (static_cast<s32>(rng() % (2 * span + 1)) - span) * 4;  // inside the block, or just past it
            if (op == 16) w = (w & ~0xFFFFu) | (static_cast<u32>(rel) & 0xFFFC) | (w & 1);
            if (op == 18) w = (w & 0xFC000001u) | (static_cast<u32>(rel) & 0x03FFFFFC);
            words[i] = w;
        }
        words[n] = 18u << 26;  // b . (a loop the budget ends)
        for (u32 i = 0; i < 32; i++) {
            ra.c.gpr[i] = (rng() & 1) && !clean ? r32() : (kScratch + 0x10000 + (r32() & 0xFFFC));
            if (rng() % 4 == 0) ra.c.gpr[i] = r32() & 0xFF;
        }
        for (u32 i = 0; i < 32; i++) {
            const u32 k = rng() % 5;
            f64 v;
            if (k == 0) v = static_cast<f64>(std::bit_cast<f32>(r32()));
            else if (k == 1) v = std::bit_cast<f64>((static_cast<u64>(r32()) << 32) | r32());
            else if (k == 2) v = static_cast<f64>(static_cast<s32>(r32() % 2001) - 1000) / 8.0;
            else if (k == 3) { static const f64 kSp[] = {0.0, -0.0, 1.0, -1.0, 1e300, -1e-300, 3.4e38, 1e-45}; v = kSp[rng() % 8]; }
            else v = static_cast<f64>(static_cast<f32>((static_cast<s32>(r32() % 20001) - 10000) / 77.0));
            ra.c.fpr[i].ps0 = v;
            ra.c.fpr[i].ps1 = (rng() & 1) ? v * 0.5 : static_cast<f64>(std::bit_cast<f32>(r32()));
        }
        for (u32 i = 0; i < 8; i++) ra.c.gqr[i] = (rng() & 1) ? 0 : (r32() & 0x3F073F07);
        ra.c.setCrValue(r32());
        ra.c.xer = r32() & 0xE0000000u;
        ra.c.lr = (rng() & 1) ? kPc + 4 * (rng() % (n + 1)) : r32();
        ra.c.ctr = (rng() & 1) ? (r32() & 3) : (rng() & 1) ? kPc + 4 * (rng() % (n + 1)) : r32();
        ra.c.msr = (rng() % 8 == 0) ? 0x0032u : 0x2032u;
        ra.c.srr0 = r32(), ra.c.srr1 = r32() | 0x2000u;
        ra.c.fpscr = r32() & 0xFFFFF0FFu;
        ra.c.dec = 0x7FFFFFFF, ra.c.tb = r32();
        ra.c.spr[272] = r32(), ra.c.spr[275] = r32(), ra.c.spr[1008] = r32();
        ra.c.pc = kPc;
        ra.c.insns = rng() % 24;
        // the same state on the JIT machine
        CpuContext& a = ra.c;
        CpuContext& b = rb.c;
        std::memcpy(b.gpr, a.gpr, sizeof a.gpr), std::memcpy(b.fpr, a.fpr, sizeof a.fpr), std::memcpy(b.crf, a.crf, sizeof a.crf);
        std::memcpy(b.gqr, a.gqr, sizeof a.gqr), std::memcpy(b.spr, a.spr, sizeof a.spr), std::memcpy(b.sr, a.sr, sizeof a.sr);
        b.lr = a.lr, b.ctr = a.ctr, b.xer = a.xer, b.fpscr = a.fpscr, b.msr = a.msr, b.pc = a.pc, b.srr0 = a.srr0, b.srr1 = a.srr1;
        b.dec = a.dec, b.tb = a.tb, b.insns = a.insns;
        for (auto& x : init) x = static_cast<u8>(rng());
        for (Rig* r : {&ra, &rb}) {
            r->mem.copy_in(kScratch, init.data(), kScratchLen);
            for (u32 i = 0; i <= n; i++) r->mem.write32(kPc + i * 4, words[i]);
            r->in.clearHalt();
        }
        rb.in.jit()->invalidateAll();
        const u64 startInsns = a.insns;
        const u64 budget = 8 + rng() % 120;
        const auto sb = rb.in.run(budget);
        auto sa = ra.in.run(b.insns - startInsns);
        if (sb != Interpreter::Stop::Budget && sa == Interpreter::Stop::Budget) sa = ra.in.run(1);  // where the JIT stopped
        insnsRun += b.insns - startInsns;
        if (sb != Interpreter::Stop::Budget) halted++;
        ra.mem.copy_out(afterA.data(), kScratch, kScratchLen);
        rb.mem.copy_out(afterB.data(), kScratch, kScratchLen);
        compared++;
        const bool ok = sa == sb && std::memcmp(a.gpr, b.gpr, sizeof a.gpr) == 0 && std::memcmp(a.fpr, b.fpr, sizeof a.fpr) == 0 &&
                        a.crValue() == b.crValue() && a.xer == b.xer && a.lr == b.lr && a.ctr == b.ctr && a.msr == b.msr && a.pc == b.pc &&
                        a.srr0 == b.srr0 && a.srr1 == b.srr1 && a.fpscr == b.fpscr && a.insns == b.insns && a.tb == b.tb && a.dec == b.dec &&
                        std::memcmp(a.gqr, b.gqr, sizeof a.gqr) == 0 && std::memcmp(a.spr, b.spr, sizeof a.spr) == 0 &&
                        std::memcmp(a.sr, b.sr, sizeof a.sr) == 0 && afterA == afterB;
        if (!ok) {
            fails++;
            std::printf("  [jit-blocks] MISMATCH case %u (stop interp %u jit %u, budget %llu):", it, static_cast<u32>(sa), static_cast<u32>(sb),
                        static_cast<unsigned long long>(budget));
            for (u32 i = 0; i <= n; i++) std::printf(" %08X", words[i]);
            std::printf("\n");
            for (u32 i = 0; i < 32; i++)
                if (a.gpr[i] != b.gpr[i]) std::printf("    r%u interp %08X jit %08X\n", i, a.gpr[i], b.gpr[i]);
            for (u32 i = 0; i < 32; i++)
                if (std::memcmp(&a.fpr[i], &b.fpr[i], sizeof(PairedSingle)))
                    std::printf("    f%u interp %a/%a jit %a/%a\n", i, a.fpr[i].ps0, a.fpr[i].ps1, b.fpr[i].ps0, b.fpr[i].ps1);
            if (a.crValue() != b.crValue()) std::printf("    cr interp %08X jit %08X\n", a.crValue(), b.crValue());
            if (a.xer != b.xer) std::printf("    xer interp %08X jit %08X\n", a.xer, b.xer);
            if (a.lr != b.lr || a.ctr != b.ctr) std::printf("    lr/ctr interp %08X/%08X jit %08X/%08X\n", a.lr, a.ctr, b.lr, b.ctr);
            if (a.pc != b.pc || a.insns != b.insns)
                std::printf("    pc/insns interp %08X/%llu jit %08X/%llu\n", a.pc, static_cast<unsigned long long>(a.insns), b.pc,
                            static_cast<unsigned long long>(b.insns));
            if (a.msr != b.msr || a.srr0 != b.srr0 || a.srr1 != b.srr1)
                std::printf("    msr/srr0/srr1 interp %08X/%08X/%08X jit %08X/%08X/%08X\n", a.msr, a.srr0, a.srr1, b.msr, b.srr0, b.srr1);
            if (a.tb != b.tb || a.dec != b.dec) std::printf("    tb/dec differ\n");
            if (afterA != afterB) std::printf("    memory differs\n");
        }
    }
    std::printf("JIT block differential: %u blocks compared (%llu instructions, %u ended in a halt), %u mismatches\n", compared,
                static_cast<unsigned long long>(insnsRun), halted, fails);
    return fails ? 1 : 0;
}

double bench(const char* name, std::vector<u32> (*make)(u32, u32&), u32 n, u64 insns) {
    Rig r;
    for (u32 i = 0; i < 64; i++) r.mem.write32(kData + i * 4, 0x3F400000u + i);  // floats near 0.75
    u32 end;
    r.load(kProg, make(n, end));
    const auto t0 = std::chrono::steady_clock::now();
    u64 ran = 0;
    while (ran < insns) {
        r.c.pc = kProg;
        const u64 before = r.c.insns;
        r.in.run(insns - ran, end);
        ran += r.c.insns - before;
    }
    const double s = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
    const double mips = static_cast<double>(ran) / s / 1e6;
    std::printf("  %-28s %8.1f M guest instructions/s\n", name, mips);
    return mips;
}

}  // namespace

int main(int argc, char** argv) {
    u32 cases = 200000, jitCases = 0, jitBlockCases = 0;
    double benchM = 0;
    for (int i = 1; i < argc; i++) {
        const std::string a = argv[i];
        if (a == "--cases" && i + 1 < argc) cases = static_cast<u32>(std::atoi(argv[++i]));
        else if (a == "--jit" && i + 1 < argc) jitCases = static_cast<u32>(std::atoi(argv[++i]));
        else if (a == "--jit-blocks" && i + 1 < argc) jitBlockCases = static_cast<u32>(std::atoi(argv[++i]));
        else if (a == "--with-jit") gWithJit = true;
        else if (a == "--trace" && i + 1 < argc) gTrace = std::fopen(argv[++i], "w");
        else if (a == "--bench") benchM = (i + 1 < argc && argv[i + 1][0] != '-') ? std::atof(argv[++i]) : 100.0;
    }
    if (gWithJit) std::printf("(through the JIT dispatcher)\n");
    knownAnswers();
    if (gWithJit) std::printf("backend: %s\n", jitStatus().c_str());
    if (jitCases) {
        const int r = runJitSelfTest(jitCases);
        if (r != 0 && r != 77) gFails++;
    }
    if (jitBlockCases && jitBlocks(jitBlockCases) != 0) gFails++;
    const u64 digest = randomDigest(cases);
    std::printf("random cases: %u, digest %016llX\n", cases, static_cast<unsigned long long>(digest));
    if (benchM > 0) {
        const u64 n = static_cast<u64>(benchM * 1e6);
        std::printf("benchmark (%.0f M instructions each):\n", benchM);
        const double a = bench("integer loop (load/store)", progSquares, 1u << 20, n);
        const double bb = bench("calls with stack frames", progCalls, 1u << 20, n);
        const double f = bench("paired singles / FP", progFloat, 1u << 20, n);
        std::printf("  %-28s %8.1f M/s\n", "geometric mean", std::cbrt(a * bb * f));
    }
    std::printf("%s (%d failure(s))\n", gFails ? "FAILED" : "ALL PASSED", gFails);
    return gFails ? 1 : 0;
}
