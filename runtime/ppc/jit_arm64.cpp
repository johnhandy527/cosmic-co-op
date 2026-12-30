// arm64 block JIT for the Broadway CPU: the Jit interface of jit.hpp on AArch64 hosts (Linux, macOS,
// iOS), with the in-tree encoder (a64_emitter.hpp) and the platform's executable memory
// (jit_memory.hpp). It mirrors the x86-64 backend (jit.cpp): blocks end where isTerminator() says,
// guest registers stay in CpuContext, the instructions below are compiled natively and every other
// one calls the interpreter for that one instruction (Interpreter::execForJit), so coverage can grow
// without ever being incomplete.
//
// Pinned host registers while compiled code runs:
//   x19  CpuContext*                      x24  MEM1 host base (inline RAM path)
//   x20  WiiMemory region bases (16 x u8*) x25  MEM1 size (the inline path's bound)
//   x21  WiiMemory region sizes (16 x u32) x26  effective address (w26)
//   x22  instructions left before linked   x27  value loaded or to store
//        blocks must return (linkUntil - insns)
//   x23  block table (Block* per MEM1 code word)   x28  Helpers (C helpers, constants)
// All of them are callee-saved in the AAPCS64, so C helpers keep them; nothing else (and no SIMD
// register) holds a value across a helper call.
//
// Blocks jump straight to each other (a B instruction patched to the target's linkEntry, sent back to
// the shared exit when the target is invalidated); blr, bctr and rfi look their target up in the
// block table. Before every C helper call c.insns is brought up to date exactly (instructions of the
// block before this one included), and the budget is taken again afterwards.
//
// FMA: the interpreter's fmadd family is plain C++ (a * c + b), which the host compiler may or may
// not fuse, and may negate with fneg or fold into fnmadd. At startup each fused-multiply-add kind is
// run through the interpreter and through every candidate instruction sequence on inputs that tell
// them apart (rounding of the product, signed zeros, NaN operand order); the JIT emits the one that
// matches bit for bit, or leaves that instruction to the interpreter.

#include "jit.hpp"

#include "a64_emitter.hpp"
#include "interpreter.hpp"
#include "jit_memory.hpp"
#include "jit_shared.hpp"

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <functional>
#include <limits>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#if !defined(__aarch64__)
#error "jit_arm64.cpp is the arm64 backend: build jit.cpp (x86-64) or jit_stub.cpp for this target"
#endif

namespace g2c {

namespace {

using namespace a64;

constexpr u32 kMaxBlock = 64;
constexpr u32 kDirectBase = 0x80000000u;
constexpr u32 kDirectSize = 0x00800000u;  // MEM1 code: 0x80000000-0x807FFFFF

// ---- C helpers called from compiled code (memory slow paths, the interpreter)
u32 jitRead8(CpuContext* c, u32 a) {
    try { return c->mem.read8(a); } catch (const GuestFault&) { c->jitFault = 1; return 0; }
}
u32 jitRead16(CpuContext* c, u32 a) {
    try { return c->mem.read16(a); } catch (const GuestFault&) { c->jitFault = 1; return 0; }
}
u32 jitRead16s(CpuContext* c, u32 a) {
    try { return static_cast<u32>(static_cast<s32>(static_cast<s16>(c->mem.read16(a)))); } catch (const GuestFault&) { c->jitFault = 1; return 0; }
}
u32 jitRead32(CpuContext* c, u32 a) {
    try { return c->mem.read32(a); } catch (const GuestFault&) { c->jitFault = 1; return 0; }
}
u64 jitRead64(CpuContext* c, u32 a) {
    try { return c->mem.read64(a); } catch (const GuestFault&) { c->jitFault = 1; return 0; }
}
void jitWrite8(CpuContext* c, u32 a, u64 v) {
    try { c->mem.write8(a, static_cast<u8>(v)); } catch (const GuestFault&) { c->jitFault = 1; }
}
void jitWrite16(CpuContext* c, u32 a, u64 v) {
    try { c->mem.write16(a, static_cast<u16>(v)); } catch (const GuestFault&) { c->jitFault = 1; }
}
void jitWrite32(CpuContext* c, u32 a, u64 v) {
    try { c->mem.write32(a, static_cast<u32>(v)); } catch (const GuestFault&) { c->jitFault = 1; }
}
void jitWrite64(CpuContext* c, u32 a, u64 v) {
    try { c->mem.write64(a, v); } catch (const GuestFault&) { c->jitFault = 1; }
}
u32 jitFallback(Interpreter* in, u32 w, u32 pc) {
    gJitFallbackHist[jitOpKey(w)]++;
    return in->execForJit(w, pc) ? 1u : 0u;
}
u32 jitHook(Interpreter* in, u32 pc) { return in->hookForJit(pc); }
void jitHookDeclined(Interpreter* in, u32 pc) { in->hookDeclined(pc); }

// What x28 points at while compiled code runs.
struct alignas(16) Helpers {
    f64 one2[2] = {1.0, 1.0};  // (16-byte aligned: ldr q)
    const void* read8 = reinterpret_cast<const void*>(&jitRead8);
    const void* read16 = reinterpret_cast<const void*>(&jitRead16);
    const void* read16s = reinterpret_cast<const void*>(&jitRead16s);
    const void* read32 = reinterpret_cast<const void*>(&jitRead32);
    const void* read64 = reinterpret_cast<const void*>(&jitRead64);
    const void* write8 = reinterpret_cast<const void*>(&jitWrite8);
    const void* write16 = reinterpret_cast<const void*>(&jitWrite16);
    const void* write32 = reinterpret_cast<const void*>(&jitWrite32);
    const void* write64 = reinterpret_cast<const void*>(&jitWrite64);
    const void* fallback = reinterpret_cast<const void*>(&jitFallback);
    const void* hook = reinterpret_cast<const void*>(&jitHook);
    const void* hookDeclined = reinterpret_cast<const void*>(&jitHookDeclined);
    Interpreter* interp = nullptr;
    f64 psqLoad[64] = {}, psqStore[64] = {};  // the GQR's 6-bit signed scale s as 2^-s (loads) and 2^s (stores)
    f64 quantLo[4] = {0.0, 0.0, -128.0, -32768.0}, quantHi[4] = {255.0, 65535.0, 127.0, 32767.0};
    Helpers() {
        for (int i = 0; i < 64; i++) {
            const int s = (i & 0x20) ? i - 64 : i;
            psqLoad[i] = std::ldexp(1.0, -s);
            psqStore[i] = std::ldexp(1.0, s);
        }
    }
};
#define HOFF(field) static_cast<s64>(offsetof(Helpers, field))

inline u32 mask32(u32 mb, u32 me) {
    const u32 a = 0xFFFFFFFFu >> mb;
    const u32 b = me == 31 ? 0xFFFFFFFFu : ~(0xFFFFFFFFu >> (me + 1));
    return mb <= me ? (a & b) : (a | b);
}

// ---- fused multiply-add: which instruction sequence matches the interpreter (see the top)
enum FmaKind { FMADD, FMSUB, FNMADD, FNMSUB };
// Candidates: bit 0 product operand order (a*c, c*a); bit 1 add operand order for the unfused
// forms (t + b, b + t); style in bits 2-3: 0 unfused, 1 fused (negated afterwards), 2 fused with the
// negation folded in (fnmadd / fmsub).
constexpr int kFmaVariants = 12;
constexpr int kNoVariant = -1;
int fmaStyle(int v) { return v >> 2; }
bool fmaSwapMul(int v) { return v & 1; }
bool fmaSwapAdd(int v) { return (v >> 1) & 1; }
bool fmaVariantMeaningful(FmaKind k, int v) {
    const int st = fmaStyle(v);
    if (st > 2) return false;
    if (st != 0 && fmaSwapAdd(v)) return false;       // the addend of a fused op has one place
    if (st == 0 && fmaSwapAdd(v) && (k == FMSUB || k == FNMSUB)) return false;  // subtraction has one order
    if (st == 2 && (k == FMADD || k == FMSUB)) return false;  // nothing to fold
    return true;
}

// d = kind(a, c, b) with V4 as scratch; vec: both lanes (2D).
void emitFma(Emitter& e, FmaKind k, int v, bool vec, VReg d, VReg a, VReg c, VReg b) {
    const VReg n = fmaSwapMul(v) ? c : a, m = fmaSwapMul(v) ? a : c;
    const bool neg = k == FNMADD || k == FNMSUB, sub = k == FMSUB || k == FNMSUB;
    const VReg t = V4;
    switch (fmaStyle(v)) {
    case 0:
        if (vec) {
            e.fmul2d(t, n, m);
            if (sub) e.fsub2d(d, t, b);
            else if (fmaSwapAdd(v)) e.fadd2d(d, b, t);
            else e.fadd2d(d, t, b);
            if (neg) e.fneg2d(d, d);
        } else {
            e.fmuld(t, n, m);
            if (sub) e.fsubd(d, t, b);
            else if (fmaSwapAdd(v)) e.faddd(d, b, t);
            else e.faddd(d, t, b);
            if (neg) e.fnegd(d, d);
        }
        break;
    case 1:
        if (vec) {
            if (sub) e.fneg2d(t, b);  // n*m - b: the addend negated, as fnmsub does
            else e.movv(t, b);
            e.fmla2d(t, n, m);
            if (neg) e.fneg2d(d, t);
            else e.movv(d, t);
        } else {
            if (sub) e.fnmsubd(d, n, m, b);
            else e.fmaddd(d, n, m, b);
            if (neg) e.fnegd(d, d);
        }
        break;
    default:  // folded negation: fnmadd = -b - n*m, fmsub = b - n*m
        if (vec) {
            if (k == FNMADD) e.fneg2d(t, b);
            else e.movv(t, b);
            e.fmls2d(t, n, m);
            e.movv(d, t);
        } else {
            if (k == FNMADD) e.fnmaddd(d, n, m, b);
            else e.fmsubd(d, n, m, b);
        }
        break;
    }
}

struct Offsets {
    s64 gpr, cr, lr, ctr, xer, fpscr, gqr, msr, spr, pc, srr0, srr1, insns, fault, linkUntil, fpr;
};

using Block = Jit::Block;

}  // namespace

// ------------------------------------------------------------------ backend state
struct JitEmitter {
    JitCode code;
    Emitter e;
    bool ok = false;
    std::string how, why;
    Helpers helpers;
    Offsets off{};
    s64 linkEntryOff = 0;  // offsetof(Block, linkEntry), measured
    std::size_t thunkEnd = 0;
    // The matching candidate per FMA kind: [scalar double, scalar single, paired, madds0, madds1][kind]
    // (madds0/1 use the FMADD slot), or kNoVariant: that instruction goes to the interpreter.
    int fma[5][4];
    std::string fmaReport;
    // Blocks in the lookup tables (compiled since the last invalidateAll and not invalidated since),
    // and the block-table slots in use: invalidation touches only these, not every block ever made
    // or the whole table.
    std::vector<Block*> live;
    std::vector<u32> directUsed;

