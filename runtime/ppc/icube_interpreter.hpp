#pragma once

// Portable iCube-style cached interpreter for Galaxy2Coop's Broadway runtime.
//
// iCube's Cached Interpreter compiles guest blocks into a stream of callbacks instead of
// translating them to host machine code. This adapter keeps that execution model, but uses
// Galaxy2Coop's CpuContext, WiiMemory, hooks and instruction semantics. It deliberately does not
// require Dolphin's Core::System, executable memory, or an ARM64 JIT.

#include "interpreter.hpp"

#include <algorithm>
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
    // when the write overlaps its guest instruction range (including physical/BAT aliases).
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
        std::vector<Operation> ops;
        bool valid = true;
        std::size_t currentIndex = 0;  // position in mCurrent, for O(1) removal
    };

    Block* compileBlock(u32 pc);
    void linkCurrent(Block* block);
    void unlinkCurrent(Block* block);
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
        Block* previous = cached;
        Block* block = compileBlock(pc);
        if (previous) {
            auto old = std::find(mCurrent.begin(), mCurrent.end(), previous);
            if (old != mCurrent.end()) mCurrent.erase(old);
        }
        if (!block) {
            if (cachedSlot) *cachedSlot = nullptr;
            return nullptr;
        }
        ++mBlocksCompiled;
        if (!cachedSlot) cachedSlot = &mOther.emplace(pc, block).first->second;
        *cachedSlot = block;
        linkCurrent(block);
        return block->ops.empty() ? nullptr : block;
    }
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
    static bool overlaps(u32 blockStart, u32 blockEnd, u32 writeAddr, u32 writeLen);

    Interpreter& mInterp;
    CpuContext& c;
    static constexpr u32 kDirectBase = 0x80000000u;
    static constexpr u32 kDirectSize = 0x00800000u;
    std::vector<Block*> mDirect;
    std::unordered_map<u32, Block*> mOther;
    std::vector<Block*> mCurrent;
    // Maps (region, 4 KiB physical page) to the blocks whose guest range touches that page, so
    // guest writes only visit blocks on the pages they actually touch.
    std::unordered_map<u64, std::vector<Block*>> mPageIndex;
    // Raw cache pointers stay stable while a block is in use. Retired blocks are reclaimed in
    // batches between run slices, never while the runner holds one.
    std::vector<std::unique_ptr<Block>> mStorage;
    WriteObserver* mPreviousObserver = nullptr;
    u64 mBlocksCompiled = 0;
};

}  // namespace g2c
