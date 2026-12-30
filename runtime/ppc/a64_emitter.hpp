#pragma once

// A minimal AArch64 (A64) instruction encoder for the arm64 PowerPC JIT (runtime/ppc/jit_arm64.cpp).
//
// In-tree and dependency-free on purpose: the JIT needs about a hundred instruction forms, every one
// of them encoded here from the Arm Architecture Reference Manual (DDI 0487), and checked against the
// system assembler by tools/a64_emitter_test.cpp (CTest a64-emitter on arm64 hosts).
//
// Code is written through `rw` and runs at `rx`: one mapping on Linux and macOS, two views of the
// same memory where the platform allows no writable executable pages (iOS: an RX mapping plus an RW
// alias). Every address the code itself sees (branch targets, labels) is an rx address.

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <vector>

namespace g2c::a64 {

using u8 = std::uint8_t;
using u32 = std::uint32_t;
using u64 = std::uint64_t;
using s32 = std::int32_t;
using s64 = std::int64_t;

// General-purpose register numbers; 31 is the zero register (WZR/XZR) in data processing and SP as a
// base address and in ADD/SUB (immediate).
enum Reg : u32 {
    X0 = 0, X1, X2, X3, X4, X5, X6, X7, X8, X9, X10, X11, X12, X13, X14, X15, X16, X17, X18,
    X19, X20, X21, X22, X23, X24, X25, X26, X27, X28, X29, X30, ZR = 31, SP = 31
};
// SIMD/FP register numbers (V0-V31: D, S or Q views by instruction).
enum VReg : u32 {
    V0 = 0, V1, V2, V3, V4, V5, V6, V7, V8, V9, V10, V11, V12, V13, V14, V15, V16, V17, V18, V19, V20,
    V21, V22, V23, V24, V25, V26, V27, V28, V29, V30, V31
};

enum Cond : u32 { EQ = 0, NE, CS, CC, MI, PL, VS, VC, HI, LS, GE, LT, GT, LE, AL };
constexpr Cond HS = CS, LO = CC;
inline Cond invert(Cond c) { return static_cast<Cond>(static_cast<u32>(c) ^ 1u); }

enum Shift : u32 { LSL = 0, LSR = 1, ASR = 2, ROR = 3 };
enum Extend : u32 { UXTW = 2, UXTX = 3, SXTW = 6 };

// Logical (bitmask) immediate: N:immr:imms for value v of `width` (32 or 64) bits, or -1 when v
// cannot be encoded (0, all ones, or not a rotated run of ones repeated across the width).
inline s32 encodeLogicalImm(u64 v, u32 width) {
    if (width == 32) v = (v & 0xFFFFFFFFull) | (v << 32);
    if (v == 0 || v == ~0ull) return -1;
    // the smallest repeating element
    u32 size = 64;
    while (size > 2) {
        const u32 half = size / 2;
        const u64 mask = (1ull << half) - 1;
        if ((v & mask) != ((v >> half) & mask)) break;
        size = half;
    }
    const u64 emask = size == 64 ? ~0ull : (1ull << size) - 1;
    const u64 e = v & emask;
    // e is a run of ones rotated right by r: count the ones and find the rotation
    const u32 ones = static_cast<u32>(__builtin_popcountll(e));
    const u64 run = ones == 64 ? ~0ull : (1ull << ones) - 1;
    for (u32 r = 0; r < size; r++) {
        // rotate the run right by r within the element
        const u64 rot = r == 0 ? run : (((run >> r) | (run << (size - r))) & emask);
        if (rot == e) {
            const u32 n = size == 64 ? 1u : 0u;
            const u32 imms = ((~(size - 1) << 1) | (ones - 1)) & 0x3F;
            return static_cast<s32>((n << 12) | (r << 6) | imms);
        }
    }
    return -1;
}

class Emitter {
public:
    // Buffer: `rw` where the bytes are written, `rx` where they run, `cap` bytes.
    void init(u8* rw, const u8* rx, std::size_t cap) {
        mRw = rw, mRx = rx, mCap = cap, mPos = 0;
    }
    std::size_t size() const { return mPos; }
    std::size_t capacity() const { return mCap; }
    void setSize(std::size_t pos) { mPos = pos; }
    const u8* rxBase() const { return mRx; }
    u8* rwBase() const { return mRw; }
    const u8* here() const { return mRx + mPos; }  // the rx address of the next instruction
    bool overflowed() const { return mOverflow; }
    void clearOverflow() { mOverflow = false; }
    // rw address of an rx address in this buffer
    u8* rwOf(const u8* rx) const { return mRw + (rx - mRx); }