    static std::size_t codeSize() {
        static const std::size_t n = [] {
            const char* e = std::getenv("G2C_JIT_CODE_MB");
            const long mb = e ? std::atol(e) : 0;
            return static_cast<std::size_t>(mb > 0 ? mb : 64) << 20;
        }();
        return n;
    }

    // Writing code: makes it writable (MAP_JIT) until done() flushes the instruction cache.
    void beginWrite() { jitBeginWrite(code); }
    void endWrite(const u8* from, std::size_t n) { jitEndWrite(code, from, n); }

    ~JitEmitter() { jitReleaseCode(code); }
};

namespace {

// ------------------------------------------------------------------ one block
class BlockBuilder {
public:
    BlockBuilder(JitEmitter& j, Interpreter& in) : J(j), g(j.e), off(j.off), interp(in) {}

    GatherPipeFast* gather = nullptr;
    u32 blockStart = 0;
    const u8* exit0 = nullptr;
    struct Site {
        const u8* site;
        u32 target;
    };
    std::vector<Site>* exits = nullptr;
    bool exited = false;
    u32 curIndex = 0;  // the instruction being emitted, counted from the block start

    std::deque<Emitter::Label> labels;
    Emitter::Label& label() { return labels.emplace_back(); }
    std::vector<std::function<void()>> cold;
    Emitter::Label toExit0;  // a local "b exit0": conditional branches reach only +-1 MB

    // ---- context access
    void ctx(Emitter::MemOp op, u32 reg, s64 o) {
        if (Emitter::memOffOk(op, o)) return g.mem(op, reg, X19, o);
        g.movx(X17, static_cast<u64>(o));
        g.add(X17, X19, X17, true);
        g.mem(op, reg, X17, 0);
    }
    void ldrG(Reg t, u32 r) { ctx(Emitter::LDRW, t, off.gpr + 4 * r); }
    void strG(Reg t, u32 r) { ctx(Emitter::STRW, t, off.gpr + 4 * r); }
    void ldrF0(VReg t, u32 r) { ctx(Emitter::LDRD, t, off.fpr + 16 * r); }
    void ldrF1(VReg t, u32 r) { ctx(Emitter::LDRD, t, off.fpr + 16 * r + 8); }
    void strF0(VReg t, u32 r) { ctx(Emitter::STRD, t, off.fpr + 16 * r); }
    void strF1(VReg t, u32 r) { ctx(Emitter::STRD, t, off.fpr + 16 * r + 8); }
    void ldrFP(VReg t, u32 r) { ctx(Emitter::LDRQ, t, off.fpr + 16 * r); }
    void strFP(VReg t, u32 r) { ctx(Emitter::STRQ, t, off.fpr + 16 * r); }
    void ldrX0(Reg t, u32 r) { ctx(Emitter::LDRX, t, off.fpr + 16 * r); }
    void ldrX1(Reg t, u32 r) { ctx(Emitter::LDRX, t, off.fpr + 16 * r + 8); }
    void strX0(Reg t, u32 r) { ctx(Emitter::STRX, t, off.fpr + 16 * r); }
    void strX1(Reg t, u32 r) { ctx(Emitter::STRX, t, off.fpr + 16 * r + 8); }
    void ldrCrf(Reg t, u32 f) { ctx(Emitter::LDRB, t, off.cr + f); }
    void strCrf(Reg t, u32 f) { ctx(Emitter::STRB, t, off.cr + f); }
    void setPc(u32 v) {
        g.movw(X9, v);
        ctx(Emitter::STRW, X9, off.pc);
    }

    // Logical immediates that may not be encodable: through x16 when not.
    void andI(Reg d, Reg n, u64 v, bool x = false) {
        if (!g.andi(d, n, v, x)) x ? g.movx(X16, v) : g.movw(X16, static_cast<u32>(v)), g.andr(d, n, X16, x);
    }
    void orrI(Reg d, Reg n, u64 v, bool x = false) {
        if (!g.orri(d, n, v, x)) x ? g.movx(X16, v) : g.movw(X16, static_cast<u32>(v)), g.orr(d, n, X16, x);
    }
    void eorI(Reg d, Reg n, u64 v, bool x = false) {
        if (!g.eori(d, n, v, x)) x ? g.movx(X16, v) : g.movw(X16, static_cast<u32>(v)), g.eor(d, n, X16, x);
    }

    // w = a + imm (32-bit, any imm)
    void addImm(Reg d, Reg a, s32 imm) {
        if (imm == 0) {
            if (d != a) g.mov(d, a);
        } else if (imm > 0 && Emitter::arithImmOk(static_cast<u32>(imm))) {
            g.addi(d, a, static_cast<u32>(imm));
        } else if (imm < 0 && Emitter::arithImmOk(static_cast<u32>(-static_cast<s64>(imm)))) {
            g.subi(d, a, static_cast<u32>(-static_cast<s64>(imm)));
        } else {
            g.movw(X16, static_cast<u32>(imm));
            g.add(d, a, X16);
        }
    }

    // ---- budget and exits
    void countTo(u32 pc) {
        const u32 n = (pc - blockStart) / 4 + 1;
        g.subi(X22, X22, n, true);
    }
    void jumpStatic(u32 target) {
        exits->push_back({g.here(), target});
        g.b(exit0);
    }
    void exitStatic(u32 target, u32 pc) {
        countTo(pc);
        setPc(target);
        jumpStatic(target);
        exited = true;
    }
    // Jumps to the block for the guest address in w9 (already stored in c.pc), or leaves.
    void lookupDynamic() {
        eorI(X10, X9, 0x80000000u);
        g.cmpi(X10, kDirectSize);
        g.bcond(HS, toExit0);
        g.lsri(X10, X10, 2);
        g.memReg(Emitter::LDRX, X11, X23, X10, UXTW, true);
        g.cbz(X11, toExit0, true);
        g.mem(Emitter::LDRX, X12, X11, J.linkEntryOff);
        g.br(X12);
    }
    void exitDynamic(u32 pc) {
        countTo(pc);
        lookupDynamic();
        exited = true;
    }

    // Calls a helper (by its Helpers slot) with x0-x2 already loaded. c.insns is exact for it: the
    // instructions of this block before the current one have retired.
    void callHelper(s64 slot) {
        ctx(Emitter::LDRX, X9, off.linkUntil);
        g.sub(X9, X9, X22, true);
        if (curIndex) g.addi(X9, X9, curIndex, true);
        ctx(Emitter::STRX, X9, off.insns);
        g.mem(Emitter::LDRX, X16, X28, slot);
        g.blr(X16);
        ctx(Emitter::LDRX, X9, off.linkUntil);
        ctx(Emitter::LDRX, X10, off.insns);
        g.sub(X22, X9, X10, true);
        if (curIndex) g.addi(X22, X22, curIndex, true);
    }
    void interpArg() { g.mem(Emitter::LDRX, X0, X28, HOFF(interp)); }

    void fallbackCall(u32 w, u32 pc, Emitter::Label& fail) {
        interpArg();
        g.movw(X1, w);
        g.movw(X2, pc);
        callHelper(HOFF(fallback));
        g.cbz(X0, fail);
    }

    void hookPrologue(u32 pc) {
        Emitter::Label& body = label();
        interpArg();
        g.movw(X1, pc);
        callHelper(HOFF(hook));
        g.cbz(X0, body);
        g.cmpi(X0, 1);
        g.bcond(NE, toExit0);
        ctx(Emitter::LDRW, X9, off.pc);
        lookupDynamic();
        g.bind(body);
    }

    // ---- condition register
    // A compare sets a CR field from the host flags; they stay live (no instruction after sets flags)
    // so a conditional branch right after on that field can use them (liveField).
    int liveField = -1;
    bool liveSigned = false;
    int prevLiveField = -1;
    void crFromFlags(u32 field, bool isSigned) {
        ctx(Emitter::LDRW, X9, off.xer);
        g.lsri(X9, X9, 31);  // SO
        orrI(X11, X9, 8);
        orrI(X12, X9, 4);
        g.csel(X10, X11, X12, isSigned ? LT : LO);
        orrI(X11, X9, 2);
        g.csel(X10, X11, X10, EQ);
        strCrf(X10, field);
        liveField = static_cast<int>(field);
        liveSigned = isSigned;
    }
    void record(Reg r) {
        g.cmpi(r, 0);
        crFromFlags(0, true);
    }
    // XER[CA] = w (0/1)
    void setCa(Reg v) {
        ctx(Emitter::LDRW, X10, off.xer);
        g.bfi(X10, v, 29, 1);
        ctx(Emitter::STRW, X10, off.xer);
    }
    void caFromC() {
        g.cset(X11, CS);
        setCa(X11);
    }
    // host C = XER[CA]
    void cFromCa() {
        ctx(Emitter::LDRW, X10, off.xer);
        g.ubfx(X10, X10, 29, 1);
        g.cmpi(X10, 1);
    }

    // Branch condition (BO, BI) with the CTR decrement; to notTaken when it fails.
    void branchCond(u32 bo, u32 bi, bool useCtr, Emitter::Label& notTaken) {
        if (useCtr && !(bo & 4)) {
            ctx(Emitter::LDRW, X10, off.ctr);
            g.subi(X10, X10, 1);
            ctx(Emitter::STRW, X10, off.ctr);
            if (bo & 2) g.cbnz(X10, notTaken);  // branch if CTR == 0
            else g.cbz(X10, notTaken);
        }
        if (!(bo & 16)) {
            ldrCrf(X10, bi >> 2);
            if ((bo >> 3) & 1) g.tbz(X10, 3 - (bi & 3), notTaken);
            else g.tbnz(X10, 3 - (bi & 3), notTaken);
        }
    }
    bool fusedCond(u32 bo, u32 bi, bool useCtr, Emitter::Label& notTaken) {
        if ((bo & 16) || (useCtr && !(bo & 4)) || static_cast<int>(bi >> 2) != prevLiveField || (bi & 3) == 3) return false;
        const bool want = (bo >> 3) & 1;
        Cond taken;
        switch (bi & 3) {
        case 0: taken = liveSigned ? LT : LO; break;
        case 1: taken = liveSigned ? GT : HI; break;
        default: taken = EQ; break;
        }
        g.bcond(want ? invert(taken) : taken, notTaken);
        return true;
    }

    // ---- memory
    // EA into w26.
    void eaD(u32 a, s32 simm) {
        if (a) {
            ldrG(X26, a);
            addImm(X26, X26, simm);
        } else {
            g.movw(X26, static_cast<u32>(simm));
        }
    }
    void eaX(u32 a, u32 b) {
        ldrG(X26, b);
        if (a) {
            ldrG(X9, a);
            g.add(X26, X9, X26);
        }
    }

    static Emitter::MemOp loadOp(u32 size) {
        return size == 8 ? Emitter::LDRX : size == 4 ? Emitter::LDRW : size == 2 ? Emitter::LDRH : Emitter::LDRB;
    }
    static Emitter::MemOp storeOp(u32 size) {
        return size == 8 ? Emitter::STRX : size == 4 ? Emitter::STRW : size == 2 ? Emitter::STRH : Emitter::STRB;
    }
    // Big-endian guest bytes (as loaded) in w27 -> the value.
    void fromGuest(u32 size, bool sext) {
        switch (size) {
        case 8: g.rev(X27, X27, true); break;
        case 4: g.rev(X27, X27); break;
        case 2:
            g.rev16(X27, X27);
            if (sext) g.sxth(X27, X27);
            break;
        default: break;
        }
    }

