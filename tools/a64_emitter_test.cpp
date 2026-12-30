// Encoder check for the arm64 JIT's instruction encoder (runtime/ppc/a64_emitter.hpp): every form the
// JIT uses, emitted and compared with the word the system assembler gives for the same text (the
// expected words below were produced by assembling the text column with clang/LLVM's integrated
// assembler), plus an exhaustive check of the logical-immediate encoder against a brute-force
// decoder. Pure encoding: runs on any host. CTest a64-emitter (G2C_SELF_TESTS=ON).

#include "ppc/a64_emitter.hpp"

#include <cstdio>
#include <cstring>
#include <functional>
#include <vector>

using namespace g2c::a64;

int main() {
    static u8 buf[1 << 16];
    Emitter e;
    e.init(buf, buf, sizeof buf);
    struct Case {
        void (*emit)(Emitter&, Emitter::Label&);
        u32 want;
        const char* text;
    };
    // Branches to a label take one bound at the instruction itself (offset 0), as the assembler's ".".
    static const Case cases[] = {
        {[](Emitter& e, Emitter::Label& L) { (void)L; e.movz(X3, 0x1234, 1, false); }, 0x52A24683, "movz w3, #0x1234, lsl #16"},
        {[](Emitter& e, Emitter::Label& L) { (void)L; e.movk(X3, 0xbeef, 0, true); }, 0xF297DDE3, "movk x3, #0xbeef"},
        {[](Emitter& e, Emitter::Label& L) { (void)L; e.movn(X4, 5, 0, false); }, 0x128000A4, "movn w4, #5"},
        {[](Emitter& e, Emitter::Label& L) { (void)L; e.mov(X5, X6); }, 0x2A0603E5, "mov w5, w6"},
        {[](Emitter& e, Emitter::Label& L) { (void)L; e.mov(X5, X6, true); }, 0xAA0603E5, "mov x5, x6"},
        {[](Emitter& e, Emitter::Label& L) { (void)L; e.movsp(X29, SP); }, 0x910003FD, "mov x29, sp"},
        {[](Emitter& e, Emitter::Label& L) { (void)L; e.addi(X1, X2, 4095); }, 0x113FFC41, "add w1, w2, #4095"},
        {[](Emitter& e, Emitter::Label& L) { (void)L; e.addi(X1, X2, 0x5000, true); }, 0x91401441, "add x1, x2, #0x5000"},
        {[](Emitter& e, Emitter::Label& L) { (void)L; e.subi(X1, X2, 7, false, true); }, 0x71001C41, "subs w1, w2, #7"},
        {[](Emitter& e, Emitter::Label& L) { (void)L; e.cmpi(X22, 0, true); }, 0xF10002DF, "cmp x22, #0"},
        {[](Emitter& e, Emitter::Label& L) { (void)L; e.cmni(X3, 1); }, 0x3100047F, "cmn w3, #1"},
        {[](Emitter& e, Emitter::Label& L) { (void)L; e.add(X1, X2, X3); }, 0x0B030041, "add w1, w2, w3"},
        {[](Emitter& e, Emitter::Label& L) { (void)L; e.add(X1, X2, X3, true, LSL, 2); }, 0x8B030841, "add x1, x2, x3, lsl #2"},
        {[](Emitter& e, Emitter::Label& L) { (void)L; e.adds(X1, X2, X3); }, 0x2B030041, "adds w1, w2, w3"},
        {[](Emitter& e, Emitter::Label& L) { (void)L; e.sub(X1, X2, X3); }, 0x4B030041, "sub w1, w2, w3"},
        {[](Emitter& e, Emitter::Label& L) { (void)L; e.subs(X1, X2, X3); }, 0x6B030041, "subs w1, w2, w3"},
        {[](Emitter& e, Emitter::Label& L) { (void)L; e.cmp(X1, X2); }, 0x6B02003F, "cmp w1, w2"},
        {[](Emitter& e, Emitter::Label& L) { (void)L; e.neg(X1, X2); }, 0x4B0203E1, "neg w1, w2"},
        {[](Emitter& e, Emitter::Label& L) { (void)L; e.addExt(X0, X1, X2, UXTW, 3); }, 0x8B224C20, "add x0, x1, w2, uxtw #3"},
        {[](Emitter& e, Emitter::Label& L) { (void)L; e.adc(X1, X2, X3); }, 0x1A030041, "adc w1, w2, w3"},
        {[](Emitter& e, Emitter::Label& L) { (void)L; e.adcs(X1, X2, X3); }, 0x3A030041, "adcs w1, w2, w3"},
        {[](Emitter& e, Emitter::Label& L) { (void)L; e.sbcs(X1, X2, X3); }, 0x7A030041, "sbcs w1, w2, w3"},
        {[](Emitter& e, Emitter::Label& L) { (void)L; e.ccmp(X1, X2, 0, EQ); }, 0x7A420020, "ccmp w1, w2, #0, eq"},
        {[](Emitter& e, Emitter::Label& L) { (void)L; e.ccmpi(X1, 1, 4, NE); }, 0x7A411824, "ccmp w1, #1, #4, ne"},
        {[](Emitter& e, Emitter::Label& L) { (void)L; e.andr(X1, X2, X3); }, 0x0A030041, "and w1, w2, w3"},
        {[](Emitter& e, Emitter::Label& L) { (void)L; e.bic(X1, X2, X3); }, 0x0A230041, "bic w1, w2, w3"},
        {[](Emitter& e, Emitter::Label& L) { (void)L; e.orr(X1, X2, X3); }, 0x2A030041, "orr w1, w2, w3"},
        {[](Emitter& e, Emitter::Label& L) { (void)L; e.orr(X1, X2, X3, false, LSL, 4); }, 0x2A031041, "orr w1, w2, w3, lsl #4"},
        {[](Emitter& e, Emitter::Label& L) { (void)L; e.orn(X1, X2, X3); }, 0x2A230041, "orn w1, w2, w3"},
        {[](Emitter& e, Emitter::Label& L) { (void)L; e.eor(X1, X2, X3); }, 0x4A030041, "eor w1, w2, w3"},
        {[](Emitter& e, Emitter::Label& L) { (void)L; e.eon(X1, X2, X3); }, 0x4A230041, "eon w1, w2, w3"},
        {[](Emitter& e, Emitter::Label& L) { (void)L; e.ands(X1, X2, X3); }, 0x6A030041, "ands w1, w2, w3"},
        {[](Emitter& e, Emitter::Label& L) { (void)L; e.mvn(X1, X2); }, 0x2A2203E1, "mvn w1, w2"},
        {[](Emitter& e, Emitter::Label& L) { (void)L; e.tst(X1, X2); }, 0x6A02003F, "tst w1, w2"},
        {[](Emitter& e, Emitter::Label& L) { (void)L; e.andi(X1, X2, 0xFF); }, 0x12001C41, "and w1, w2, #0xff"},
        {[](Emitter& e, Emitter::Label& L) { (void)L; e.andi(X1, X2, 0xFFFF0000); }, 0x12103C41, "and w1, w2, #0xffff0000"},
        {[](Emitter& e, Emitter::Label& L) { (void)L; e.andi(X1, X2, 0xF000000F); }, 0x12041C41, "and w1, w2, #0xf000000f"},
        {[](Emitter& e, Emitter::Label& L) { (void)L; e.andi(X1, X2, 0x0FFFFFFF); }, 0x12006C41, "and w1, w2, #0xfffffff"},
        {[](Emitter& e, Emitter::Label& L) { (void)L; e.orri(X1, X2, 0x20000000); }, 0x32030041, "orr w1, w2, #0x20000000"},
        {[](Emitter& e, Emitter::Label& L) { (void)L; e.eori(X1, X2, 0x80000000); }, 0x52010041, "eor w1, w2, #0x80000000"},
        {[](Emitter& e, Emitter::Label& L) { (void)L; e.andsi(X1, X2, 0x55555555); }, 0x7200F041, "ands w1, w2, #0x55555555"},
        {[](Emitter& e, Emitter::Label& L) { (void)L; e.tsti(X1, 0x2000); }, 0x7213003F, "tst w1, #0x2000"},
        {[](Emitter& e, Emitter::Label& L) { (void)L; e.andi(X1, X2, 0x00FF00FF00FF00FFull, true); }, 0x92009C41, "and x1, x2, #0xff00ff00ff00ff"},
        {[](Emitter& e, Emitter::Label& L) { (void)L; e.andi(X1, X2, 0xFFFFFFFFFFFFFFE0ull, true); }, 0x927BE841, "and x1, x2, #0xffffffffffffffe0"},
        {[](Emitter& e, Emitter::Label& L) { (void)L; e.lsli(X1, X2, 3); }, 0x531D7041, "lsl w1, w2, #3"},
        {[](Emitter& e, Emitter::Label& L) { (void)L; e.lsli(X1, X2, 32, true); }, 0xD3607C41, "lsl x1, x2, #32"},
        {[](Emitter& e, Emitter::Label& L) { (void)L; e.lsri(X1, X2, 31); }, 0x531F7C41, "lsr w1, w2, #31"},
        {[](Emitter& e, Emitter::Label& L) { (void)L; e.lsri(X1, X2, 32, true); }, 0xD360FC41, "lsr x1, x2, #32"},
        {[](Emitter& e, Emitter::Label& L) { (void)L; e.asri(X1, X2, 5); }, 0x13057C41, "asr w1, w2, #5"},
        {[](Emitter& e, Emitter::Label& L) { (void)L; e.asri(X1, X2, 32, true); }, 0x9360FC41, "asr x1, x2, #32"},
        {[](Emitter& e, Emitter::Label& L) { (void)L; e.rori(X1, X2, 7); }, 0x13821C41, "ror w1, w2, #7"},
        {[](Emitter& e, Emitter::Label& L) { (void)L; e.ubfx(X1, X2, 29, 1); }, 0x531D7441, "ubfx w1, w2, #29, #1"},
        {[](Emitter& e, Emitter::Label& L) { (void)L; e.bfi(X1, X2, 29, 1); }, 0x33030041, "bfi w1, w2, #29, #1"},
        {[](Emitter& e, Emitter::Label& L) { (void)L; e.bfi(X1, X2, 8, 8, true); }, 0xB3781C41, "bfi x1, x2, #8, #8"},
        {[](Emitter& e, Emitter::Label& L) { (void)L; e.sxtb(X1, X2); }, 0x13001C41, "sxtb w1, w2"},
        {[](Emitter& e, Emitter::Label& L) { (void)L; e.sxth(X1, X2); }, 0x13003C41, "sxth w1, w2"},
        {[](Emitter& e, Emitter::Label& L) { (void)L; e.uxth(X1, X2); }, 0x53003C41, "uxth w1, w2"},
        {[](Emitter& e, Emitter::Label& L) { (void)L; e.sxtw(X1, X2); }, 0x93407C41, "sxtw x1, w2"},
        {[](Emitter& e, Emitter::Label& L) { (void)L; e.lslv(X1, X2, X3); }, 0x1AC32041, "lsl w1, w2, w3"},
        {[](Emitter& e, Emitter::Label& L) { (void)L; e.lsrv(X1, X2, X3); }, 0x1AC32441, "lsr w1, w2, w3"},
        {[](Emitter& e, Emitter::Label& L) { (void)L; e.asrv(X1, X2, X3); }, 0x1AC32841, "asr w1, w2, w3"},
        {[](Emitter& e, Emitter::Label& L) { (void)L; e.rorv(X1, X2, X3); }, 0x1AC32C41, "ror w1, w2, w3"},
        {[](Emitter& e, Emitter::Label& L) { (void)L; e.lslv(X1, X2, X3, true); }, 0x9AC32041, "lsl x1, x2, x3"},
        {[](Emitter& e, Emitter::Label& L) { (void)L; e.clz(X1, X2); }, 0x5AC01041, "clz w1, w2"},
        {[](Emitter& e, Emitter::Label& L) { (void)L; e.rev(X1, X2); }, 0x5AC00841, "rev w1, w2"},
        {[](Emitter& e, Emitter::Label& L) { (void)L; e.rev(X1, X2, true); }, 0xDAC00C41, "rev x1, x2"},
        {[](Emitter& e, Emitter::Label& L) { (void)L; e.rev16(X1, X2); }, 0x5AC00441, "rev16 w1, w2"},
        {[](Emitter& e, Emitter::Label& L) { (void)L; e.mul(X1, X2, X3); }, 0x1B037C41, "mul w1, w2, w3"},
        {[](Emitter& e, Emitter::Label& L) { (void)L; e.mul(X1, X2, X3, true); }, 0x9B037C41, "mul x1, x2, x3"},
        {[](Emitter& e, Emitter::Label& L) { (void)L; e.smull(X1, X2, X3); }, 0x9B237C41, "smull x1, w2, w3"},
        {[](Emitter& e, Emitter::Label& L) { (void)L; e.umull(X1, X2, X3); }, 0x9BA37C41, "umull x1, w2, w3"},
        {[](Emitter& e, Emitter::Label& L) { (void)L; e.sdiv(X1, X2, X3); }, 0x1AC30C41, "sdiv w1, w2, w3"},
        {[](Emitter& e, Emitter::Label& L) { (void)L; e.udiv(X1, X2, X3); }, 0x1AC30841, "udiv w1, w2, w3"},
        {[](Emitter& e, Emitter::Label& L) { (void)L; e.csel(X1, X2, X3, GT); }, 0x1A83C041, "csel w1, w2, w3, gt"},
        {[](Emitter& e, Emitter::Label& L) { (void)L; e.csel(X1, X2, X3, LT, true); }, 0x9A83B041, "csel x1, x2, x3, lt"},
        {[](Emitter& e, Emitter::Label& L) { (void)L; e.csinc(X1, X2, X3, EQ); }, 0x1A830441, "csinc w1, w2, w3, eq"},
        {[](Emitter& e, Emitter::Label& L) { (void)L; e.cset(X1, NE); }, 0x1A9F07E1, "cset w1, ne"},
        {[](Emitter& e, Emitter::Label& L) { (void)L; e.cset(X1, CS); }, 0x1A9F37E1, "cset w1, hs"},
        {[](Emitter& e, Emitter::Label& L) { (void)L; e.mem(Emitter::LDRW, X1, X19, 16); }, 0xB9401261, "ldr w1, [x19, #16]"},
        {[](Emitter& e, Emitter::Label& L) { (void)L; e.mem(Emitter::STRW, X1, X19, 4092); }, 0xB90FFE61, "str w1, [x19, #4092]"},
        {[](Emitter& e, Emitter::Label& L) { (void)L; e.mem(Emitter::LDRX, X1, X19, 4904); }, 0xF9499661, "ldr x1, [x19, #4904]"},
        {[](Emitter& e, Emitter::Label& L) { (void)L; e.mem(Emitter::STRX, X1, X19, 8); }, 0xF9000661, "str x1, [x19, #8]"},
        {[](Emitter& e, Emitter::Label& L) { (void)L; e.mem(Emitter::LDRB, X1, X19, 641); }, 0x394A0661, "ldrb w1, [x19, #641]"},
        {[](Emitter& e, Emitter::Label& L) { (void)L; e.mem(Emitter::STRB, X1, X19, 641); }, 0x390A0661, "strb w1, [x19, #641]"},
        {[](Emitter& e, Emitter::Label& L) { (void)L; e.mem(Emitter::LDRH, X1, X2, 2); }, 0x79400441, "ldrh w1, [x2, #2]"},
        {[](Emitter& e, Emitter::Label& L) { (void)L; e.mem(Emitter::STRH, X1, X2, 2); }, 0x79000441, "strh w1, [x2, #2]"},
        {[](Emitter& e, Emitter::Label& L) { (void)L; e.mem(Emitter::LDRSHW, X1, X2, 0); }, 0x79C00041, "ldrsh w1, [x2]"},
        {[](Emitter& e, Emitter::Label& L) { (void)L; e.mem(Emitter::LDRSBW, X1, X2, 0); }, 0x39C00041, "ldrsb w1, [x2]"},
        {[](Emitter& e, Emitter::Label& L) { (void)L; e.mem(Emitter::LDRD, V1, X19, 136); }, 0xFD404661, "ldr d1, [x19, #136]"},
        {[](Emitter& e, Emitter::Label& L) { (void)L; e.mem(Emitter::STRD, V1, X19, 136); }, 0xFD004661, "str d1, [x19, #136]"},
        {[](Emitter& e, Emitter::Label& L) { (void)L; e.mem(Emitter::LDRS, V1, X19, 4); }, 0xBD400661, "ldr s1, [x19, #4]"},
        {[](Emitter& e, Emitter::Label& L) { (void)L; e.mem(Emitter::STRS, V1, X19, 4); }, 0xBD000661, "str s1, [x19, #4]"},
        {[](Emitter& e, Emitter::Label& L) { (void)L; e.mem(Emitter::LDRQ, V1, X19, 144); }, 0x3DC02661, "ldr q1, [x19, #144]"},
        {[](Emitter& e, Emitter::Label& L) { (void)L; e.mem(Emitter::STRQ, V1, X19, 144); }, 0x3D802661, "str q1, [x19, #144]"},
        {[](Emitter& e, Emitter::Label& L) { (void)L; e.memReg(Emitter::LDRW, X0, X24, X10, UXTW, false); }, 0xB86A4B00, "ldr w0, [x24, w10, uxtw]"},
        {[](Emitter& e, Emitter::Label& L) { (void)L; e.memReg(Emitter::LDRX, X0, X20, X11, UXTW, true); }, 0xF86B5A80, "ldr x0, [x20, w11, uxtw #3]"},
        {[](Emitter& e, Emitter::Label& L) { (void)L; e.memReg(Emitter::LDRW, X0, X21, X11, UXTW, true); }, 0xB86B5AA0, "ldr w0, [x21, w11, uxtw #2]"},
        {[](Emitter& e, Emitter::Label& L) { (void)L; e.memReg(Emitter::STRB, X0, X24, X10, UXTW, false); }, 0x382A4B00, "strb w0, [x24, w10, uxtw]"},
        {[](Emitter& e, Emitter::Label& L) { (void)L; e.memReg(Emitter::STRH, X0, X24, X10, UXTW, false); }, 0x782A4B00, "strh w0, [x24, w10, uxtw]"},
        {[](Emitter& e, Emitter::Label& L) { (void)L; e.memReg(Emitter::LDRH, X0, X24, X10, UXTW, false); }, 0x786A4B00, "ldrh w0, [x24, w10, uxtw]"},
        {[](Emitter& e, Emitter::Label& L) { (void)L; e.memReg(Emitter::STRX, X0, X24, X10, UXTW, false); }, 0xF82A4B00, "str x0, [x24, w10, uxtw]"},
        {[](Emitter& e, Emitter::Label& L) { (void)L; e.memReg(Emitter::LDRX, X0, X24, X10, UXTX, false); }, 0xF86A6B00, "ldr x0, [x24, x10]"},
        {[](Emitter& e, Emitter::Label& L) { (void)L; e.stpPre(X29, X30, SP, -96); }, 0xA9BA7BFD, "stp x29, x30, [sp, #-96]!"},
        {[](Emitter& e, Emitter::Label& L) { (void)L; e.ldpPost(X29, X30, SP, 96); }, 0xA8C67BFD, "ldp x29, x30, [sp], #96"},
        {[](Emitter& e, Emitter::Label& L) { (void)L; e.stp(X19, X20, SP, 16); }, 0xA90153F3, "stp x19, x20, [sp, #16]"},
        {[](Emitter& e, Emitter::Label& L) { (void)L; e.ldp(X19, X20, SP, 16); }, 0xA94153F3, "ldp x19, x20, [sp, #16]"},
        {[](Emitter& e, Emitter::Label& L) { (void)L; e.stpd(V8, V9, SP, 80); }, 0x6D0527E8, "stp d8, d9, [sp, #80]"},
        {[](Emitter& e, Emitter::Label& L) { (void)L; e.ldpd(V8, V9, SP, 80); }, 0x6D4527E8, "ldp d8, d9, [sp, #80]"},
        {[](Emitter& e, Emitter::Label& L) { (void)L; e.fmovd(V1, V2); }, 0x1E604041, "fmov d1, d2"},
        {[](Emitter& e, Emitter::Label& L) { (void)L; e.fmovToX(X1, V2); }, 0x9E660041, "fmov x1, d2"},
        {[](Emitter& e, Emitter::Label& L) { (void)L; e.fmovFromX(V1, X2); }, 0x9E670041, "fmov d1, x2"},
        {[](Emitter& e, Emitter::Label& L) { (void)L; e.fmovToW(X1, V2); }, 0x1E260041, "fmov w1, s2"},
        {[](Emitter& e, Emitter::Label& L) { (void)L; e.fmovFromW(V1, X2); }, 0x1E270041, "fmov s1, w2"},
        {[](Emitter& e, Emitter::Label& L) { (void)L; e.faddd(V1, V2, V3); }, 0x1E632841, "fadd d1, d2, d3"},
        {[](Emitter& e, Emitter::Label& L) { (void)L; e.fsubd(V1, V2, V3); }, 0x1E633841, "fsub d1, d2, d3"},
        {[](Emitter& e, Emitter::Label& L) { (void)L; e.fmuld(V1, V2, V3); }, 0x1E630841, "fmul d1, d2, d3"},
        {[](Emitter& e, Emitter::Label& L) { (void)L; e.fdivd(V1, V2, V3); }, 0x1E631841, "fdiv d1, d2, d3"},
        {[](Emitter& e, Emitter::Label& L) { (void)L; e.fmaddd(V1, V2, V3, V4); }, 0x1F431041, "fmadd d1, d2, d3, d4"},
        {[](Emitter& e, Emitter::Label& L) { (void)L; e.fmsubd(V1, V2, V3, V4); }, 0x1F439041, "fmsub d1, d2, d3, d4"},
        {[](Emitter& e, Emitter::Label& L) { (void)L; e.fnmaddd(V1, V2, V3, V4); }, 0x1F631041, "fnmadd d1, d2, d3, d4"},
        {[](Emitter& e, Emitter::Label& L) { (void)L; e.fnmsubd(V1, V2, V3, V4); }, 0x1F639041, "fnmsub d1, d2, d3, d4"},
        {[](Emitter& e, Emitter::Label& L) { (void)L; e.fnegd(V1, V2); }, 0x1E614041, "fneg d1, d2"},
        {[](Emitter& e, Emitter::Label& L) { (void)L; e.fabsd(V1, V2); }, 0x1E60C041, "fabs d1, d2"},
        {[](Emitter& e, Emitter::Label& L) { (void)L; e.fsqrtd(V1, V2); }, 0x1E61C041, "fsqrt d1, d2"},
        {[](Emitter& e, Emitter::Label& L) { (void)L; e.fcvtsd(V1, V2); }, 0x1E624041, "fcvt s1, d2"},
        {[](Emitter& e, Emitter::Label& L) { (void)L; e.fcvtds(V1, V2); }, 0x1E22C041, "fcvt d1, s2"},
        {[](Emitter& e, Emitter::Label& L) { (void)L; e.frintid(V1, V2); }, 0x1E67C041, "frinti d1, d2"},
        {[](Emitter& e, Emitter::Label& L) { (void)L; e.fcmpd(V1, V2); }, 0x1E622020, "fcmp d1, d2"},
        {[](Emitter& e, Emitter::Label& L) { (void)L; e.fcmpd0(V1); }, 0x1E602028, "fcmp d1, #0.0"},
        {[](Emitter& e, Emitter::Label& L) { (void)L; e.fcseld(V1, V2, V3, GE); }, 0x1E63AC41, "fcsel d1, d2, d3, ge"},
        {[](Emitter& e, Emitter::Label& L) { (void)L; e.scvtfdw(V1, X2); }, 0x1E620041, "scvtf d1, w2"},
        {[](Emitter& e, Emitter::Label& L) { (void)L; e.fcvtzswd(X1, V2); }, 0x1E780041, "fcvtzs w1, d2"},
        {[](Emitter& e, Emitter::Label& L) { (void)L; e.fadd2d(V1, V2, V3); }, 0x4E63D441, "fadd v1.2d, v2.2d, v3.2d"},
        {[](Emitter& e, Emitter::Label& L) { (void)L; e.fsub2d(V1, V2, V3); }, 0x4EE3D441, "fsub v1.2d, v2.2d, v3.2d"},
        {[](Emitter& e, Emitter::Label& L) { (void)L; e.fmul2d(V1, V2, V3); }, 0x6E63DC41, "fmul v1.2d, v2.2d, v3.2d"},
        {[](Emitter& e, Emitter::Label& L) { (void)L; e.fdiv2d(V1, V2, V3); }, 0x6E63FC41, "fdiv v1.2d, v2.2d, v3.2d"},
        {[](Emitter& e, Emitter::Label& L) { (void)L; e.fmla2d(V1, V2, V3); }, 0x4E63CC41, "fmla v1.2d, v2.2d, v3.2d"},
        {[](Emitter& e, Emitter::Label& L) { (void)L; e.fneg2d(V1, V2); }, 0x6EE0F841, "fneg v1.2d, v2.2d"},
        {[](Emitter& e, Emitter::Label& L) { (void)L; e.fabs2d(V1, V2); }, 0x4EE0F841, "fabs v1.2d, v2.2d"},
        {[](Emitter& e, Emitter::Label& L) { (void)L; e.fcvtn2s(V1, V2); }, 0x0E616841, "fcvtn v1.2s, v2.2d"},
        {[](Emitter& e, Emitter::Label& L) { (void)L; e.fcvtl2d(V1, V2); }, 0x0E617841, "fcvtl v1.2d, v2.2s"},
        {[](Emitter& e, Emitter::Label& L) { (void)L; e.movv(V1, V2); }, 0x4EA21C41, "mov v1.16b, v2.16b"},
        {[](Emitter& e, Emitter::Label& L) { (void)L; e.dup2d(V1, V2, 1); }, 0x4E180441, "dup v1.2d, v2.d[1]"},
        {[](Emitter& e, Emitter::Label& L) { (void)L; e.dup2d(V1, V2, 0); }, 0x4E080441, "dup v1.2d, v2.d[0]"},
        {[](Emitter& e, Emitter::Label& L) { (void)L; e.insd(V1, 1, V2, 0); }, 0x6E180441, "mov v1.d[1], v2.d[0]"},
        {[](Emitter& e, Emitter::Label& L) { (void)L; e.insd(V1, 0, V2, 1); }, 0x6E084441, "mov v1.d[0], v2.d[1]"},
        {[](Emitter& e, Emitter::Label& L) { (void)L; e.br(X1); }, 0xD61F0020, "br x1"},
        {[](Emitter& e, Emitter::Label& L) { (void)L; e.blr(X16); }, 0xD63F0200, "blr x16"},
        {[](Emitter& e, Emitter::Label& L) { (void)L; e.ret(); }, 0xD65F03C0, "ret"},
        {[](Emitter& e, Emitter::Label& L) { (void)L; e.brk(0xf00d); }, 0xD43E01A0, "brk #0xf00d"},
        {[](Emitter& e, Emitter::Label& L) { (void)L; e.nop(); }, 0xD503201F, "nop"},
        {[](Emitter& e, Emitter::Label& L) { (void)L; e.fmls2d(V1, V2, V3); }, 0x4EE3CC41, "fmls v1.2d, v2.2d, v3.2d"},
        {[](Emitter& e, Emitter::Label& L) { (void)L; e.fsqrt2d(V1, V2); }, 0x6EE1F841, "fsqrt v1.2d, v2.2d"},
        {[](Emitter& e, Emitter::Label& L) { (void)L; e.stp(ZR, ZR, X11, 16); }, 0xA9017D7F, "stp xzr, xzr, [x11, #16]"},
        {[](Emitter& e, Emitter::Label& L) { (void)L; e.andi(X9, X26, 0xFFFFFFE0); }, 0x121B6B49, "and w9, w26, #0xffffffe0"},
        {[](Emitter& e, Emitter::Label& L) { (void)L; e.eori(X9, X26, 0x80000000); }, 0x52010349, "eor w9, w26, #0x80000000"},
        {[](Emitter& e, Emitter::Label& L) { (void)L; e.cmpi(X10, 0x800000); }, 0x7160015F, "cmp w10, #0x800, lsl #12"},
        {[](Emitter& e, Emitter::Label& L) { (void)L; e.eori(X9, X9, 0x8000000000000000ull, true); }, 0xD2410129, "eor x9, x9, #0x8000000000000000"},
        {[](Emitter& e, Emitter::Label& L) { (void)L; e.andi(X9, X9, 0x7FFFFFFFFFFFFFFFull, true); }, 0x9240F929, "and x9, x9, #0x7fffffffffffffff"},
        {[](Emitter& e, Emitter::Label& L) { (void)L; e.orri(X9, X9, 0x8000000000000000ull, true); }, 0xB2410129, "orr x9, x9, #0x8000000000000000"},
        {[](Emitter& e, Emitter::Label& L) { (void)L; e.memReg(Emitter::LDRD, V1, X12, X11, UXTW, true); }, 0xFC6B5981, "ldr d1, [x12, w11, uxtw #3]"},
        {[](Emitter& e, Emitter::Label& L) { (void)L; e.memReg(Emitter::LDRX, X11, X23, X10, UXTW, true); }, 0xF86A5AEB, "ldr x11, [x23, w10, uxtw #3]"},
        {[](Emitter& e, Emitter::Label& L) { (void)L; e.fcseld(V0, V2, V0, MI); }, 0x1E604C40, "fcsel d0, d2, d0, mi"},
        {[](Emitter& e, Emitter::Label& L) { (void)L; e.csel(X10, X11, X10, VS); }, 0x1A8A616A, "csel w10, w11, w10, vs"},
        {[](Emitter& e, Emitter::Label& L) { (void)L; e.mem(Emitter::LDRSHW, X1, X2, 6); }, 0x79C00C41, "ldrsh w1, [x2, #6]"},
        {[](Emitter& e, Emitter::Label& L) { (void)L; e.subi(X22, X22, 64, true); }, 0xD10102D6, "sub x22, x22, #64"},
        {[](Emitter& e, Emitter::Label& L) { (void)L; e.cmpi(X22, 0, true); }, 0xF10002DF, "cmp x22, #0"},
        {[](Emitter& e, Emitter::Label& L) { (void)L; e.cmni(X1, 4095); }, 0x313FFC3F, "cmn w1, #4095"},
        {[](Emitter& e, Emitter::Label& L) { (void)L; e.mov(X1, ZR); }, 0x2A1F03E1, "mov w1, wzr"},
        {[](Emitter& e, Emitter::Label& L) { (void)L; e.ubfx(X11, X11, 24, 6); }, 0x5318756B, "ubfx w11, w11, #24, #6"},
        {[](Emitter& e, Emitter::Label& L) { (void)L; e.lsri(X9, X26, 28); }, 0x531C7F49, "lsr w9, w26, #28"},
        {[](Emitter& e, Emitter::Label& L) { (void)L; e.tbz(X10, 3, L); }, 0x3618000A, "tbz w10, #3, 0"},
        {[](Emitter& e, Emitter::Label& L) { (void)L; e.tbnz(X11, 18, L); }, 0x3790000B, "tbnz w11, #18, 0"},
        {[](Emitter& e, Emitter::Label& L) { (void)L; e.cbz(X11, L, true); }, 0xB400000B, "cbz x11, 0"},
        {[](Emitter& e, Emitter::Label& L) { (void)L; e.cbnz(X9, L); }, 0x35000009, "cbnz w9, 0"},
        {[](Emitter& e, Emitter::Label& L) { (void)L; e.bcond(HS, L); }, 0x54000002, "b.hs 0"},
        {[](Emitter& e, Emitter::Label& L) { (void)L; e.b(L); }, 0x14000000, "b 0"},
        {[](Emitter& e, Emitter::Label& L) { (void)L; e.addi(X17, X19, 4095, true); }, 0x913FFE71, "add x17, x19, #4095"},
        {[](Emitter& e, Emitter::Label& L) { (void)L; e.rev16(X10, X27); }, 0x5AC0076A, "rev16 w10, w27"},
        {[](Emitter& e, Emitter::Label& L) { (void)L; e.sxth(X27, X27); }, 0x13003F7B, "sxth w27, w27"},
        {[](Emitter& e, Emitter::Label& L) { (void)L; e.uxth(X27, X27); }, 0x53003F7B, "uxth w27, w27"},
    };
    int bad = 0;
    for (const Case& k : cases) {
        Emitter::Label L;
        const std::size_t at = e.size();
        e.bind(L);
        k.emit(e, L);
        u32 got = 0;
        if (e.size() != at + 4) {
            std::printf("FAIL %-40s emitted %zu bytes\n", k.text, e.size() - at);
            bad++;
            continue;
        }
        std::memcpy(&got, buf + at, 4);
        if (got != k.want) std::printf("FAIL %-40s got %08X want %08X\n", k.text, got, k.want), bad++;
    }
    // Logical immediates: every encodable value must encode to itself.
    auto decode = [](u32 N, u32 immr, u32 imms) -> long long {
        const u32 combined = (N << 6) | (~imms & 0x3F);
        int len = -1;
        for (int i = 6; i >= 0; i--)
            if (combined & (1u << i)) {
                len = i;
                break;
            }
        if (len < 1) return -1;
        const u32 size = 1u << len, levels = size - 1, S = imms & levels, R = immr & levels;
        if (S == levels) return -1;
        const unsigned long long welem = (S + 1 == 64) ? ~0ull : ((1ull << (S + 1)) - 1);
        const unsigned long long emask = size == 64 ? ~0ull : ((1ull << size) - 1);
        const unsigned long long rot = R ? (((welem >> R) | (welem << (size - R))) & emask) : welem;
        unsigned long long v = 0;
        for (u32 i = 0; i < 64; i += size) v |= rot << i;
        return static_cast<long long>(v);
    };
    int n = 0, badImm = 0;
    for (u32 N = 0; N < 2; N++)
        for (u32 immr = 0; immr < 64; immr++)
            for (u32 imms = 0; imms < 64; imms++) {
                const long long v = decode(N, immr, imms);
                if (v == -1) continue;
                n++;
                const s32 enc = encodeLogicalImm(static_cast<u64>(v), 64);
                if (enc < 0 || decode((enc >> 12) & 1, (enc >> 6) & 63, enc & 63) != v) badImm++;
            }
    std::printf("a64 encoder: %zu forms, %d wrong; logical immediates: %d values, %d wrong\n", sizeof(cases) / sizeof(cases[0]), bad, n, badImm);
    return bad || badImm ? 1 : 0;
}