    void emit(u32 w) {
        if (mPos + 4 > mCap) {
            mOverflow = true;
            return;
        }
        std::memcpy(mRw + mPos, &w, 4);
        mPos += 4;
    }
    void align(u32 n) {
        while (mPos % n) emit(0xD503201F);  // nop
    }
    // Rewrites the instruction at rx address `at`.
    void patch(const u8* at, u32 w) { std::memcpy(rwOf(at), &w, 4); }
    u32 read(const u8* at) const {
        u32 w;
        std::memcpy(&w, mRw + (at - mRx), 4);
        return w;
    }

    // ---- labels: a position, or the branches waiting for one
    struct Label {
        const u8* at = nullptr;
        std::vector<std::pair<const u8*, int>> fixups;  // (instruction, kind)
    };
    void bind(Label& l) {
        l.at = here();
        for (auto& [ins, kind] : l.fixups) fix(ins, kind, l.at);
        l.fixups.clear();
    }

    // ---- branches
    static bool inBranchRange(const u8* from, const void* to) {
        const s64 d = static_cast<const u8*>(to) - from;
        return d >= -(1ll << 27) && d < (1ll << 27);
    }
    static u32 encB(const u8* from, const void* to, bool link = false) {
        const s64 d = (static_cast<const u8*>(to) - from) >> 2;
        return (link ? 0x94000000u : 0x14000000u) | (static_cast<u32>(d) & 0x03FFFFFFu);
    }
    void b(const void* to) { emit(encB(here(), to)); }
    void bl(const void* to) { emit(encB(here(), to, true)); }
    void b(Label& l) { branchTo(l, 0x14000000u, 0); }
    void bcond(Cond c, Label& l) { branchTo(l, 0x54000000u | c, 1); }
    void bcond(Cond c, const void* to) {
        const s64 d = (static_cast<const u8*>(to) - here()) >> 2;
        emit(0x54000000u | ((static_cast<u32>(d) & 0x7FFFF) << 5) | c);
    }
    void cbz(Reg r, Label& l, bool x = false) { branchTo(l, (x ? 0xB4000000u : 0x34000000u) | r, 1); }
    void cbnz(Reg r, Label& l, bool x = false) { branchTo(l, (x ? 0xB5000000u : 0x35000000u) | r, 1); }
    void tbz(Reg r, u32 bit, Label& l) { branchTo(l, 0x36000000u | ((bit >> 5) << 31) | ((bit & 31) << 19) | r, 2); }
    void tbnz(Reg r, u32 bit, Label& l) { branchTo(l, 0x37000000u | ((bit >> 5) << 31) | ((bit & 31) << 19) | r, 2); }
    void br(Reg r) { emit(0xD61F0000u | (r << 5)); }
    void blr(Reg r) { emit(0xD63F0000u | (r << 5)); }
    void ret() { emit(0xD65F03C0u); }
    void brk(u32 imm) { emit(0xD4200000u | ((imm & 0xFFFF) << 5)); }
    void nop() { emit(0xD503201Fu); }

