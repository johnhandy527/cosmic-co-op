// Shared by every JIT backend and the interpreter-only build: the fallback histogram, its names, and
// where a block ends (jit_shared.hpp).
#include "jit.hpp"
#include "jit_shared.hpp"

#include <initializer_list>
#include <mutex>
#include <string>
#include <utility>

namespace g2c {

u64 gJitFallbackHist[65536] = {};

namespace {
std::mutex gJitStatusLock;
std::string gJitStatus = G2C_HAS_JIT ? "INTERP: JIT not enabled" : "INTERP: no JIT in this build";
}  // namespace

void setJitStatus(const std::string& s) {
    std::lock_guard<std::mutex> lock(gJitStatusLock);
    gJitStatus = s;
}

std::string jitStatus() {
    std::lock_guard<std::mutex> lock(gJitStatusLock);
    return gJitStatus;
}

// Primary opcode in the high bits, the extended opcode that tells instructions apart below.
u32 jitOpKey(u32 w) {
    const u32 op = w >> 26, xo10 = (w >> 1) & 0x3FF, xo5 = (w >> 1) & 0x1F, x6 = (w >> 1) & 0x3F;
    u32 sub = 0;
    if (op == 31 || op == 19) sub = xo10;
    else if (op == 59) sub = xo5;
    else if (op == 63) sub = xo5 >= 18 ? xo5 : xo10;  // A-form (frC in the xo bits) or X-form
    else if (op == 4) sub = (x6 == 6 || x6 == 7 || x6 == 38 || x6 == 39) ? x6 : xo5 >= 10 ? xo5 : xo10;
    return (op << 10) | sub;
}

std::string jitOpName(u32 key) {
    const u32 op = key >> 10, sub = key & 0x3FF;
    auto pick = [](u32 v, std::initializer_list<std::pair<u32, const char*>> names) -> const char* {
        for (const auto& [k, n] : names) {
            if (k == v) return n;
        }
        return nullptr;
    };
    const char* n = nullptr;
    switch (op) {
    case 3: n = "twi"; break;
    case 7: n = "mulli"; break;
    case 17: n = "sc"; break;
    case 46: n = "lmw"; break;
    case 47: n = "stmw"; break;
    case 56: n = "psq_l (quantized)"; break;
    case 57: n = "psq_lu (quantized)"; break;
    case 60: n = "psq_st (quantized)"; break;
    case 61: n = "psq_stu (quantized)"; break;
    case 4:
        n = pick(sub, {{6, "psq_lx"}, {7, "psq_stx"}, {38, "psq_lux"}, {39, "psq_stux"}, {10, "ps_sum0"}, {11, "ps_sum1"}, {12, "ps_muls0"},
                       {13, "ps_muls1"}, {14, "ps_madds0"}, {15, "ps_madds1"}, {18, "ps_div"}, {20, "ps_sub"}, {21, "ps_add"}, {23, "ps_sel"},
                       {24, "ps_res"}, {25, "ps_mul"}, {26, "ps_rsqrte"}, {28, "ps_msub"}, {29, "ps_madd"}, {30, "ps_nmsub"}, {31, "ps_nmadd"},
                       {0, "ps_cmpu0"}, {32, "ps_cmpo0"}, {64, "ps_cmpu1"}, {96, "ps_cmpo1"}, {40, "ps_neg"}, {72, "ps_mr"}, {136, "ps_nabs"},
                       {264, "ps_abs"}, {528, "ps_merge00"}, {560, "ps_merge01"}, {592, "ps_merge10"}, {624, "ps_merge11"}, {1014, "dcbz_l"}});
        break;
    case 59:
        n = pick(sub, {{18, "fdivs"}, {20, "fsubs"}, {21, "fadds"}, {22, "fsqrts"}, {24, "fres"}, {25, "fmuls"}, {28, "fmsubs"}, {29, "fmadds"},
                       {30, "fnmsubs"}, {31, "fnmadds"}});
        break;
    case 63:
        n = pick(sub, {{18, "fdiv"}, {20, "fsub"}, {21, "fadd"}, {22, "fsqrt"}, {23, "fsel"}, {25, "fmul"}, {26, "frsqrte"}, {28, "fmsub"},
                       {29, "fmadd"}, {30, "fnmsub"}, {31, "fnmadd"}, {0, "fcmpu"}, {32, "fcmpo"}, {12, "frsp"}, {14, "fctiw"}, {15, "fctiwz"},
                       {38, "mtfsb1"}, {40, "fneg"}, {64, "mcrfs"}, {70, "mtfsb0"}, {72, "fmr"}, {134, "mtfsfi"}, {136, "fnabs"}, {264, "fabs"},
                       {583, "mffs"}, {711, "mtfsf"}});
        break;
    case 19:
        n = pick(sub, {{0, "mcrf"}, {16, "bclr"}, {528, "bcctr"}, {50, "rfi"}, {150, "isync"}, {33, "crnor"}, {129, "crandc"}, {193, "crxor"},
                       {225, "crnand"}, {257, "crand"}, {289, "creqv"}, {417, "crorc"}, {449, "cror"}});
        break;
    case 31:
        n = pick(sub, {{0, "cmp"}, {32, "cmpl"}, {4, "tw"}, {20, "lwarx"}, {150, "stwcx."}, {24, "slw"}, {536, "srw"}, {792, "sraw"}, {824, "srawi"},
                       {339, "mfspr (time base / decrementer)"}, {467, "mtspr"}, {371, "mftb"}, {1014, "dcbz"}, {982, "icbi"}, {598, "sync"},
                       {146, "mtmsr"}, {83, "mfmsr"}, {210, "mtsr"}, {242, "mtsrin"}, {595, "mfsr"}, {659, "mfsrin"}, {534, "lwbrx"},
                       {662, "stwbrx"}, {790, "lhbrx"}, {918, "sthbrx"}, {533, "lswx"}, {597, "lswi"}, {661, "stswx"}, {725, "stswi"},
                       {512, "mcrxr"}, {310, "eciwx"}, {438, "ecowx"}, {306, "tlbie"}, {566, "tlbsync"}, {19, "mfcr"}, {144, "mtcrf"}});
        if (!n && (sub & 0x200)) {  // XO-form with OE set
            n = pick(sub & 0x1FF, {{266, "addo"}, {10, "addco"}, {138, "addeo"}, {202, "addzeo"}, {234, "addmeo"}, {40, "subfo"}, {8, "subfco"},
                                   {136, "subfeo"}, {200, "subfzeo"}, {232, "subfmeo"}, {104, "nego"}, {235, "mullwo"}, {459, "divwuo"},
                                   {491, "divwo"}});
        }
        if (!n) n = pick(sub & 0x1FF, {{459, "divwu (by 0 or overflow)"}, {491, "divw (by 0 or overflow)"}});
        break;
    default: break;
    }
    if (n) return n;
    if (op >= 32 && op <= 55) return "load/store op " + std::to_string(op) + " (update form)";
    return "op " + std::to_string(op) + " xo " + std::to_string(sub);
}


// Instructions that end a block when run through the interpreter: they may change the PC,
// the MSR, translation or code, or deliver an exception.
bool isTerminator(u32 w) {
    const u32 op = w >> 26;
    if (op == 16 || op == 18 || op == 17 || op == 3) return true;
    if (op == 19) {
        const u32 xo = (w >> 1) & 0x3FF;
        // CR logical ops and mcrf are plain register updates.
        return !(xo == 0 || xo == 257 || xo == 129 || xo == 289 || xo == 225 || xo == 33 || xo == 449 || xo == 417 || xo == 193);
    }
    if (op == 31) {
        const u32 xo = (w >> 1) & 0x3FF;
        if (xo == 467) {  // mtspr: blocks still end at system registers, keeping interrupt points stable
            const u32 spr = ((w >> 16) & 31) | (((w >> 11) & 31) << 5);
            return !(spr == 1 || spr == 8 || spr == 9 || (spr >= 912 && spr <= 919));
        }
        return xo == 146 || xo == 210 || xo == 242 || xo == 982 || xo == 4 || xo == 598;
    }
    return false;
}


}  // namespace g2c