    // Load `size` bytes from [w26] into w27/x27 (byteRev: as stored, little-endian). MEM1 inline,
    // the other RAM regions out of line through the region table, everything else through the
    // interpreter's memory path (MMIO, faults -> fail). An access is checked at its first byte, as
    // WiiMemory's own fast path does (each region has spare bytes after it).
    void load(u32 size, bool sext, Emitter::Label& fail, bool byteRev = false) {
        Emitter::Label& slow = label();
        Emitter::Label& done = label();
        auto finish = [this, size, sext, byteRev] {
            if (!byteRev) fromGuest(size, sext);
            else if (size == 2 && sext) g.sxth(X27, X27);
        };
        eorI(X9, X26, 0x80000000u);
        g.cmp(X9, X25);
        g.bcond(HS, slow);
        g.memReg(loadOp(size), X27, X24, X9, UXTW, false);
        finish();
        g.bind(done);
        Emitter::Label* f = &fail;
        cold.push_back([this, &slow, &done, f, size, sext, byteRev, finish] {
            Emitter::Label& helper = label();
            g.bind(slow);
            g.lsri(X9, X26, 28);
            g.memReg(Emitter::LDRX, X10, X20, X9, UXTW, true);
            g.memReg(Emitter::LDRW, X11, X21, X9, UXTW, true);
            andI(X12, X26, 0x0FFFFFFFu);
            g.cmp(X12, X11);
            g.bcond(HS, helper);
            g.memReg(loadOp(size), X27, X10, X12, UXTW, false);
            finish();
            g.b(done);
            g.bind(helper);
            g.mov(X0, X19, true);
            g.mov(X1, X26);
            callHelper(size == 8 ? HOFF(read64) : size == 4 ? HOFF(read32) : size == 2 ? (sext && !byteRev ? HOFF(read16s) : HOFF(read16)) : HOFF(read8));
            ctx(Emitter::LDRW, X9, off.fault);
            g.cbnz(X9, *f);
            g.mov(X27, X0, size == 8);
            if (byteRev) {  // the helper reads big-endian: back to the stored order
                if (size == 4) g.rev(X27, X27);
                else if (size == 2) {
                    g.rev16(X27, X27);
                    if (sext) g.sxth(X27, X27);
                    else g.uxth(X27, X27);
                }
            }
            g.b(done);
        });
    }

    // Store the low `size` bytes of w27/x27 to [w26] (byteRev: little-endian); laid out like load(),
    // with the gather pipe (0xCC008000) written directly while its fast path is on.
    void store(u32 size, Emitter::Label& fail, bool byteRev = false) {
        Emitter::Label& slow = label();
        Emitter::Label& done = label();
        // the bytes to write, in memory order, in w10/x10
        auto bytes = [this, size, byteRev] {
            if (size == 1) return g.mov(X10, X27);
            if (byteRev) {
                if (size == 2) g.uxth(X10, X27);
                else g.mov(X10, X27, size == 8);
                return;
            }
            if (size == 8) g.rev(X10, X27, true);
            else if (size == 4) g.rev(X10, X27);
            else g.rev16(X10, X27);
        };
        eorI(X9, X26, 0x80000000u);
        g.cmp(X9, X25);
        g.bcond(HS, slow);
        bytes();
        g.memReg(storeOp(size), X10, X24, X9, UXTW, false);
        g.bind(done);
        Emitter::Label* f = &fail;
        GatherPipeFast* gp = gather;
        cold.push_back([this, &slow, &done, f, size, byteRev, bytes, gp] {
            Emitter::Label& helper = label();
            g.bind(slow);
            g.lsri(X9, X26, 28);
            g.memReg(Emitter::LDRX, X13, X20, X9, UXTW, true);
            g.memReg(Emitter::LDRW, X11, X21, X9, UXTW, true);
            andI(X12, X26, 0x0FFFFFFFu);
            g.cmp(X12, X11);
            g.bcond(HS, helper);
            bytes();
            g.memReg(storeOp(size), X10, X13, X12, UXTW, false);
            g.b(done);
            g.bind(helper);
            if (gp && !byteRev) {
                Emitter::Label& call = label();
                andI(X9, X26, 0xFFFFF000u);
                g.movw(X10, 0xCC008000u);
                g.cmp(X9, X10);
                g.bcond(NE, call);
                g.movx(X11, reinterpret_cast<u64>(gp));
                g.mem(Emitter::LDRX, X12, X11, offsetof(GatherPipeFast, cur));
                g.addi(X13, X12, size, true);
                g.mem(Emitter::LDRX, X14, X11, offsetof(GatherPipeFast, end));
                g.cmp(X13, X14, true);
                g.bcond(HI, call);
                bytes();
                g.mem(storeOp(size) == Emitter::STRX ? Emitter::STRX : storeOp(size), X10, X12, 0);
                g.mem(Emitter::STRX, X13, X11, offsetof(GatherPipeFast, cur));
                g.mem(Emitter::LDRX, X14, X11, offsetof(GatherPipeFast, writes));
                g.addi(X14, X14, size == 8 ? 2 : 1, true);  // as two 4-byte writes
                g.mem(Emitter::STRX, X14, X11, offsetof(GatherPipeFast, writes));
                g.b(done);
                g.bind(call);
            }
            g.mov(X0, X19, true);
            g.mov(X1, X26);
            if (!byteRev) g.mov(X2, X27, true);
            else if (size == 4) g.rev(X2, X27);
            else if (size == 2) g.rev16(X2, X27);
            else g.mov(X2, X27, true);
            callHelper(size == 8 ? HOFF(write64) : size == 4 ? HOFF(write32) : size == 2 ? HOFF(write16) : HOFF(write8));
            ctx(Emitter::LDRW, X9, off.fault);
            g.cbnz(X9, *f);
            g.b(done);
        });
    }

    // lmw/stmw: every word in MEM1 inline, anything else through the interpreter.
    void multiWord(u32 d, u32 a, s32 simm, bool isStore, u32 w, u32 pc, Emitter::Label& fail) {
        const u32 n = 32 - d;
        Emitter::Label& slow = label();
        Emitter::Label& done = label();
        eaD(a, simm);
        eorI(X9, X26, 0x80000000u);
        g.movw(X10, WiiMemory::MEM1_SIZE - 4 * (n - 1));  // the last word's first byte in MEM1
        g.cmp(X9, X10);
        g.bcond(HS, slow);
        g.add(X11, X24, X9, true);
        for (u32 r = d; r < 32; r++) {
            const s64 at = (r - d) * 4;
            if (isStore) {
                ldrG(X12, r);
                g.rev(X12, X12);
                g.mem(Emitter::STRW, X12, X11, at);
            } else {
                g.mem(Emitter::LDRW, X12, X11, at);
                g.rev(X12, X12);
                strG(X12, r);
            }
        }
        g.bind(done);
        Emitter::Label* f = &fail;
        cold.push_back([this, &slow, &done, f, w, pc] {
            g.bind(slow);
            fallbackCall(w, pc, *f);
            g.b(done);
        });
    }

    // dcbz: a MEM1 line inline, anything else through the interpreter.
    void dcbz(u32 a, u32 b, u32 w, u32 pc, Emitter::Label& fail) {
        Emitter::Label& slow = label();
        Emitter::Label& done = label();
        eaX(a, b);
        andI(X9, X26, 0xFFFFFFE0u);
        eorI(X10, X9, 0x80000000u);
        g.cmp(X10, X25);
        g.bcond(HS, slow);
        g.add(X11, X24, X10, true);
        g.stp(ZR, ZR, X11, 0);
        g.stp(ZR, ZR, X11, 16);
        g.bind(done);
        Emitter::Label* f = &fail;
        cold.push_back([this, &slow, &done, f, w, pc] {
            g.bind(slow);
            fallbackCall(w, pc, *f);
            g.b(done);
        });
    }

    // CR bit operation: CR[d] = op(CR[a], CR[b]).
    void crLogic(u32 xo, u32 d, u32 a, u32 b) {
        ldrCrf(X10, a >> 2);
        g.lsri(X10, X10, 3 - (a & 3));
        ldrCrf(X11, b >> 2);
        g.lsri(X11, X11, 3 - (b & 3));
        switch (xo) {
        case 257: g.andr(X10, X10, X11); break;  // crand
        case 129: g.bic(X10, X10, X11); break;   // crandc
        case 449: g.orr(X10, X10, X11); break;   // cror
        case 417: g.orn(X10, X10, X11); break;   // crorc
        case 193: g.eor(X10, X10, X11); break;   // crxor
        case 289: g.eon(X10, X10, X11); break;   // creqv
        case 225: g.andr(X10, X10, X11); g.mvn(X10, X10); break;  // crnand
        default: g.orr(X10, X10, X11); g.mvn(X10, X10); break;     // crnor
        }
        ldrCrf(X12, d >> 2);
        g.bfi(X12, X10, 3 - (d & 3), 1);
        strCrf(X12, d >> 2);
    }

    // ---- floating point
    void roundScalar(VReg v) {
        g.fcvtsd(v, v);
        g.fcvtds(v, v);
    }
    void roundPacked(VReg v) {
        g.fcvtn2s(v, v);
        g.fcvtl2d(v, v);
    }
    // w27 (float bits) -> double in v
    void singleBits(VReg v) {
        g.fmovFromW(v, X27);
        g.fcvtds(v, v);
    }
    void crFromFcmp(u32 field) {
        g.movw(X10, 4);
        g.movw(X11, 8);
        g.csel(X10, X11, X10, MI);
        g.movw(X11, 2);
        g.csel(X10, X11, X10, EQ);
        g.movw(X11, 1);
        g.csel(X10, X11, X10, VS);
        strCrf(X10, field);
    }

    bool emitFpMem(u32 w, Emitter::Label& fail) {
        const u32 op = w >> 26;
        const u32 d = (w >> 21) & 31, a = (w >> 16) & 31;
        const s32 simm = static_cast<s16>(w & 0xFFFF);
        const bool upd = op & 1;
        if (upd && a == 0) return false;
        eaD(a, simm);
        fpMemOp(op <= 49 ? 0 : op <= 51 ? 1 : op <= 53 ? 2 : 3, d, fail);
        if (upd) strG(X26, a);
        return true;
    }
    // kind 0 lfs, 1 lfd, 2 stfs, 3 stfd, 4 stfiwx; EA in w26
    void fpMemOp(int kind, u32 d, Emitter::Label& fail) {
        switch (kind) {
        case 0:
            load(4, false, fail);
            singleBits(V0);
            strF0(V0, d);
            strF1(V0, d);
            break;
        case 1:
            load(8, false, fail);
            strX0(X27, d);
            break;
        case 2:
            ldrF0(V0, d);
            g.fcvtsd(V0, V0);
            g.fmovToW(X27, V0);
            store(4, fail);
            break;
        case 3:
            ldrX0(X27, d);
            store(8, fail);
            break;
        default:
            ctx(Emitter::LDRW, X27, off.fpr + 16 * d);  // the low word of the FPR's bits
            store(4, fail);
            break;
        }
    }