    // ---- moves
    void movz(Reg d, u32 imm16, u32 hw, bool x) { emit((x ? 0xD2800000u : 0x52800000u) | (hw << 21) | ((imm16 & 0xFFFF) << 5) | d); }
    void movk(Reg d, u32 imm16, u32 hw, bool x) { emit((x ? 0xF2800000u : 0x72800000u) | (hw << 21) | ((imm16 & 0xFFFF) << 5) | d); }
    void movn(Reg d, u32 imm16, u32 hw, bool x) { emit((x ? 0x92800000u : 0x12800000u) | (hw << 21) | ((imm16 & 0xFFFF) << 5) | d); }
    // 32-bit constant
    void movw(Reg d, u32 v) {
        if ((v & 0xFFFF0000u) == 0) return movz(d, v, 0, false);
        if ((v & 0x0000FFFFu) == 0) return movz(d, v >> 16, 1, false);
        if ((~v & 0xFFFF0000u) == 0) return movn(d, ~v & 0xFFFF, 0, false);
        if ((~v & 0x0000FFFFu) == 0) return movn(d, (~v >> 16) & 0xFFFF, 1, false);
        const s32 li = encodeLogicalImm(v, 32);
        if (li >= 0) return emit(0x32000000u | (static_cast<u32>(li) << 10) | (31u << 5) | d);  // orr wd, wzr, #v
        movz(d, v & 0xFFFF, 0, false);
        movk(d, v >> 16, 1, false);
    }
    // 64-bit constant
    void movx(Reg d, u64 v) {
        if ((v >> 32) == 0) return movw(d, static_cast<u32>(v));  // (writing W clears the top half)
        bool first = true;
        for (u32 hw = 0; hw < 4; hw++) {
            const u32 part = static_cast<u32>(v >> (hw * 16)) & 0xFFFF;
            if (part == 0) continue;
            if (first) movz(d, part, hw, true), first = false;
            else movk(d, part, hw, true);
        }
    }
    void mov(Reg d, Reg s, bool x = false) { emit((x ? 0xAA000000u : 0x2A000000u) | (s << 16) | (31u << 5) | d); }  // orr d, zr, s
    void movsp(Reg d, Reg s) { emit(0x91000000u | (s << 5) | d); }  // add xd, xs, #0 (SP allowed)

    // ---- add/sub
    // imm: 0..4095, optionally shifted by 12
    void addi(Reg d, Reg n, u32 imm, bool x = false, bool setFlags = false) { arithImm(0x11000000u, d, n, imm, x, setFlags); }
    void subi(Reg d, Reg n, u32 imm, bool x = false, bool setFlags = false) { arithImm(0x51000000u, d, n, imm, x, setFlags); }
    static bool arithImmOk(u32 imm) { return imm < 4096 || ((imm & 0xFFF) == 0 && imm < (1u << 24)); }
    void cmpi(Reg n, u32 imm, bool x = false) { subi(ZR, n, imm, x, true); }
    void cmni(Reg n, u32 imm, bool x = false) { addi(ZR, n, imm, x, true); }
    void add(Reg d, Reg n, Reg m, bool x = false, Shift sh = LSL, u32 amt = 0) { arithReg(0x0B000000u, d, n, m, x, sh, amt); }
    void adds(Reg d, Reg n, Reg m, bool x = false) { arithReg(0x2B000000u, d, n, m, x, LSL, 0); }
    void sub(Reg d, Reg n, Reg m, bool x = false, Shift sh = LSL, u32 amt = 0) { arithReg(0x4B000000u, d, n, m, x, sh, amt); }
    void subs(Reg d, Reg n, Reg m, bool x = false) { arithReg(0x6B000000u, d, n, m, x, LSL, 0); }
    void cmp(Reg n, Reg m, bool x = false) { subs(ZR, n, m, x); }
    void neg(Reg d, Reg m, bool x = false) { sub(d, ZR, m, x); }
    // add with an extended register (base may be SP): d = n + extend(m) << amt
    void addExt(Reg d, Reg n, Reg m, Extend e, u32 amt) { emit(0x8B200000u | (m << 16) | (e << 13) | (amt << 10) | (n << 5) | d); }
    void adc(Reg d, Reg n, Reg m) { emit(0x1A000000u | (m << 16) | (n << 5) | d); }
    void adcs(Reg d, Reg n, Reg m) { emit(0x3A000000u | (m << 16) | (n << 5) | d); }
    void sbcs(Reg d, Reg n, Reg m) { emit(0x7A000000u | (m << 16) | (n << 5) | d); }
    // ccmp n, m, #nzcv, cond (32-bit) and its immediate form
    void ccmp(Reg n, Reg m, u32 nzcv, Cond c) { emit(0x7A400000u | (m << 16) | (c << 12) | (n << 5) | nzcv); }
    void ccmpi(Reg n, u32 imm5, u32 nzcv, Cond c) { emit(0x7A400800u | ((imm5 & 31) << 16) | (c << 12) | (n << 5) | nzcv); }

