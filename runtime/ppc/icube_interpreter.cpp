#include "icube_interpreter.hpp"

#include <algorithm>
#include <cstring>

namespace g2c {

namespace {

u32 regionOf(u32 addr) {
    switch (addr >> 28) {
    case 0x0:
    case 0x8:
    case 0xC: return 0x8;  // MEM1 and its cached/uncached aliases
    case 0x1:
    case 0x9:
    case 0xD: return 0x9;  // MEM2 and its aliases
    default: return addr >> 28;
    }
}

constexpr u32 kPageShift = 12;

// Calls fn with the page-index key of every 4 KiB physical page touched by [addr, addr + len).
template <typename Fn>
void forEachPage(u32 addr, u64 len, Fn fn) {
    const u64 phys = addr & 0x0FFFFFFFu;
    const u64 region = regionOf(addr);
    const u64 first = phys >> kPageShift;
    const u64 last = (phys + len - 1) >> kPageShift;
    for (u64 page = first; page <= last; ++page) fn((region << 32) | page);
}

bool fetchWord(const WiiMemory& mem, u32 pc, u32& word) {
    const u8* code = mem.codePtr(pc);
    if (!code) return false;
    u32 raw;
    std::memcpy(&raw, code, sizeof(raw));
    word = bswap32(raw);
    return true;
}

}  // namespace

ICubeInterpreter::ICubeInterpreter(Interpreter& interpreter)
    : mInterp(interpreter), c(interpreter.c), mDirect(kDirectSize / 4, nullptr) {
    mPreviousObserver = c.mem.setWriteObserver(this);
}

ICubeInterpreter::~ICubeInterpreter() {
    if (c.mem.writeObserver() == this) c.mem.setWriteObserver(mPreviousObserver);
}

void ICubeInterpreter::invalidateAll() {
    for (Block* block : mCurrent) block->valid = false;
}

void ICubeInterpreter::invalidateRange(u32 addr, u32 len) {
    if (len == 0) return;
    forEachPage(addr, len, [&](u64 key) {
        auto it = mPageIndex.find(key);
        if (it == mPageIndex.end()) return;
        for (Block* block : it->second) {
            if (overlaps(block->start, block->end, addr, len)) {
                block->valid = false;
            }
        }
    });
}

void ICubeInterpreter::linkCurrent(Block* block) {
    block->currentIndex = mCurrent.size();
    mCurrent.push_back(block);
    forEachPage(block->start, static_cast<u32>(block->end - block->start), [&](u64 key) {
        mPageIndex[key].push_back(block);
    });
}

void ICubeInterpreter::unlinkCurrent(Block* block) {
    forEachPage(block->start, static_cast<u32>(block->end - block->start), [&](u64 key) {
        auto it = mPageIndex.find(key);
        if (it == mPageIndex.end()) return;
        auto& blocks = it->second;
        auto pos = std::find(blocks.begin(), blocks.end(), block);
        if (pos != blocks.end()) {
            *pos = blocks.back();
            blocks.pop_back();
        }
        if (blocks.empty()) mPageIndex.erase(it);
    });
    const std::size_t index = block->currentIndex;
    Block* last = mCurrent.back();
    mCurrent[index] = last;
    last->currentIndex = index;
    mCurrent.pop_back();
}

void ICubeInterpreter::onGuestWrite(u32 addr, u32 len) {
    if (mPreviousObserver && mPreviousObserver != this) mPreviousObserver->onGuestWrite(addr, len);
    invalidateRange(addr, len);
}

bool ICubeInterpreter::overlaps(u32 blockStart, u32 blockEnd, u32 writeAddr, u32 writeLen) {
    if (writeLen == 0 || regionOf(blockStart) != regionOf(writeAddr)) return false;
    const u64 begin = blockStart & 0x0FFFFFFFu;
    const u64 end = blockEnd & 0x0FFFFFFFu;
    const u64 writeBegin = writeAddr & 0x0FFFFFFFu;
    const u64 writeEnd = writeBegin + writeLen;
    return writeBegin < end && begin < writeEnd;
}

bool ICubeInterpreter::isBranch(u32 word) {
    const u32 op = word >> 26;
    if (op == 18 || op == 16) return true;
    if (op != 19) return false;
    const u32 xo = (word >> 1) & 0x3FF;
    return xo == 16 || xo == 528;  // bclr / bcctr
}

bool ICubeInterpreter::isCacheable(u32 word) {
    const u32 op = word >> 26;
    switch (op) {
    case 14:  // addi
    case 15:  // addis
    case 12:  // addic
    case 13:  // addic.
    case 8:   // subfic
    case 7:   // mulli
    case 11:  // cmpwi
    case 10:  // cmpwi unsigned
    case 24:  // ori
    case 25:  // oris
    case 26:  // xori
    case 27:  // xoris
    case 28:  // andi.
    case 29:  // andis.
    case 20:  // rlwimi
    case 21:  // rlwinm
    case 23:  // rlwnm
    case 18:  // b / bl / ba / bla
    case 16:  // bc / bca / bcl / bcla
        return true;
    case 19: {
        const u32 xo = (word >> 1) & 0x3FF;
        switch (xo) {
        case 16:   // bclr
        case 528:  // bcctr
        case 0:    // mcrf
        case 257:  // crand
        case 129:  // crandc
        case 289:  // creqv
        case 225:  // crnand
        case 33:   // crnor
        case 449:  // cror
        case 417:  // crorc
        case 193:  // cxor
            return true;
        default:
            return false;  // rfi, isync and unknown supervisor operations stay generic
        }
    }
    case 31: {
        const u32 xo = (word >> 1) & 0x3FF;
        switch (xo) {
        case 266: case 778:  // add / addo
        case 40: case 552:   // subf / subfo
        case 104: case 616:  // neg / nego
        case 235: case 747:  // mullw / mullwo
        case 75: case 587:   // mulhw / mulhwo
        case 11: case 523:   // mulhwu
        case 491: case 1003: // divw / divwo
        case 459: case 971:  // divwu
        case 10: case 522:   // addc / addco
        case 138: case 650:  // adde / addeo
        case 202: case 714:  // addme / addmeo
        case 234: case 746:  // addze / addzeo
        case 8: case 520:    // subfc / subfco
        case 136: case 648:  // subfe / subfeo
        case 200: case 712:  // subfme / subfmeo
        case 232: case 744:  // subfze / subfzeo
        case 28:             // and
        case 60:             // andc
        case 444:            // or
        case 412:            // orc
        case 316:            // xor
        case 476:            // nand
        case 124:            // nor
        case 284:            // eqv
        case 24:             // slw
        case 536:            // srw
        case 26:             // cntlzw
        case 954:            // extsb
        case 922:            // extsh
        case 792:            // sraw
        case 824:            // srawi
        case 0:              // cmp
        case 32:             // cmpl
        case 19:             // mfcr
        case 144:            // mtcrf
            return true;
        default:
            return false;  // loads/stores, SPRs, MSR/SR, cache and trap operations
        }
    }
    default:
        return false;  // FP, paired singles, memory and system instructions use step()
    }
}

ICubeInterpreter::Block* ICubeInterpreter::compileBlock(u32 pc) {
    auto block = std::make_unique<Block>();
    block->start = pc;
    block->end = pc + 4;
    auto finish = [&block, this]() -> Block* {
        mStorage.push_back(std::move(block));
        return mStorage.back().get();
    };
    // An empty block is a negative cache entry: the ordinary step() path owns this PC. It still
    // has a range, so a hook or a code write can invalidate it and compile again later.
    if (mInterp.isHooked(pc)) return finish();
    u32 at = pc;
    constexpr std::size_t kMaxInstructions = 64;
    for (std::size_t i = 0; i < kMaxInstructions; ++i) {
        if (mInterp.isHooked(at)) break;
        u32 word;
        if (!fetchWord(c.mem, at, word)) return i == 0 ? nullptr : finish();
        block->ops.push_back({at, word, !isCacheable(word)});
        at += 4;
        block->end = at;
        if (isBranch(word)) break;
    }
    return finish();
}

void ICubeInterpreter::resetStorageIfNeeded() {
    constexpr std::size_t kMaxRetiredBlocks = 4096;
    if (mStorage.size() <= kMaxRetiredBlocks) return;
    // Called only at a run-slice boundary, when no block is executing.
    std::fill(mDirect.begin(), mDirect.end(), nullptr);
    mOther.clear();
    mCurrent.clear();
    mPageIndex.clear();
    mStorage.clear();
}

}  // namespace g2c
if (isBranch(word)) break;
    }
    return finish();
}

void ICubeInterpreter::resetStorageIfNeeded() {
    constexpr std::size_t kMaxRetiredBlocks = 4096;
    if (mStorage.size() <= kMaxRetiredBlocks) return;
    // Called only at a run-slice boundary, when no block is executing.
    std::fill(mDirect.begin(), mDirect.end(), nullptr);
    mOther.clear();
    mCurrent.clear();
    mStorage.clear();
}

}  // namespace g2c