    // psq_l / psq_st with EA in w26 (D form: offset applied; indexed: rA + rB). Float GQR types
    // inline; quantized (types 4-7) inline too, branching on the GQR at run time.
    void psqCore(bool isLoad, u32 d, u32 gi, bool wb, Emitter::Label& fail) {
        Emitter::Label& quant = label();
        Emitter::Label& done = label();
        const s64 gqr = off.gqr + 4 * gi;
        ctx(Emitter::LDRW, X11, gqr);
        if (isLoad) {
            g.tbnz(X11, 18, quant);
            load(4, false, fail);
            singleBits(V0);
            strF0(V0, d);  // ps0 before ps1 is read, as psq_load writes it
            if (wb) {
                g.movx(X9, 0x3FF0000000000000ull);
                strX1(X9, d);
            } else {
                g.addi(X26, X26, 4);
                load(4, false, fail);
                g.subi(X26, X26, 4);
                singleBits(V0);
                strF1(V0, d);
            }
        } else {
            g.tbnz(X11, 2, quant);
            ldrF0(V0, d);
            g.fcvtsd(V0, V0);
            g.fmovToW(X27, V0);
            store(4, fail);
            if (!wb) {
                ldrF1(V0, d);
                g.fcvtsd(V0, V0);
                g.fmovToW(X27, V0);
                g.addi(X26, X26, 4);
                store(4, fail);
                g.subi(X26, X26, 4);
            }
        }
        g.b(done);
        g.bind(quant);
        if (isLoad) psqLoadQuant(d, gqr, wb, fail);
        else psqStoreQuant(d, gqr, wb, fail);
        g.bind(done);
    }

    // Quantized psq_l (GQR load type 4 u8, 5 u16, 6 s8, 7 s16) as dequant(): the integer, sign-extended
    // for 6 and 7, converted and scaled by 2^-scale.
    void psqLoadQuant(u32 d, s64 gqr, bool wb, Emitter::Label& fail) {
        Emitter::Label& half = label();
        Emitter::Label& end = label();
        ctx(Emitter::LDRW, X11, gqr);
        g.tbnz(X11, 16, half);
        for (u32 size : {1u, 2u}) {
            if (size == 2) g.bind(half);
            for (u32 k = 0; k < (wb ? 1u : 2u); k++) {
                if (k) g.addi(X26, X26, size);
                load(size, false, fail);
                if (k) g.subi(X26, X26, size);
                Emitter::Label& noSign = label();
                ctx(Emitter::LDRW, X11, gqr);
                g.tbz(X11, 17, noSign);
                if (size == 1) g.sxtb(X27, X27);
                else g.sxth(X27, X27);
                g.bind(noSign);
                g.scvtfdw(V0, X27);
                g.ubfx(X11, X11, 24, 6);
                g.addi(X12, X28, static_cast<u32>(HOFF(psqLoad)), true);
                g.memReg(Emitter::LDRD, V1, X12, X11, UXTW, true);
                g.fmuld(V0, V0, V1);
                if (k) strF1(V0, d);
                else strF0(V0, d);
            }
            if (wb) {
                g.movx(X9, 0x3FF0000000000000ull);
                strX1(X9, d);
            }
            if (size == 1) g.b(end);
        }
        g.bind(end);
    }

    // Quantized psq_st (GQR store type 4-7) as quant(): scaled by 2^scale, clamped (x < lo ? lo :
    // x > hi ? hi : x, so a NaN stays one) and truncated; ps0 first, then ps1 unless wb.
    void psqStoreQuant(u32 d, s64 gqr, bool wb, Emitter::Label& fail) {
        Emitter::Label* type[4] = {&label(), &label(), &label(), &label()};
        Emitter::Label& end = label();
        ctx(Emitter::LDRW, X11, gqr);
        andI(X11, X11, 3);
        g.cmpi(X11, 1);
        g.bcond(EQ, *type[1]);
        g.cmpi(X11, 2);
        g.bcond(EQ, *type[2]);
        g.cmpi(X11, 3);
        g.bcond(EQ, *type[3]);
        for (u32 t = 0; t < 4; t++) {
            if (t) g.bind(*type[t]);
            const u32 size = (t & 1) ? 2 : 1;
            for (u32 k = 0; k < (wb ? 1u : 2u); k++) {
                if (k) ldrF1(V0, d);
                else ldrF0(V0, d);
                ctx(Emitter::LDRW, X11, gqr);
                g.ubfx(X11, X11, 8, 6);
                g.addi(X12, X28, static_cast<u32>(HOFF(psqStore)), true);
                g.memReg(Emitter::LDRD, V1, X12, X11, UXTW, true);
                g.fmuld(V0, V0, V1);
                g.mem(Emitter::LDRD, V2, X28, HOFF(quantLo) + 8 * t);
                g.fcmpd(V0, V2);
                g.fcseld(V0, V2, V0, MI);  // x < lo (ordered)
                g.mem(Emitter::LDRD, V3, X28, HOFF(quantHi) + 8 * t);
                g.fcmpd(V0, V3);
                g.fcseld(V0, V3, V0, GT);  // x > hi (ordered)
                g.fcvtzswd(X27, V0);
                if (k) g.addi(X26, X26, size);
                store(size, fail);
                if (k) g.subi(X26, X26, size);
            }
            if (t < 3) g.b(end);
        }
        g.bind(end);
    }

    bool emitPsq(u32 w, Emitter::Label& fail) {
        const u32 op = w >> 26;
        const u32 d = (w >> 21) & 31, a = (w >> 16) & 31;
        const bool upd = op == 57 || op == 61, isLoad = op <= 57;
        if (upd && a == 0) return false;
        s32 offs = static_cast<s32>(w & 0xFFF);
        if (offs & 0x800) offs -= 0x1000;
        eaD(a, offs);
        psqCore(isLoad, d, (w >> 12) & 7, (w >> 15) & 1, fail);
        if (upd) strG(X26, a);
        return true;
    }

    // The FMA kinds' chosen sequences (JitEmitter::fma); false when the interpreter keeps that one.
    int fmaVariant(int cls, FmaKind k) const { return J.fma[cls][k]; }

    // op 59 (single) / op 63 (double) arithmetic.
    bool emitFpArith(u32 w, u32 pc, Emitter::Label& fail) {
        const u32 op = w >> 26;
        const u32 d = (w >> 21) & 31, a = (w >> 16) & 31, b = (w >> 11) & 31, c = (w >> 6) & 31;
        const u32 xo5 = (w >> 1) & 31, xo = (w >> 1) & 0x3FF;
        const bool single = op == 59;
        auto finish = [&] {
            if (single) {
                roundScalar(V0);
                strF0(V0, d);
                strF1(V0, d);
            } else {
                strF0(V0, d);
            }
            return true;
        };
        switch (xo5) {
        case 21: ldrF0(V0, a); ldrF0(V1, b); g.faddd(V0, V0, V1); return finish();
        case 20: ldrF0(V0, a); ldrF0(V1, b); g.fsubd(V0, V0, V1); return finish();
        case 25: ldrF0(V0, a); ldrF0(V1, c); g.fmuld(V0, V0, V1); return finish();
        case 18: ldrF0(V0, a); ldrF0(V1, b); g.fdivd(V0, V0, V1); return finish();
        case 24:  // fres (single only): to_single(1 / b) into both halves
            if (!single) return false;
            g.mem(Emitter::LDRD, V0, X28, HOFF(one2));
            ldrF0(V1, b);
            g.fdivd(V0, V0, V1);
            return finish();
        case 29: case 28: case 31: case 30: {
            const FmaKind k = xo5 == 29 ? FMADD : xo5 == 28 ? FMSUB : xo5 == 31 ? FNMADD : FNMSUB;
            const int v = fmaVariant(single ? 1 : 0, k);
            if (v == kNoVariant) return false;
            ldrF0(V1, a);
            ldrF0(V2, c);
            ldrF0(V3, b);
            emitFma(g, k, v, false, V0, V1, V2, V3);
            return finish();
        }
        case 23: {  // fsel (double only): a >= 0 ? c : b
            if (single) return false;
            ldrF0(V0, a);
            ldrF0(V1, c);
            ldrF0(V2, b);
            g.fcmpd0(V0);
            g.fcseld(V0, V1, V2, GE);
            strF0(V0, d);
            return true;
        }
        case 26:  // frsqrte (double only): 1 / sqrt(b)
            if (single) return false;
            ldrF0(V1, b);
            g.fsqrtd(V1, V1);
            g.mem(Emitter::LDRD, V0, X28, HOFF(one2));
            g.fdivd(V0, V0, V1);
            strF0(V0, d);
            return true;
        default: break;
        }
        if (single) return false;
        switch (xo) {
        case 14: case 15: {  // fctiw / fctiwz: saturating (fcvtzs), NaN -> INT_MIN, low word of the bits
            Emitter::Label& num = label();
            ldrF0(V0, b);
            if (xo == 14) g.frintid(V1, V0);  // nearbyint in the current rounding mode
            g.fcvtzswd(X9, xo == 14 ? V1 : V0);
            g.fcmpd(V0, V0);
            g.bcond(VC, num);
            g.movw(X9, 0x80000000u);
            g.bind(num);
            g.movx(X10, 0xFFF8000000000000ull);
            g.orr(X9, X10, X9, true);
            strX0(X9, d);
            return true;
        }
        case 72: ldrX0(X9, b); strX0(X9, d); return true;                                       // fmr
        case 40: ldrX0(X9, b); eorI(X9, X9, 0x8000000000000000ull, true); strX0(X9, d); return true;  // fneg
        case 264: ldrX0(X9, b); andI(X9, X9, 0x7FFFFFFFFFFFFFFFull, true); strX0(X9, d); return true;  // fabs
        case 136: ldrX0(X9, b); orrI(X9, X9, 0x8000000000000000ull, true); strX0(X9, d); return true;  // fnabs
        case 12: ldrF0(V0, b); roundScalar(V0); strF0(V0, d); return true;  // frsp
        case 0: case 32:  // fcmpu / fcmpo
            ldrF0(V0, a);
            ldrF0(V1, b);
            g.fcmpd(V0, V1);
            crFromFcmp(d >> 2);
            return true;
        default: (void)pc; (void)fail; return false;
        }
    }