    // ---- logical
    void andr(Reg d, Reg n, Reg m, bool x = false) { logic(0x0A000000u, d, n, m, x); }
    void bic(Reg d, Reg n, Reg m, bool x = false) { logic(0x0A200000u, d, n, m, x); }
    void orr(Reg d, Reg n, Reg m, bool x = false, Shift sh = LSL, u32 amt = 0) { logic(0x2A000000u, d, n, m, x, sh, amt); }
    void orn(Reg d, Reg n, Reg m, bool x = false) { logic(0x2A200000u, d, n, m, x); }
    void eor(Reg d, Reg n, Reg m, bool x = false) { logic(0x4A000000u, d, n, m, x); }
    void eon(Reg d, Reg n, Reg m, bool x = false) { logic(0x4A200000u, d, n, m, x); }
    void ands(Reg d, Reg n, Reg m, bool x = false) { logic(0x6A000000u, d, n, m, x); }
    void mvn(Reg d, Reg m, bool x = false) { orn(d, ZR, m, x); }
    void tst(Reg n, Reg m, bool x = false) { ands(ZR, n, m, x); }
    // logical immediates; false (nothing emitted) when v cannot be encoded
    bool andi(Reg d, Reg n, u64 v, bool x = false) { return logicImm(0x12000000u, d, n, v, x); }
    bool orri(Reg d, Reg n, u64 v, bool x = false) { return logicImm(0x32000000u, d, n, v, x); }
    bool eori(Reg d, Reg n, u64 v, bool x = false) { return logicImm(0x52000000u, d, n, v, x); }
    bool andsi(Reg d, Reg n, u64 v, bool x = false) { return logicImm(0x72000000u, d, n, v, x); }
    bool tsti(Reg n, u64 v, bool x = false) { return andsi(ZR, n, v, x); }

    // ---- bitfield and shifts
    void ubfm(Reg d, Reg n, u32 immr, u32 imms, bool x = false) { emit((x ? 0xD3400000u : 0x53000000u) | (immr << 16) | (imms << 10) | (n << 5) | d); }
    void sbfm(Reg d, Reg n, u32 immr, u32 imms, bool x = false) { emit((x ? 0x93400000u : 0x13000000u) | (immr << 16) | (imms << 10) | (n << 5) | d); }
    void bfm(Reg d, Reg n, u32 immr, u32 imms, bool x = false) { emit((x ? 0xB3400000u : 0x33000000u) | (immr << 16) | (imms << 10) | (n << 5) | d); }
    void lsli(Reg d, Reg n, u32 sh, bool x = false) {
        const u32 w = x ? 64 : 32;
        ubfm(d, n, (w - sh) % w, w - 1 - sh, x);
    }
    void lsri(Reg d, Reg n, u32 sh, bool x = false) { ubfm(d, n, sh, x ? 63 : 31, x); }
    void asri(Reg d, Reg n, u32 sh, bool x = false) { sbfm(d, n, sh, x ? 63 : 31, x); }
    void rori(Reg d, Reg n, u32 sh) { emit(0x13800000u | (n << 16) | ((sh & 31) << 10) | (n << 5) | d); }  // extr wd, wn, wn, #sh
    void ubfx(Reg d, Reg n, u32 lsb, u32 width, bool x = false) { ubfm(d, n, lsb, lsb + width - 1, x); }
    void bfi(Reg d, Reg n, u32 lsb, u32 width, bool x = false) {
        const u32 w = x ? 64 : 32;
        bfm(d, n, (w - lsb) % w, width - 1, x);
    }
    void sxtb(Reg d, Reg n) { sbfm(d, n, 0, 7); }
    void sxth(Reg d, Reg n) { sbfm(d, n, 0, 15); }
    void uxth(Reg d, Reg n) { ubfm(d, n, 0, 15); }
    void sxtw(Reg d, Reg n) { sbfm(d, n, 0, 31, true); }
    void lslv(Reg d, Reg n, Reg m, bool x = false) { emit((x ? 0x9AC02000u : 0x1AC02000u) | (m << 16) | (n << 5) | d); }
    void lsrv(Reg d, Reg n, Reg m, bool x = false) { emit((x ? 0x9AC02400u : 0x1AC02400u) | (m << 16) | (n << 5) | d); }
    void asrv(Reg d, Reg n, Reg m, bool x = false) { emit((x ? 0x9AC02800u : 0x1AC02800u) | (m << 16) | (n << 5) | d); }
    void rorv(Reg d, Reg n, Reg m) { emit(0x1AC02C00u | (m << 16) | (n << 5) | d); }

