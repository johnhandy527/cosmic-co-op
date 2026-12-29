#pragma once

// Portable iCube-style cached interpreter for Galaxy2Coop's Broadway runtime.
//
// iCube's Cached Interpreter compiles guest blocks into a stream of callbacks instead of
// translating them to host machine code. This adapter keeps that execution model, but uses
// Galaxy2Coop's CpuContext, WiiMemory, hooks and instruction semantics. It deliberately does not
// require Dolphin's Core::System, executable memory, or an ARM64 JIT.

#include "interpreter.hpp"

#include <cstddef>
#include <memory>
#include <unordered_map>
#include <vector>

namespace g2c {

class ICubeInterpreter final : public WriteObserver {
public:
    explicit ICubeInterpreter(Interpreter& interpreter);
    ~ICubeInterpreter() override;

    Interpreter::Stop run(u64 maxInsns, u32 stopPc);
    void invalidateAll();
    void invalidateRange(u32 addr, u32 len);

    // WiiMemory calls this for writes which actually reach guest RAM. A block is invalidated only
    // when the write overlaps its guest instruction range (including physical/BAT aliases). A
    // write to a RAM page that holds no compiled block costs one bitmap test.
    void onGuestWrite(u32 addr, u32 len) override;

    u64 blocksCompiled() const { return mBlocksCompiled; }
    std::size_t cachedBlockCount() const { return mCurrent.size(); }

private:
    struct Operation {
        u32 pc = 0;
        u32 word = 0;
        bool fallback = false;  // execute through step(), which fetches and handles hooks/faults
    };
    struct Block {
        u32 start = 0;
        u32 end = 0;  // exclusive guest address
        // [canonStart, canonEnd): the same range in one alias-free RAM address space (MEM1, then
        // MEM2, then the locked cache), so 0x0/0x8/0xC (and 0x1/0x9/0xD) aliases compare equal.
        u32 canonStart = 0;
        u32 canonEnd = 0;
        std::vector<Operation> ops;
        bool valid = true;
        bool indexed = false;           // in mCurrent and the page index
        std::size_t currentIndex = 0;   // position in mCurrent, for O(1) removal
    };

    Block* compileBlock(u32 pc);
    Block** slot(u32 pc) {
        if ((pc & 3) == 0 && pc >= kDirectBase && pc < kDirectBase + kDirectSize) {
            return &mDirect[(pc - kDirectBase) / 4];
        }
        auto it = mOther.find(pc);
        return it == mOther.end() ? nullptr : &it->second;
    }
    Block* getBlock(u32 pc) {
        Block** cachedSlot = slot(pc);
        Block* cached = cachedSlot ? *cachedSlot : nullptr;
        if (cached && cached->valid) return cached->ops.empty() ? nullptr : cached;
        if (cached) unindexBlock(cached);  // (already unindexed when a write invalidated it)
        Block* block = compileBlock(pc);
        if (!block) {
            if (cachedSlot) *cachedSlot = nullptr;
            return nullptr;
        }
        ++mBlocksCompiled;
        if (!cachedSlot) cachedSlot = &mOther.emplace(pc, block).first->second;
        *cachedSlot = block;
        indexBlock(block);
        return block->ops.empty() ? nullptr : block;
    }
    void indexBlock(Block* block);
    void unindexBlock(Block* block);
    void resetStorageIfNeeded();
    void advanceTime(u64 before, u64& nextTick) {
        // Most instructions do not cross a timebase tick. Keep that common case inline; the
        // slow path also handles ticks and hooks which retire a different number of instructions.
        if (c.insns == before + 1 && c.insns != nextTick) return;
        advanceTimeSlow(before, nextTick);
    }
    void advanceTimeSlow(u64 before, u64& nextTick);

    static bool isCacheable(u32 word);
    static bool isBranch(u32 word);

    // Alias-free RAM addresses and their 4 KiB pages (see Block::canonStart).
    static constexpr u32 kPageShift = 12;
    static constexpr u32 kMem1Pages = WiiMemory::MEM1_SIZE >> kPageShift;
    static constexpr u32 kMem2Pages = WiiMemory::MEM2_SIZE >> kPageShift;
    static constexpr u32 kLcPages = (WiiMemory::LOCKED_CACHE_SIZE + (1u << kPageShift) - 1) >> kPageShift;
    static constexpr u32 kPageCount = kMem1Pages + kMem2Pages + kLcPages;
    // The canonical byte range [canonStart, canonEnd) of guest RAM [addr, addr + len), clamped to
    // its region; false if addr is not RAM (nothing compiled can live there).
    static bool canonicalRange(u32 addr, u32 len, u32& canonStart, u32& canonEnd);
    bool pageHasBlocks(u32 page) const { return (mPageBits[page >> 6] >> (page & 63)) & 1; }

    Interpreter& mInterp;
    CpuContext& c;
    static constexpr u32 kDirectBase = 0x80000000u;
    static constexpr u32 kDirectSize = 0x00800000u;
    std::vector<Block*> mDirect;
    std::unordered_map<u32, Block*> mOther;
    // Live (valid, indexed) blocks, and for each canonical page the live blocks overlapping it.
    // mPageBits mirrors "mPages[page] is not empty" so ordinary data stores skip the lists.
    std::vector<Block*> mCurrent;
    std::vector<std::vector<Block*>> mPages;
    std::vector<u64> mPageBits;
    // Raw cache pointers stay stable while a block is in use. Retired blocks are reclaimed in
    // batches between run slices, never while the runner holds one.
    std::vector<std::unique_ptr<Block>> mStorage;
    WriteObserver* mPreviousObserver = nullptr;
    u64 mBlocksCompiled = 0;
};

}  // namespace g2c