    // op 4: paired-single arithmetic, moves and the indexed psq forms.
    bool emitPs(u32 w, Emitter::Label& fail) {
        const u32 d = (w >> 21) & 31, a = (w >> 16) & 31, b = (w >> 11) & 31, c = (w >> 6) & 31;
        const u32 xo5 = (w >> 1) & 31, xo = (w >> 1) & 0x3FF, x6 = (w >> 1) & 0x3F;
        if (x6 == 6 || x6 == 38 || x6 == 7 || x6 == 39) {  // psq_lx, psq_lux, psq_stx, psq_stux
            const bool upd = x6 == 38 || x6 == 39;
            if (upd && a == 0) return false;
            eaX(a, b);
            psqCore(x6 == 6 || x6 == 38, d, (w >> 7) & 7, (w >> 10) & 1, fail);
            if (upd) strG(X26, a);
            return true;
        }
        auto out = [&] {
            roundPacked(V0);
            strFP(V0, d);
            return true;
        };
        switch (xo5) {
        case 21: ldrFP(V0, a); ldrFP(V1, b); g.fadd2d(V0, V0, V1); return out();
        case 20: ldrFP(V0, a); ldrFP(V1, b); g.fsub2d(V0, V0, V1); return out();
        case 18: ldrFP(V0, a); ldrFP(V1, b); g.fdiv2d(V0, V0, V1); return out();
        case 25: ldrFP(V0, a); ldrFP(V1, c); g.fmul2d(V0, V0, V1); return out();
        case 29: case 28: case 31: case 30: {
            const FmaKind k = xo5 == 29 ? FMADD : xo5 == 28 ? FMSUB : xo5 == 31 ? FNMADD : FNMSUB;
            const int v = fmaVariant(2, k);
            if (v == kNoVariant) return false;
            ldrFP(V1, a);
            ldrFP(V2, c);
            ldrFP(V3, b);
            emitFma(g, k, v, true, V0, V1, V2, V3);
            return out();
        }
        case 12: case 13:  // ps_muls0 / ps_muls1
            ldrFP(V0, a);
            ldrFP(V1, c);
            g.dup2d(V1, V1, xo5 & 1);
            g.fmul2d(V0, V0, V1);
            return out();
        case 14: case 15: {  // ps_madds0 / ps_madds1
            const int v = fmaVariant(xo5 == 14 ? 3 : 4, FMADD);
            if (v == kNoVariant) return false;
            ldrFP(V1, a);
            ldrFP(V2, c);
            g.dup2d(V2, V2, xo5 & 1);
            ldrFP(V3, b);
            emitFma(g, FMADD, v, true, V0, V1, V2, V3);
            return out();
        }
        case 10: case 11:  // ps_sum0 / ps_sum1: to_single(a.ps0 + b.ps1), the other half from c
            ldrF0(V0, a);
            ldrF1(V1, b);
            g.faddd(V0, V0, V1);
            roundScalar(V0);
            if (xo5 == 10) {
                ldrX1(X9, c);
                strF0(V0, d);
                strX1(X9, d);
            } else {
                ldrX0(X9, c);
                strX0(X9, d);
                strF1(V0, d);
            }
            return true;
        case 23:  // ps_sel: per half a >= 0 ? c : b
            ldrFP(V0, a);
            ldrFP(V1, c);
            ldrFP(V2, b);
            g.fcmpd0(V0);
            g.fcseld(V3, V1, V2, GE);
            g.dup2d(V0, V0, 1);
            g.dup2d(V1, V1, 1);
            g.dup2d(V2, V2, 1);
            g.fcmpd0(V0);
            g.fcseld(V5, V1, V2, GE);
            strF0(V3, d);
            strF1(V5, d);
            return true;
        case 24:  // ps_res: fres per half
            g.mem(Emitter::LDRQ, V0, X28, HOFF(one2));
            ldrFP(V1, b);
            g.fdiv2d(V0, V0, V1);
            return out();
        case 26:  // ps_rsqrte: to_single(1 / sqrt) per half
            ldrFP(V1, b);
            g.fsqrt2d(V1, V1);
            g.mem(Emitter::LDRQ, V0, X28, HOFF(one2));
            g.fdiv2d(V0, V0, V1);
            return out();
        default: break;
        }
        switch (xo) {
        case 528: case 560: case 592: case 624:  // ps_merge00/01/10/11
            if (xo == 528 || xo == 560) ldrX0(X9, a);
            else ldrX1(X9, a);
            if (xo == 528 || xo == 592) ldrX0(X10, b);
            else ldrX1(X10, b);
            strX0(X9, d);
            strX1(X10, d);
            return true;
        case 72: ldrX0(X9, b); ldrX1(X10, b); strX0(X9, d); strX1(X10, d); return true;  // ps_mr
        case 40: case 264: case 136:  // ps_neg, ps_abs, ps_nabs
            ldrX0(X9, b);
            ldrX1(X10, b);
            for (Reg r : {X9, X10}) {
                if (xo == 40) eorI(r, r, 0x8000000000000000ull, true);
                else if (xo == 264) andI(r, r, 0x7FFFFFFFFFFFFFFFull, true);
                else orrI(r, r, 0x8000000000000000ull, true);
            }
            strX0(X9, d);
            strX1(X10, d);
            return true;
        case 0: case 32: case 64: case 96:  // ps_cmpu0, ps_cmpo0, ps_cmpu1, ps_cmpo1
            if (xo >= 64) ldrF1(V0, a), ldrF1(V1, b);
            else ldrF0(V0, a), ldrF0(V1, b);
            g.fcmpd(V0, V1);
            crFromFcmp(d >> 2);
            return true;
        default: return false;
        }
    }

    // Emits instruction w at pc natively; false (nothing emitted) when unsupported. `ends` is set for
    // native control flow (which writes c.pc itself).
    bool emit(u32 w, u32 pc, Emitter::Label& fail, bool& ends) {
        prevLiveField = liveField;
        liveField = -1;
        const u32 op = w >> 26;
        const u32 d = (w >> 21) & 31, a = (w >> 16) & 31, b = (w >> 11) & 31;
        const u32 rc5 = (w >> 6) & 31, me = (w >> 1) & 31;
        const u32 imm = w & 0xFFFF;
        const s32 simm = static_cast<s16>(imm);
        const bool rc = w & 1;
        ends = false;
        switch (op) {
        case 14:  // addi
            if (a) ldrG(X0, a), addImm(X0, X0, simm);
            else g.movw(X0, static_cast<u32>(simm));
            strG(X0, d);
            return true;
        case 15:  // addis
            if (a) ldrG(X0, a), addImm(X0, X0, static_cast<s32>(static_cast<u32>(simm) << 16));
            else g.movw(X0, static_cast<u32>(simm) << 16);
            strG(X0, d);
            return true;
        case 12: case 13:  // addic(.)
            ldrG(X0, a);
            g.movw(X1, static_cast<u32>(simm));
            g.adds(X0, X0, X1);
            caFromC();
            strG(X0, d);
            if (op == 13) record(X0);
            return true;
        case 8:  // subfic: simm - rA, CA = no borrow
            ldrG(X1, a);
            g.movw(X0, static_cast<u32>(simm));
            g.subs(X0, X0, X1);
            caFromC();
            strG(X0, d);
            return true;
        case 7:  // mulli
            ldrG(X0, a);
            g.movw(X1, static_cast<u32>(simm));
            g.mul(X0, X0, X1);
            strG(X0, d);
            return true;
        case 11:  // cmpi
            ldrG(X0, a);
            if (simm >= 0 && simm < 4096) g.cmpi(X0, static_cast<u32>(simm));
            else if (simm < 0 && simm > -4096) g.cmni(X0, static_cast<u32>(-simm));
            else g.movw(X1, static_cast<u32>(simm)), g.cmp(X0, X1);
            crFromFlags(d >> 2, true);
            return true;
        case 10:  // cmpli
            ldrG(X0, a);
            if (imm < 4096) g.cmpi(X0, imm);
            else g.movw(X1, imm), g.cmp(X0, X1);
            crFromFlags(d >> 2, false);
            return true;
        case 24: case 25: case 26: case 27: case 28: case 29: {  // ori oris xori xoris andi. andis.
            const u32 v = (op & 1) ? imm << 16 : imm;
            ldrG(X0, d);
            if (v != 0 || op >= 28) {
                bool done = false;
                if (op <= 25) done = v == 0 || g.orri(X0, X0, v);
                else if (op <= 27) done = v == 0 || g.eori(X0, X0, v);
                else if (v == 0) g.movw(X0, 0), done = true;
                else done = g.andi(X0, X0, v);
                if (!done) {
                    g.movw(X1, v);
                    if (op <= 25) g.orr(X0, X0, X1);
                    else if (op <= 27) g.eor(X0, X0, X1);
                    else g.andr(X0, X0, X1);
                }
            }
            strG(X0, a);
            if (op >= 28) record(X0);
            return true;
        }
        case 21: case 20: case 23: {  // rlwinm, rlwimi, rlwnm
            const u32 m = mask32(rc5, me);
            ldrG(X0, d);
            if (op == 23) {
                ldrG(X1, b);
                g.neg(X1, X1);
                g.rorv(X0, X0, X1);  // rotate left by rB & 31
            } else if (b) {
                g.rori(X0, X0, 32 - b);
            }
            if (m != 0xFFFFFFFFu) andI(X0, X0, m);
            if (op == 20) {
                ldrG(X1, a);
                if (m != 0xFFFFFFFFu) {
                    andI(X1, X1, ~m);
                    g.orr(X0, X0, X1);
                }
            }
            strG(X0, a);
            if (rc) record(X0);
            return true;
        }
        case 32: case 33: case 34: case 35: case 40: case 41: case 42: case 43: {  // loads
            if ((op & 1) && (a == 0 || a == d)) return false;
            eaD(a, simm);
            load(op <= 33 ? 4 : op <= 35 ? 1 : 2, op >= 42, fail);
            strG(X27, d);
            if (op & 1) strG(X26, a);
            return true;
        }
        case 36: case 37: case 38: case 39: case 44: case 45: {  // stores
            if ((op & 1) && a == 0) return false;
            eaD(a, simm);
            ldrG(X27, d);
            store(op <= 37 ? 4 : op <= 39 ? 1 : 2, fail);
            if (op & 1) strG(X26, a);
            return true;
        }
        case 17:  // sc: the system call exception as Interpreter::exception takes it
            ctx(Emitter::LDRW, X0, off.msr);
            andI(X1, X0, 0x87C0FFFFu);
            ctx(Emitter::STRW, X1, off.srr1);
            g.movw(X1, ~(CpuContext::MSR_EE | 0x4000u | 0x2000u | 0x0800u | 0x0100u | 0x0030u | 0x0004u));
            g.andr(X0, X0, X1);
            ctx(Emitter::STRW, X0, off.msr);
            g.movw(X1, pc + 4);
            ctx(Emitter::STRW, X1, off.srr0);
            exitStatic(0x80000C00u, pc);
            ends = true;
            return true;
        case 18: {  // b, bl
            s32 li = static_cast<s32>(w & 0x03FFFFFC);
            if (li & 0x02000000) li -= 0x04000000;
            const u32 target = (w & 2) ? static_cast<u32>(li) : pc + static_cast<u32>(li);
            if (w & 1) {
                g.movw(X0, pc + 4);
                ctx(Emitter::STRW, X0, off.lr);
            }
            exitStatic(target, pc);
            ends = true;
            return true;
        }
        case 16: {  // bc
            s32 bd = static_cast<s32>(w & 0xFFFC);
            if (bd & 0x8000) bd -= 0x10000;
            const u32 target = (w & 2) ? static_cast<u32>(bd) : pc + static_cast<u32>(bd);
            Emitter::Label& notTaken = label();
            if (!fusedCond(d, a, true, notTaken)) branchCond(d, a, true, notTaken);
            if (w & 1) {
                g.movw(X0, pc + 4);
                ctx(Emitter::STRW, X0, off.lr);
            }
            exitStatic(target, pc);
            g.bind(notTaken);
            exitStatic(pc + 4, pc);
            ends = true;
            return true;
        }
        case 19: {
            const u32 xo = (w >> 1) & 0x3FF;
            switch (xo) {
            case 257: case 129: case 449: case 417: case 193: case 289: case 225: case 33:
                crLogic(xo, d, a, b);
                return true;
            case 0:  // mcrf
                ldrCrf(X0, a >> 2);
                strCrf(X0, d >> 2);
                return true;
            case 150:  // isync
                exitStatic(pc + 4, pc);
                ends = true;
                return true;
            case 50:  // rfi
                ctx(Emitter::LDRW, X0, off.srr1);
                ctx(Emitter::STRW, X0, off.msr);
                ctx(Emitter::LDRW, X9, off.srr0);
                andI(X9, X9, ~3u);
                ctx(Emitter::STRW, X9, off.pc);
                exitDynamic(pc);
                ends = true;
                return true;
            default: break;
            }
            if (xo != 16 && xo != 528) return false;
            Emitter::Label& notTaken = label();
            const bool fused = fusedCond(d, a, xo == 16, notTaken);
            ctx(Emitter::LDRW, X15, xo == 16 ? off.lr : off.ctr);  // the target, read before LR changes
            andI(X15, X15, ~3u);
            if (!fused) branchCond(d, a, xo == 16, notTaken);
            if (w & 1) {
                g.movw(X0, pc + 4);
                ctx(Emitter::STRW, X0, off.lr);
            }
            g.mov(X9, X15);
            ctx(Emitter::STRW, X9, off.pc);
            exitDynamic(pc);
            g.bind(notTaken);
            exitStatic(pc + 4, pc);
            ends = true;
            return true;
        }
        case 31: return emit31(w, pc, fail, ends);
        case 46: multiWord(d, a, simm, false, w, pc, fail); return true;  // lmw
        case 47: multiWord(d, a, simm, true, w, pc, fail); return true;   // stmw
        case 48: case 49: case 50: case 51: case 52: case 53: case 54: case 55: return emitFpMem(w, fail);
        case 56: case 57: case 60: case 61: return emitPsq(w, fail);
        case 59: case 63: return emitFpArith(w, pc, fail);
        case 4: return emitPs(w, fail);
        default: return false;
        }
    }