    // ---- other integer
    void clz(Reg d, Reg n) { emit(0x5AC01000u | (n << 5) | d); }
    void rev(Reg d, Reg n, bool x = false) { emit((x ? 0xDAC00C00u : 0x5AC00800u) | (n << 5) | d); }
    void rev16(Reg d, Reg n) { emit(0x5AC00400u | (n << 5) | d); }
    void mul(Reg d, Reg n, Reg m, bool x = false) { emit((x ? 0x9B000000u : 0x1B000000u) | (m << 16) | (31u << 10) | (n << 5) | d); }
    void smull(Reg d, Reg n, Reg m) { emit(0x9B200000u | (m << 16) | (31u << 10) | (n << 5) | d); }
    void umull(Reg d, Reg n, Reg m) { emit(0x9BA00000u | (m << 16) | (31u << 10) | (n << 5) | d); }
    void sdiv(Reg d, Reg n, Reg m) { emit(0x1AC00C00u | (m << 16) | (n << 5) | d); }
    void udiv(Reg d, Reg n, Reg m) { emit(0x1AC00800u | (m << 16) | (n << 5) | d); }
    void csel(Reg d, Reg n, Reg m, Cond c, bool x = false) { emit((x ? 0x9A800000u : 0x1A800000u) | (m << 16) | (c << 12) | (n << 5) | d); }
    void csinc(Reg d, Reg n, Reg m, Cond c) { emit(0x1A800400u | (m << 16) | (c << 12) | (n << 5) | d); }
    void cset(Reg d, Cond c) { csinc(d, ZR, ZR, invert(c)); }

    // ---- loads and stores (base + unsigned scaled offset, or base + register)
    // size: 0 byte, 1 half, 2 word, 3 dword; returns false when off is out of range or misaligned
    enum MemOp : u32 {
        STRB = 0x39000000u, LDRB = 0x39400000u, LDRSBW = 0x39C00000u,
        STRH = 0x79000000u, LDRH = 0x79400000u, LDRSHW = 0x79C00000u,
        STRW = 0xB9000000u, LDRW = 0xB9400000u, STRX = 0xF9000000u, LDRX = 0xF9400000u,
        STRS = 0xBD000000u, LDRS = 0xBD400000u, STRD = 0xFD000000u, LDRD = 0xFD400000u,
        STRQ = 0x3D800000u, LDRQ = 0x3DC00000u,
    };
    static u32 memScale(MemOp op) {
        if (op == STRQ || op == LDRQ) return 4;
        return op >> 30;
    }
    static bool memOffOk(MemOp op, s64 off) {
        const u32 sc = memScale(op);
        return off >= 0 && (off & ((1 << sc) - 1)) == 0 && (off >> sc) < 4096;
    }
    void mem(MemOp op, u32 t, Reg base, s64 off) { emit(op | (static_cast<u32>(off >> memScale(op)) << 10) | (base << 5) | t); }
    // register offset: base + (extend(m) << (scaled ? size : 0))
    void memReg(MemOp op, u32 t, Reg base, Reg m, Extend e, bool scaled) {
        emit(((op & ~0x01000000u) | 0x00200800u) | (m << 16) | (e << 13) | ((scaled ? 1u : 0u) << 12) | (base << 5) | t);
    }
    // stp/ldp of X registers: pre-index (writeback), post-index, or signed offset
    void stpPre(Reg t1, Reg t2, Reg base, s32 off) { emit(0xA9800000u | ((static_cast<u32>(off / 8) & 0x7F) << 15) | (t2 << 10) | (base << 5) | t1); }
    void ldpPost(Reg t1, Reg t2, Reg base, s32 off) { emit(0xA8C00000u | ((static_cast<u32>(off / 8) & 0x7F) << 15) | (t2 << 10) | (base << 5) | t1); }
    void stp(Reg t1, Reg t2, Reg base, s32 off) { emit(0xA9000000u | ((static_cast<u32>(off / 8) & 0x7F) << 15) | (t2 << 10) | (base << 5) | t1); }
    void ldp(Reg t1, Reg t2, Reg base, s32 off) { emit(0xA9400000u | ((static_cast<u32>(off / 8) & 0x7F) << 15) | (t2 << 10) | (base << 5) | t1); }
    void stpd(VReg t1, VReg t2, Reg base, s32 off) { emit(0x6D000000u | ((static_cast<u32>(off / 8) & 0x7F) << 15) | (t2 << 10) | (base << 5) | t1); }
    void ldpd(VReg t1, VReg t2, Reg base, s32 off) { emit(0x6D400000u | ((static_cast<u32>(off / 8) & 0x7F) << 15) | (t2 << 10) | (base << 5) | t1); }

