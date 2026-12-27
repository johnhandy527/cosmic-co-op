#pragma once

// Time-stretch for the game's audio output (16-bit stereo), without changing its pitch.
//
// When the guest CPU cannot keep up (the iOS interpreter), the game makes its audio slower than
// real time: at 80 % speed, 0.8 s of sound a second. Played as it comes, the output runs dry over
// and over (gaps, crackle); resampled to fit, every sound would drop in pitch. This stretches it
// instead: SOLA (synchronised overlap-add), as SoundTouch does it. Sequences of 40 ms are taken
// from the input at a stride of tempo x their length and joined with an 8 ms cross-fade, each
// placed where it lines up best (a cross-correlation search over 15 ms) with the end of the last,
// so the output is 1/tempo times as long with the same pitch. At tempo 1 it passes the input
// through untouched.

#include <cstddef>
#include <cstdint>
#include <vector>

namespace g2c {

class AudioStretch {
public:
    static constexpr int kChannels = 2;
    // At 32 kHz (the Wii's DSP rate): 40 ms sequences, 8 ms cross-fades, a 15 ms search.
    explicit AudioStretch(int sampleRate = 32028);

    // 1 = pass through; below 1 the output is longer (0.5 = twice as long). Clamped to 0.5..1.
    void setTempo(double tempo);
    double tempo() const { return mTempo; }
    bool stretching() const { return mTempo < 1.0; }

    // Interleaved stereo in, interleaved stereo appended to out.
    void process(const std::int16_t* in, std::size_t frames, std::vector<std::int16_t>& out);
    // Everything held back (the search window and the pending cross-fade), appended to out; the
    // next process() starts fresh. Called when stretching stops, before pass-through resumes.
    void flush(std::vector<std::int16_t>& out);
    // Frames held back by the stretcher now (latency).
    std::size_t heldFrames() const;

private:
    int mSeq, mOverlap, mSeek;
    double mTempo = 1.0;
    std::vector<float> mIn;   // input frames not yet consumed (interleaved)
    std::vector<float> mMid;  // the last sequence's tail, to cross-fade with the next
    bool mPrimed = false;     // mMid holds a tail
    std::size_t mTailPos = 0; // input frame (in mIn) just past mMid's source: where a flush resumes
    double mSkipFrac = 0.0;
    int bestOffset() const;
    static void put(std::vector<std::int16_t>& out, float l, float r);
};

}  // namespace g2c