    bool emit31(u32 w, u32 pc, Emitter::Label& fail, bool& ends) {
        const u32 d = (w >> 21) & 31, a = (w >> 16) & 31, b = (w >> 11) & 31;
        const u32 xo = (w >> 1) & 0x3FF, xo9 = (w >> 1) & 0x1FF;
        const bool rc = w & 1;
        // XO-form arithmetic (OE ignored, as in the interpreter): a + src2 + carry-in with CA out.
        auto addCarry = [&](bool notA, int src2 /*0 rB, 1 zero, 2 all ones*/, int cin /*0, 1, 2 = CA*/) {
            ldrG(X0, a);
            if (notA) g.mvn(X0, X0);
            if (src2 == 0) ldrG(X1, b);
            else g.movw(X1, src2 == 1 ? 0u : 0xFFFFFFFFu);
            if (cin == 2) {
                cFromCa();
                g.adcs(X0, X0, X1);
            } else if (cin == 1) {
                g.cmpi(X1, 0);  // sets C: x - 0 never borrows
                g.adcs(X0, X0, X1);
            } else {
                g.adds(X0, X0, X1);
            }
            caFromC();
            strG(X0, d);
            if (rc) record(X0);
        };
        switch (xo9) {
        case 266: ldrG(X0, a); ldrG(X1, b); g.add(X0, X0, X1); strG(X0, d); if (rc) record(X0); return true;
        case 40: ldrG(X0, b); ldrG(X1, a); g.sub(X0, X0, X1); strG(X0, d); if (rc) record(X0); return true;
        case 104: ldrG(X0, a); g.neg(X0, X0); strG(X0, d); if (rc) record(X0); return true;
        case 235: ldrG(X0, a); ldrG(X1, b); g.mul(X0, X0, X1); strG(X0, d); if (rc) record(X0); return true;
        case 75: ldrG(X0, a); ldrG(X1, b); g.smull(X0, X0, X1); g.lsri(X0, X0, 32, true); strG(X0, d); if (rc) record(X0); return true;
        case 11: ldrG(X0, a); ldrG(X1, b); g.umull(X0, X0, X1); g.lsri(X0, X0, 32, true); strG(X0, d); if (rc) record(X0); return true;
        case 10: addCarry(false, 0, 0); return true;
        case 138: addCarry(false, 0, 2); return true;
        case 202: addCarry(false, 1, 2); return true;
        case 234: addCarry(false, 2, 2); return true;
        case 8: addCarry(true, 0, 1); return true;
        case 136: addCarry(true, 0, 2); return true;
        case 200: addCarry(true, 1, 2); return true;
        case 232: addCarry(true, 2, 2); return true;
        case 459:  // divwu: udiv gives 0 for / 0, as divwu()
            ldrG(X0, a);
            ldrG(X1, b);
            g.udiv(X0, X0, X1);
            strG(X0, d);
            if (rc) record(X0);
            return true;
        case 491: {  // divw: / 0 and INT_MIN / -1 give (a < 0 ? -1 : 0), as divw()
            Emitter::Label& special = label();
            Emitter::Label& done = label();
            ldrG(X0, a);
            ldrG(X1, b);
            g.cbz(X1, special);
            g.cmni(X1, 1);
            g.bcond(NE, done);
            g.movw(X2, 0x80000000u);
            g.cmp(X0, X2);
            g.bcond(NE, done);
            g.bind(special);
            g.asri(X2, X0, 31);
            Emitter::Label& out = label();
            g.b(out);
            g.bind(done);
            g.sdiv(X2, X0, X1);
            g.bind(out);
            strG(X2, d);
            if (rc) record(X2);
            return true;
        }
        default: break;
        }
        const u32 s = d;
        auto logic = [&](auto&& fn) {
            ldrG(X0, s);
            ldrG(X1, b);
            fn();
            strG(X0, a);
            if (rc) record(X0);
            return true;
        };
        switch (xo) {
        case 28: return logic([&] { g.andr(X0, X0, X1); });
        case 60: return logic([&] { g.bic(X0, X0, X1); });
        case 444: return logic([&] { g.orr(X0, X0, X1); });
        case 412: return logic([&] { g.orn(X0, X0, X1); });
        case 316: return logic([&] { g.eor(X0, X0, X1); });
        case 476: return logic([&] { g.andr(X0, X0, X1); g.mvn(X0, X0); });
        case 124: return logic([&] { g.orr(X0, X0, X1); g.mvn(X0, X0); });
        case 284: return logic([&] { g.eon(X0, X0, X1); });
        case 24: case 536:  // slw, srw: shifts of 32 and more give 0
            return logic([&] {
                if (xo == 24) g.lslv(X0, X0, X1);
                else g.lsrv(X0, X0, X1);
                g.tsti(X1, 0x20);
                g.csel(X0, ZR, X0, NE);
            });
        case 26: ldrG(X0, s); g.clz(X0, X0); strG(X0, a); if (rc) record(X0); return true;     // cntlzw
        case 954: ldrG(X0, s); g.sxtb(X0, X0); strG(X0, a); if (rc) record(X0); return true;   // extsb
        case 922: ldrG(X0, s); g.sxth(X0, X0); strG(X0, a); if (rc) record(X0); return true;   // extsh
        case 824: {  // srawi
            const u32 sh = b;
            ldrG(X0, s);
            if (sh == 0) {
                setCa(ZR);
            } else {
                // CA = negative && any 1 bits shifted out
                andI(X1, X0, (1u << sh) - 1);
                g.cmpi(X1, 0);
                g.cset(X1, NE);
                g.lsri(X2, X0, 31);
                g.andr(X1, X1, X2);
                setCa(X1);
                g.asri(X0, X0, sh);
            }
            strG(X0, a);
            if (rc) record(X0);
            return true;
        }
        case 792: {  // sraw: by rB & 63; 32 and more fill with the sign
            Emitter::Label& big = label();
            Emitter::Label& out = label();
            ldrG(X0, s);
            ldrG(X1, b);
            g.lsri(X3, X0, 31);  // sign
            g.tbnz(X1, 5, big);
            g.movw(X2, 0xFFFFFFFFu);
            g.lslv(X2, X2, X1);
            g.bic(X2, X0, X2);  // the bits shifted out
            g.cmpi(X2, 0);
            g.cset(X2, NE);
            g.andr(X3, X3, X2);
            g.asrv(X0, X0, X1);
            g.b(out);
            g.bind(big);
            g.asri(X0, X0, 31);
            g.bind(out);
            setCa(X3);
            strG(X0, a);
            if (rc) record(X0);
            return true;
        }
        case 0: case 32:  // cmp, cmpl
            ldrG(X0, a);
            ldrG(X1, b);
            g.cmp(X0, X1);
            crFromFlags(d >> 2, xo == 0);
            return true;
        case 19: {  // mfcr: the fields' nibbles packed, field 0 on top
            ctx(Emitter::LDRX, X0, off.cr);
            g.rev(X0, X0, true);  // field 0 in the top byte
            g.orr(X0, X0, X0, true, LSR, 4);  // each even byte: its field and the next one's above it
            andI(X0, X0, 0x00FF00FF00FF00FFull, true);
            g.orr(X0, X0, X0, true, LSR, 8);
            andI(X0, X0, 0x0000FFFF0000FFFFull, true);
            g.orr(X0, X0, X0, true, LSR, 16);
            strG(X0, d);
            return true;
        }
        case 83: ctx(Emitter::LDRW, X0, off.msr); strG(X0, d); return true;  // mfmsr
        case 146:  // mtmsr: leaves the block so the next block's FP check sees the new value
            ldrG(X0, s);
            ctx(Emitter::STRW, X0, off.msr);
            exitStatic(pc + 4, pc);
            ends = true;
            return true;
        case 144: {  // mtcrf
            const u32 crm = (w >> 12) & 0xFF;
            ldrG(X0, s);
            for (u32 i = 0; i < 8; i++) {
                if (!(crm & (0x80u >> i))) continue;
                g.ubfx(X1, X0, 28 - i * 4, 4);
                strCrf(X1, i);
            }
            return true;
        }
        case 595: ctx(Emitter::LDRW, X0, sr(a & 15)); strG(X0, d); return true;  // mfsr
        case 86: case 54: case 278: case 246: case 470: case 854: case 598:  // dcbf dcbst dcbt dcbtst dcbi eieio sync
            return true;
        case 339: case 467: {  // mfspr / mtspr
            const u32 spr = ((w >> 16) & 31) | (((w >> 11) & 31) << 5);
            if (spr == 22 || spr == 268 || spr == 269 || spr == 284 || spr == 285) return false;  // decrementer, timebase
            const s64 t = spr == 8 ? off.lr : spr == 9 ? off.ctr : spr == 1 ? off.xer : (spr >= 912 && spr <= 919) ? off.gqr + 4 * (spr - 912)
                          : spr == 26 ? off.srr0 : spr == 27 ? off.srr1 : off.spr + 4 * (spr & 1023);
            if (xo == 339) {
                ctx(Emitter::LDRW, X0, t);
                strG(X0, d);
            } else {
                ldrG(X0, s);
                ctx(Emitter::STRW, X0, t);
            }
            return true;
        }
        case 23: case 55: case 87: case 119: case 279: case 311: case 343: case 375: {  // indexed loads
            const bool upd = xo & 32;
            if (upd && (a == 0 || a == d)) return false;
            eaX(a, b);
            load(xo <= 55 ? 4 : xo <= 119 ? 1 : 2, xo >= 343, fail);
            strG(X27, d);
            if (upd) strG(X26, a);
            return true;
        }
        case 534: case 790:  // lwbrx, lhbrx
            eaX(a, b);
            load(xo == 534 ? 4 : 2, false, fail, true);
            strG(X27, d);
            return true;
        case 662: case 918:  // stwbrx, sthbrx
            eaX(a, b);
            ldrG(X27, s);
            store(xo == 662 ? 4 : 2, fail, true);
            return true;
        case 535: case 567: case 599: case 631: case 663: case 695: case 727: case 759: case 983: {  // FP indexed
            const bool upd = (xo & 32) && xo != 983;
            if (upd && a == 0) return false;
            eaX(a, b);
            fpMemOp(xo == 983 ? 4 : xo <= 567 ? 0 : xo <= 631 ? 1 : xo <= 695 ? 2 : 3, d, fail);
            if (upd) strG(X26, a);
            return true;
        }
        case 151: case 183: case 215: case 247: case 407: case 439: {  // indexed stores
            const bool upd = xo & 32;
            if (upd && a == 0) return false;
            eaX(a, b);
            ldrG(X27, s);
            store(xo <= 183 ? 4 : xo <= 247 ? 1 : 2, fail);
            if (upd) strG(X26, a);
            return true;
        }
        case 1014: dcbz(a, b, w, pc, fail); return true;
        default: return false;
        }
    }
    s64 sr(u32 i) const { return srOff + 4 * i; }
    s64 srOff = 0;