    // ---- scalar floating point (d: double, s: single)
    void fmovd(VReg d, VReg n) { emit(0x1E604000u | (n << 5) | d); }
    void fmovToX(Reg d, VReg n) { emit(0x9E660000u | (n << 5) | d); }  // fmov xd, dn
    void fmovFromX(VReg d, Reg n) { emit(0x9E670000u | (n << 5) | d); }  // fmov dd, xn
    void fmovToW(Reg d, VReg n) { emit(0x1E260000u | (n << 5) | d); }  // fmov wd, sn
    void fmovFromW(VReg d, Reg n) { emit(0x1E270000u | (n << 5) | d); }  // fmov sd, wn
    void faddd(VReg d, VReg n, VReg m) { emit(0x1E602800u | (m << 16) | (n << 5) | d); }
    void fsubd(VReg d, VReg n, VReg m) { emit(0x1E603800u | (m << 16) | (n << 5) | d); }
    void fmuld(VReg d, VReg n, VReg m) { emit(0x1E600800u | (m << 16) | (n << 5) | d); }
    void fdivd(VReg d, VReg n, VReg m) { emit(0x1E601800u | (m << 16) | (n << 5) | d); }
    void fmaddd(VReg d, VReg n, VReg m, VReg a) { emit(0x1F400000u | (m << 16) | (a << 10) | (n << 5) | d); }   // a + n*m
    void fmsubd(VReg d, VReg n, VReg m, VReg a) { emit(0x1F408000u | (m << 16) | (a << 10) | (n << 5) | d); }   // a - n*m
    void fnmaddd(VReg d, VReg n, VReg m, VReg a) { emit(0x1F600000u | (m << 16) | (a << 10) | (n << 5) | d); }  // -a - n*m
    void fnmsubd(VReg d, VReg n, VReg m, VReg a) { emit(0x1F608000u | (m << 16) | (a << 10) | (n << 5) | d); }  // n*m - a
    void fnegd(VReg d, VReg n) { emit(0x1E614000u | (n << 5) | d); }
    void fabsd(VReg d, VReg n) { emit(0x1E60C000u | (n << 5) | d); }
    void fsqrtd(VReg d, VReg n) { emit(0x1E61C000u | (n << 5) | d); }
    void fcvtsd(VReg d, VReg n) { emit(0x1E624000u | (n << 5) | d); }  // fcvt sd, dn
    void fcvtds(VReg d, VReg n) { emit(0x1E22C000u | (n << 5) | d); }  // fcvt dd, sn
    void frintid(VReg d, VReg n) { emit(0x1E67C000u | (n << 5) | d); }  // round to integral, current mode
    void fcmpd(VReg n, VReg m) { emit(0x1E602000u | (m << 16) | (n << 5)); }
    void fcmpd0(VReg n) { emit(0x1E602008u | (n << 5)); }
    void fcseld(VReg d, VReg n, VReg m, Cond c) { emit(0x1E600C00u | (m << 16) | (c << 12) | (n << 5) | d); }
    void scvtfdw(VReg d, Reg n) { emit(0x1E620000u | (n << 5) | d); }  // scvtf dd, wn
    void fcvtzswd(Reg d, VReg n) { emit(0x1E780000u | (n << 5) | d); }  // fcvtzs wd, dn

