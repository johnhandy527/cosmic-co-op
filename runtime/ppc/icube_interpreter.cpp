#include "icube_interpreter.hpp"

#include <algorithm>
#include <cstring>

namespace g2c {

namespace {

bool fetchWord(const WiiMemory& mem, u32 pc, u32& word) {
    const u8* code = mem.codePtr(pc);
    if (!code) return false;
    u32 raw;
    std::memcpy(&raw, code, sizeof(raw));
    word = bswap32(raw);
    return true;
}

}  // namespace

bool ICubeInterpreter::canonicalRange(u32 addr, u32 len, u32& canonStart, u32& canonEnd) {
    // WiiMemory's region table: 0/8/C -> MEM1, 1/9/D -> MEM2, E -> locked cache, offset in the low
    // 28 bits. Mapping each region to its own base gives one address per physical byte.
    u32 base, size;
    switch (addr >> 28) {
    case 0x0:
    case 0x8:
    case 0xC: base = 0, size = WiiMemory::MEM1_SIZE; break;
    case 0x1:
    case 0x9:
    case 0xD: base = WiiMemory::MEM1_SIZE, size = WiiMemory::MEM2_SIZE; break;
    case 0xE: base = WiiMemory::MEM1_SIZE + WiiMemory::MEM2_SIZE, size = WiiMemory::LOCKED_CACHE_SIZE; break;
    default: return false;
    }
    const u32 off = addr & 0x0FFFFFFFu;
    if (off >= size || len == 0) return false;
    const u32 end = len > size - off ? size : off + len;  // (the spare bytes past a region's end)
    canonStart = base + off;
    canonEnd = base + end;
    return true;
}

ICubeInterpreter::ICubeInterpreter(Interpreter& interpreter)
    : mInterp(interpreter), c(interpreter.c), mDirect(kDirectSize / 4, nullptr), mPages(kPageCount),
      mPageBits((kPageCount + 63) / 64, 0) {
    mPreviousObserver = c.mem.setWriteObserver(this);
}

ICubeInterpreter::~ICubeInterpreter() {
    if (c.mem.writeObserver() == this) c.mem.setWriteObserver(mPreviousObserver);
}

void ICubeInterpreter::indexBlock(Block* block) {
    if (block->indexed) return;
    block->indexed = true;
    block->currentIndex = mCurrent.size();
    mCurrent.push_back(block);
    if (block->canonEnd <= block->canonStart) return;  // not in RAM (cannot happen for fetched code)
    const u32 first = block->canonStart >> kPageShift, last = (block->canonEnd - 1) >> kPageShift;
    for (u32 page = first; page <= last; ++page) {
        mPages[page].push_back(block);
        mPageBits[page >> 6] |= u64{1} << (page & 63);
    }
}

void ICubeInterpreter::unindexBlock(Block* block) {
    if (!block->indexed) return;
    block->indexed = false;
    const std::size_t index = block->currentIndex;
    Block* last = mCurrent.back();
    mCurrent[index] = last;
    last->currentIndex = index;
    mCurrent.pop_back();
    if (block->canonEnd <= block->canonStart) return;
    const u32 first = block->canonStart >> kPageShift, lastPage = (block->canonEnd - 1) >> kPageShift;
    for (u32 page = first; page <= lastPage; ++page) {
        std::vector<Block*>& blocks = mPages[page];
        for (std::size_t i = 0; i < blocks.size(); ++i) {
            if (blocks[i] != block) continue;
            blocks[i] = blocks.back();
            blocks.pop_back();
            break;
        }
        if (blocks.empty()) mPageBits[page >> 6] &= ~(u64{1} << (page & 63));
    }
}

void ICubeInterpreter::invalidateAll() {
    for (Block* block : mCurrent) {
        block->valid = false;
        block->indexed = false;
    }
    mCurrent.clear();
    for (std::vector<Block*>& blocks : mPages) blocks.clear();
    std::fill(mPageBits.begin(), mPageBits.end(), 0);
}

void ICubeInterpreter::invalidateRange(u32 addr, u32 len) {
    u32 start, end;
    if (!canonicalRange(addr, len, start, end)) return;
    const u32 first = start >> kPageShift, last = (end - 1) >> kPageShift;
    for (u32 page = first; page <= last; ++page) {
        if (!pageHasBlocks(page)) continue;  // the common case: an ordinary data store
        std::vector<Block*>& blocks = mPages[page];
        // Backwards: unindexing swaps the list's last entry (already visited) into slot i.
        for (std::size_t i = blocks.size(); i-- > 0;) {
            Block* block = blocks[i];
            if (start < block->canonEnd && block->canonStart < end) {
                block->valid = false;
                unindexBlock(block);
            }
        }
    }
}

void ICubeInterpreter::onGuestWrite(u32 addr, u32 len) {
    if (mPreviousObserver && mPreviousObserver != this) mPreviousObserver->onGuestWrite(addr, len);
    invalidateRange(addr, len);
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
        if (!canonicalRange(block->start, block->end - block->start, block->canonStart, block->canonEnd)) {
            block->canonStart = block->canonEnd = 0;
        }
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
    for (std::vector<Block*>& blocks : mPages) blocks.clear();
    std::fill(mPageBits.begin(), mPageBits.end(), 0);
    mStorage.clear();
}

}  // namespace g2c