    JitEmitter& J;
    Emitter& g;
    const Offsets& off;
    Interpreter& interp;
};

}  // namespace

// ------------------------------------------------------------------ Jit
Jit::Jit(CpuContext& ctx, Interpreter& interp) : c(ctx), mInterp(interp), mEmit(std::make_unique<JitEmitter>()) {
    JitEmitter& J = *mEmit;
    std::string how, why;
    if (!jitAcquireCode(JitEmitter::codeSize(), J.code, how, why)) {
        J.why = why;
        setJitStatus("INTERP: " + why);
        std::fprintf(stderr, "[jit] arm64 JIT unavailable: %s; using the interpreter\n", why.c_str());
        return;
    }
    J.how = how;
    J.e.init(J.code.rw, J.code.rx, J.code.size);
    J.helpers.interp = &mInterp;
    mDirect.assign(kDirectSize / 4, nullptr);
    auto base = reinterpret_cast<const u8*>(&c);
    auto at = [base](const void* p) { return static_cast<s64>(static_cast<const u8*>(p) - base); };
    J.off.gpr = at(&c.gpr[0]);
    J.off.cr = at(&c.crf[0]);
    J.off.lr = at(&c.lr);
    J.off.ctr = at(&c.ctr);
    J.off.xer = at(&c.xer);
    J.off.fpscr = at(&c.fpscr);
    J.off.gqr = at(&c.gqr[0]);
    J.off.msr = at(&c.msr);
    J.off.spr = at(&c.spr[0]);
    J.off.pc = at(&c.pc);
    J.off.srr0 = at(&c.srr0);
    J.off.srr1 = at(&c.srr1);
    J.off.insns = at(&c.insns);
    J.off.fault = at(&c.jitFault);
    J.off.linkUntil = at(&c.linkUntil);
    J.off.fpr = at(&c.fpr[0]);
    {
        Block probe;
        J.linkEntryOff = reinterpret_cast<const u8*>(&probe.linkEntry) - reinterpret_cast<const u8*>(&probe);
    }
    emitThunks();
    probeFma();
    J.ok = true;
    setJitStatus("JIT (arm64, " + how + ")" + J.fmaReport);
}

Jit::~Jit() = default;

bool Jit::usable() const { return mEmit && mEmit->ok; }

// The entry and exits every block shares (one copy at the start of the code space).
void Jit::emitThunks() {
    JitEmitter& J = *mEmit;
    Emitter& e = J.e;
    e.setSize(0);
    J.beginWrite();
    const Offsets& o = J.off;
    mEnter = reinterpret_cast<EnterFn>(reinterpret_cast<std::uintptr_t>(e.here()));
    e.stpPre(X29, X30, SP, -96);
    e.movsp(X29, SP);
    e.stp(X19, X20, SP, 16);
    e.stp(X21, X22, SP, 32);
    e.stp(X23, X24, SP, 48);
    e.stp(X25, X26, SP, 64);
    e.stp(X27, X28, SP, 80);
    e.mov(X19, X0, true);
    e.movx(X20, reinterpret_cast<u64>(c.mem.regionBases()));
    e.movx(X21, reinterpret_cast<u64>(c.mem.regionSizes()));
    e.movx(X23, reinterpret_cast<u64>(mDirect.data()));
    e.movx(X24, reinterpret_cast<u64>(c.mem.regionBases()[8]));
    e.movw(X25, c.mem.regionSizes()[8]);
    e.movx(X28, reinterpret_cast<u64>(&J.helpers));
    e.mem(Emitter::LDRX, X9, X19, o.linkUntil);
    e.mem(Emitter::LDRX, X10, X19, o.insns);
    e.sub(X22, X9, X10, true);
    e.br(X1);
    Emitter::Label common;
    e.align(16);
    mExit0 = e.here();
    e.movw(X0, 0);
    e.bind(common);
    e.mem(Emitter::LDRX, X9, X19, o.linkUntil);
    e.sub(X9, X9, X22, true);
    e.mem(Emitter::STRX, X9, X19, o.insns);
    e.ldp(X19, X20, SP, 16);
    e.ldp(X21, X22, SP, 32);
    e.ldp(X23, X24, SP, 48);
    e.ldp(X25, X26, SP, 64);
    e.ldp(X27, X28, SP, 80);
    e.ldpPost(X29, X30, SP, 96);
    e.ret();
    e.align(16);
    mExit1 = e.here();
    e.movw(X0, 1);
    e.b(common);
    e.align(16);
    J.thunkEnd = e.size();
    J.endWrite(e.rxBase(), e.size());
}

// Runs each FMA kind through the interpreter and through every candidate sequence (see the top).
void Jit::probeFma() {
    JitEmitter& J = *mEmit;
    // The interpreter's code is the same for every Jit of the process: probed once.
    static std::mutex lock;
    static bool probed = false;
    static int known[5][4];
    static std::string knownReport;
    std::lock_guard<std::mutex> hold(lock);
    if (probed) {
        std::memcpy(J.fma, known, sizeof known);
        J.fmaReport = knownReport;
        return;
    }
    Emitter& e = J.e;
    const std::size_t mark = e.size();
    // Inputs (a, c, b) that tell the candidates apart: the product's rounding, signed zeros, NaN
    // operand order and sign, a signalling NaN, plain values.
    const f64 qn1 = std::bit_cast<f64>(0x7FF8000000000001ull), qn2 = std::bit_cast<f64>(0xFFF8000000000002ull),
              qn3 = std::bit_cast<f64>(0x7FF8000000000003ull), sn = std::bit_cast<f64>(0x7FF0000000000004ull);
    const f64 e30 = std::ldexp(1.0, -30);
    const f64 vec[][3] = {
        {1.0 + e30, 1.0 - e30, -1.0}, {1.0 + e30, 1.0 - e30, 1.0}, {0.0, 1.0, -0.0}, {0.0, 1.0, 0.0}, {-0.0, 1.0, 0.0},
        {0.0, -1.0, -0.0}, {qn1, qn2, qn3}, {qn1, qn2, 1.0}, {1.0, qn2, qn3}, {qn1, 1.0, qn3}, {qn2, 2.0, 3.0}, {2.0, qn2, 3.0},
        {2.0, 3.0, qn2}, {sn, qn1, 1.0}, {qn1, sn, 1.0}, {qn1, 1.0, sn}, {1.5, 1e300, -1e300}, {3.25, -0.1, 7.0},
        {1e-300, 1e-300, 0.0}, {-2.5, 2.5, 6.25}, {std::numeric_limits<f64>::infinity(), 0.0, 1.0},
    };
    constexpr int kVec = sizeof(vec) / sizeof(vec[0]);
    // the interpreter, on this Jit's own context (saved and restored)
    PairedSingle saveF[4];
    std::memcpy(saveF, c.fpr, sizeof saveF);
    const u32 saveMsr = c.msr, savePc = c.pc;
    c.msr |= 0x2000u;
    auto interpRun = [&](u32 w, const f64* l0, const f64* l1, f64 out[2]) {
        c.fpr[1] = {l0[0], l1[0]};  // a
        c.fpr[2] = {l0[1], l1[1]};  // c
        c.fpr[3] = {l0[2], l1[2]};  // b
        mInterp.execForJit(w, 0x80000000u);
        out[0] = c.fpr[0].ps0, out[1] = c.fpr[0].ps1;
    };
    // one candidate as a function (in = {a0 a1 c0 c1 b0 b1}, out = {d0 d1})
    using Snip = void (*)(const f64*, f64*);
    auto build = [&](FmaKind k, int v, int cls) -> Snip {
        J.beginWrite();
        e.align(16);
        const u8* start = e.here();
        e.mem(Emitter::LDRQ, V0, X0, 0);
        e.mem(Emitter::LDRQ, V1, X0, 16);
        e.mem(Emitter::LDRQ, V2, X0, 32);
        const bool vec2 = cls >= 2;
        if (cls >= 3) e.dup2d(V1, V1, cls == 3 ? 0 : 1);
        emitFma(e, k, v, vec2, V3, V0, V1, V2);
        if (cls == 1) e.fcvtsd(V3, V3), e.fcvtds(V3, V3);
        if (vec2) e.fcvtn2s(V3, V3), e.fcvtl2d(V3, V3);
        e.mem(Emitter::STRQ, V3, X1, 0);
        e.ret();
        J.endWrite(start, e.here() - start);
        return reinterpret_cast<Snip>(reinterpret_cast<std::uintptr_t>(start));
    };
    static const char* kKind[4] = {"madd", "msub", "nmadd", "nmsub"};
    static const char* kCls[5] = {"", "s", "ps_", "ps_madds0", "ps_madds1"};
    std::string report;
    int fused = 0, unfused = 0, none = 0;
    for (int cls = 0; cls < 5; cls++) {
        for (int k = 0; k < 4; k++) {
            J.fma[cls][k] = kNoVariant;
            if (cls >= 3 && k != FMADD) continue;
            // the instruction word: frD = 0, frA = 1, frC = 2, frB = 3
            const u32 xo5 = k == FMADD ? 29 : k == FMSUB ? 28 : k == FNMADD ? 31 : 30;
            const u32 opc = cls == 0 ? 63 : cls == 1 ? 59 : 4;
            const u32 x = cls == 3 ? 14 : cls == 4 ? 15 : xo5;
            const u32 w = (opc << 26) | (0u << 21) | (1u << 16) | (3u << 11) | (2u << 6) | (x << 1);
            for (int v = 0; v < kFmaVariants && J.fma[cls][k] == kNoVariant; v++) {
                if (!fmaVariantMeaningful(static_cast<FmaKind>(k), v)) continue;
                e.setSize(mark);
                const Snip fn = build(static_cast<FmaKind>(k), v, cls);
                bool all = true;
                for (int i = 0; i < kVec && all; i++) {
                    const f64* l0 = vec[i];
                    const f64* l1 = vec[(i + 7) % kVec];
                    f64 want[2], got[2];
                    interpRun(w, l0, l1, want);
                    const f64 in[6] = {l0[0], l1[0], l0[1], l1[1], l0[2], l1[2]};
                    fn(in, got);
                    const int lanes = cls >= 2 ? 2 : 1;
                    for (int l = 0; l < lanes; l++) all = all && std::bit_cast<u64>(want[l]) == std::bit_cast<u64>(got[l]);
                    if (cls == 1) all = all && std::bit_cast<u64>(want[0]) == std::bit_cast<u64>(c.fpr[0].ps1);  // fmadds: both halves
                }
                if (all) J.fma[cls][k] = v;
            }
            const int got = J.fma[cls][k];
            if (got == kNoVariant) {
                none++;
                report += std::string(" f") + kCls[cls] + (cls >= 3 ? "" : kKind[k]);
            } else if (fmaStyle(got) == 0) {
                unfused++;
            } else {
                fused++;
            }
        }
    }
    std::memcpy(c.fpr, saveF, sizeof saveF);
    c.msr = saveMsr, c.pc = savePc;
    e.setSize(mark);
    J.fmaReport = none ? "; interpreter keeps" + report : "";
    std::memcpy(known, J.fma, sizeof known);
    knownReport = J.fmaReport;
    probed = true;
    std::fprintf(stderr, "[jit] arm64 JIT: FMA matches the interpreter: %d fused, %d unfused, %d left to it%s\n", fused, unfused, none,
                 report.c_str());
}

namespace {
void patchBranch(JitEmitter& J, const u8* site, const void* target) {
    J.beginWrite();
    J.e.patch(site, Emitter::encB(site, target));
    J.endWrite(site, 4);
}
}  // namespace

void Jit::link(u8* site, Block& target) {
    patchBranch(*mEmit, site, target.linkEntry);
    target.incoming.push_back(site);
}

void Jit::unlink(Block& blk) {
    if (blk.incoming.empty()) return;
    auto& pending = mPendingLinks[blk.start];
    for (u8* site : blk.incoming) {
        patchBranch(*mEmit, site, mExit0);
        pending.push_back(site);
    }
    blk.incoming.clear();
}

void Jit::invalidateAll() {
    mGeneration++;
    if (!usable()) return;
    JitEmitter& J = *mEmit;
    for (Block* blk : J.live) unlink(*blk);
    J.live.clear();
    for (u32 i : J.directUsed) mDirect[i] = nullptr;
    J.directUsed.clear();
    mOther.clear();
    // Code memory is reset only between runs of the dispatcher (never from inside a block).
}

void Jit::invalidateRange(u32 addr, u32 len) {
    mGeneration++;
    if (!usable()) return;
    JitEmitter& J = *mEmit;
    std::size_t keep = 0;
    for (Block* blk : J.live) {
        if (blk->start < addr + len && addr < blk->end) {
            unlink(*blk);
            const u32 s = blk->start;
            if (s - kDirectBase < kDirectSize) mDirect[(s - kDirectBase) / 4] = nullptr;
            else mOther.erase(s);
        } else {
            J.live[keep++] = blk;
        }
    }
    J.live.resize(keep);
}

Jit::Block* Jit::existing(u32 pc) const {
    if (pc - kDirectBase < kDirectSize) return mDirect[(pc - kDirectBase) / 4];
    auto it = mOther.find(pc);
    return it == mOther.end() ? nullptr : it->second;
}

void Jit::linkNewBlock(Block& blk) {
    auto waiting = mPendingLinks.find(blk.start);
    if (waiting != mPendingLinks.end()) {
        for (u8* site : waiting->second) link(site, blk);
        mPendingLinks.erase(waiting);
    }
    for (const ExitSite& e : mNewExits) {
        if (!mInterp.hooksInJit() && mInterp.isHooked(e.target)) continue;
        if (Block* t = existing(e.target)) link(e.site, *t);
        else mPendingLinks[e.target].push_back(e.site);
    }
    mNewExits.clear();
}

Jit::Block* Jit::lookup(u32 pc) {
    Block** slot = nullptr;
    if (pc - kDirectBase < kDirectSize) {
        slot = &mDirect[(pc - kDirectBase) / 4];
        if (*slot) return *slot;
    } else {
        auto it = mOther.find(pc);
        if (it != mOther.end()) return it->second;
    }
    u32 words[kMaxBlock];
    u32 n = 0;
    for (u32 a = pc; n < kMaxBlock; a += 4) {
        if ((a & 3) || !c.mem.isMapped(a, 4) || WiiMemory::isMmio(a) || (n > 0 && mInterp.isHooked(a))) break;
        words[n++] = c.mem.read32(a);
        if (isTerminator(words[n - 1])) break;
    }
    if (n == 0) return nullptr;
    Block* blk = compile(pc, words, n);
    if (!blk) return nullptr;
    if (slot) *slot = blk, mEmit->directUsed.push_back((pc - kDirectBase) / 4);
    else mOther[pc] = blk;
    mEmit->live.push_back(blk);
    linkNewBlock(*blk);
    return blk;
}

Jit::Block* Jit::compileWords(u32 pc, const u32* words, u32 count) { return compile(pc, words, count); }

u32 Jit::guestAt(const void* p) const {
    if (!usable()) return 0;
    const u8* a = static_cast<const u8*>(p);
    const u8* top = mEmit->e.rxBase();
    if (a < top || a >= top + mEmit->e.size()) return 0;
    auto it = std::upper_bound(mCodeMap.begin(), mCodeMap.end(), a, [](const u8* x, const std::pair<const u8*, u32>& e) { return x < e.first; });
    return it == mCodeMap.begin() ? 1 : std::prev(it)->second;
}

Jit::Block* Jit::compile(u32 pc, const u32* words, u32 count) {
    JitEmitter& J = *mEmit;
    Emitter& g = J.e;
    if (!J.ok) return nullptr;
    if (g.size() + 256 * 1024 > g.capacity()) {
        // Out of code space: start over (no block is running while we compile).
        std::fprintf(stderr, "[jit] code space full after %llu blocks: compiling again\n", static_cast<unsigned long long>(blocksCompiled));
        invalidateAll();
        mEntered.clear();
        mBlocks.clear();
        J.live.clear();
        mPendingLinks.clear();
        mCodeMap.clear();
        emitThunks();
    }
    J.beginWrite();
    const std::size_t startPos = g.size();

    auto blk = std::make_unique<Block>();
    blk->start = pc;
    blk->count = count;
    blk->end = pc + count * 4;
    for (u32 i = 0; i < count; i++) {
        if (isFpWord(words[i])) blk->usesFp = true;
    }

    BlockBuilder bb(J, mInterp);
    bb.blockStart = pc;
    bb.exit0 = mExit0;
    bb.gather = c.gatherFast;
    bb.srOff = static_cast<s64>(reinterpret_cast<const u8*>(&c.sr[0]) - reinterpret_cast<const u8*>(&c));
    std::vector<BlockBuilder::Site> sites;
    bb.exits = &sites;

    // Entry for linked jumps: stop when the dispatcher has work to do, or FP is unavailable.
    g.align(16);
    blk->linkEntry = g.here();
    mCodeMap.emplace_back(g.here(), pc);
    g.cmpi(X22, 0, true);
    g.bcond(LE, bb.toExit0);
    if (blk->usesFp) {
        bb.ctx(Emitter::LDRW, X9, J.off.msr);
        g.tbz(X9, 13, bb.toExit0);
    }
    blk->body = g.here();

    struct Fail {
        Emitter::Label* label;
        u32 pc, before;
    };
    std::vector<Fail> fails;
    const bool hooked = mInterp.hooksInJit() && mInterp.isHooked(pc);
    if (hooked) bb.hookPrologue(pc);
    bool ended = false;
    u32 segCount = 0;
    for (u32 i = 0; i < count && !ended; i++) {
        const u32 w = words[i];
        const u32 ipc = pc + i * 4;
        bb.curIndex = i;
        fails.push_back({&bb.label(), ipc, i});
        Emitter::Label& fail = *fails.back().label;
        bool ends = false;
        if (bb.emit(w, ipc, fail, ends)) {
            nativeInsns++;
        } else {
            fallbackInsns++;
            bb.fallbackCall(w, ipc, fail);
            ends = isTerminator(w);  // the interpreter already set c.pc
            bb.liveField = -1;
        }
        if (ends) {
            ended = true;
            segCount = i + 1;
        }
    }
    if (!ended) {
        segCount = count;
        bb.curIndex = count - 1;
        bb.exitStatic(pc + count * 4, pc + (count - 1) * 4);
    } else if (!bb.exited) {
        g.subi(X22, X22, segCount, true);
        g.b(mExit0);
    }
    blk->count = segCount;
    blk->end = pc + segCount * 4;
    for (std::size_t k = 0; k < bb.cold.size(); k++) bb.cold[k]();  // (a cold path may add more)
    for (std::size_t k = 0; k < fails.size(); k++) {
        g.bind(*fails[k].label);
        bb.curIndex = fails[k].before;
        if (k == 0 && hooked) {  // the hook has declined: the interpreter runs the function without it
            bb.interpArg();
            g.movw(X1, pc);
            bb.callHelper(HOFF(hookDeclined));
        }
        bb.setPc(fails[k].pc);
        if (fails[k].before) g.subi(X22, X22, fails[k].before, true);
        g.b(mExit1);
    }
    g.bind(bb.toExit0);
    g.b(mExit0);
    J.endWrite(g.rxBase() + startPos, g.size() - startPos);
    if (g.overflowed()) {  // (cannot happen with the room checked above; never run a cut-off block)
        g.clearOverflow();
        g.setSize(startPos);
        mCodeMap.pop_back();
        return nullptr;
    }
    mNewExits.clear();
    for (const BlockBuilder::Site& e : sites) mNewExits.push_back({const_cast<u8*>(e.site), e.target});
    blocksCompiled++;
    mBlocks.push_back(std::move(blk));
    return mBlocks.back().get();
}

}  // namespace g2c