    // ---- vector, two doubles (Vn.2D) and the 2S <-> 2D conversions
    void fadd2d(VReg d, VReg n, VReg m) { emit(0x4E60D400u | (m << 16) | (n << 5) | d); }
    void fsub2d(VReg d, VReg n, VReg m) { emit(0x4EE0D400u | (m << 16) | (n << 5) | d); }
    void fmul2d(VReg d, VReg n, VReg m) { emit(0x6E60DC00u | (m << 16) | (n << 5) | d); }
    void fdiv2d(VReg d, VReg n, VReg m) { emit(0x6E60FC00u | (m << 16) | (n << 5) | d); }
    void fmla2d(VReg d, VReg n, VReg m) { emit(0x4E60CC00u | (m << 16) | (n << 5) | d); }  // d += n*m (fused)
    void fmls2d(VReg d, VReg n, VReg m) { emit(0x4EE0CC00u | (m << 16) | (n << 5) | d); }  // d -= n*m (fused)
    void fsqrt2d(VReg d, VReg n) { emit(0x6EE1F800u | (n << 5) | d); }
    void fneg2d(VReg d, VReg n) { emit(0x6EE0F800u | (n << 5) | d); }
    void fabs2d(VReg d, VReg n) { emit(0x4EE0F800u | (n << 5) | d); }
    void fcvtn2s(VReg d, VReg n) { emit(0x0E616800u | (n << 5) | d); }  // fcvtn vd.2s, vn.2d
    void fcvtl2d(VReg d, VReg n) { emit(0x0E617800u | (n << 5) | d); }  // fcvtl vd.2d, vn.2s
    void movv(VReg d, VReg n) { emit(0x4EA01C00u | (n << 16) | (n << 5) | d); }  // orr vd.16b, vn.16b, vn.16b
    void dup2d(VReg d, VReg n, u32 lane) { emit(0x4E000400u | (((lane << 4) | 8) << 16) | (n << 5) | d); }
    // ins vd.d[dl], vn.d[nl]
    void insd(VReg d, u32 dl, VReg n, u32 nl) { emit(0x6E000400u | (((dl << 4) | 8) << 16) | ((nl << 3) << 11) | (n << 5) | d); }

    // A call or jump to any address: through x16/x17 (the intra-procedure-call scratch registers)
    // when out of direct branch range.
    void callAbs(const void* fn) {
        if (inBranchRange(here(), fn)) return bl(fn);
        movx(X16, reinterpret_cast<u64>(fn));
        blr(X16);
    }
    void jumpAbs(const void* to) {
        if (inBranchRange(here(), to)) return b(to);
        movx(X16, reinterpret_cast<u64>(to));
        br(X16);
    }

private:
    void arithImm(u32 base, Reg d, Reg n, u32 imm, bool x, bool s) {
        u32 sh = 0;
        if (imm >= 4096) sh = 1, imm >>= 12;
        emit(base | (x ? 0x80000000u : 0u) | (s ? 0x20000000u : 0u) | (sh << 22) | ((imm & 0xFFF) << 10) | (n << 5) | d);
    }
    void arithReg(u32 base, Reg d, Reg n, Reg m, bool x, Shift sh, u32 amt) {
        emit(base | (x ? 0x80000000u : 0u) | (sh << 22) | (m << 16) | (amt << 10) | (n << 5) | d);
    }
    void logic(u32 base, Reg d, Reg n, Reg m, bool x, Shift sh = LSL, u32 amt = 0) {
        emit(base | (x ? 0x80000000u : 0u) | (sh << 22) | (m << 16) | (amt << 10) | (n << 5) | d);
    }
    bool logicImm(u32 base, Reg d, Reg n, u64 v, bool x) {
        const s32 e = encodeLogicalImm(v, x ? 64 : 32);
        if (e < 0 || (!x && (e & 0x1000))) return false;
        emit(base | (x ? 0x80000000u : 0u) | (static_cast<u32>(e) << 10) | (n << 5) | d);
        return true;
    }
    // kind 0: imm26 (b), 1: imm19 at bit 5 (b.cond, cbz), 2: imm14 at bit 5 (tbz)
    void branchTo(Label& l, u32 w, int kind) {
        const u8* at = here();
        emit(w);
        if (mOverflow) return;
        if (l.at) fix(at, kind, l.at);
        else l.fixups.emplace_back(at, kind);
    }
    void fix(const u8* ins, int kind, const u8* to) {
        const s64 d = (to - ins) >> 2;
        u32 w = read(ins);
        if (kind == 0) w = (w & 0xFC000000u) | (static_cast<u32>(d) & 0x03FFFFFFu);
        else if (kind == 1) w = (w & 0xFF00001Fu) | ((static_cast<u32>(d) & 0x7FFFF) << 5);
        else w = (w & 0xFFF8001Fu) | ((static_cast<u32>(d) & 0x3FFF) << 5);
        patch(ins, w);
    }

    u8* mRw = nullptr;
    const u8* mRx = nullptr;
    std::size_t mCap = 0, mPos = 0;
    bool mOverflow = false;
};

}  // namespace g2c::a64
