#include "audio_stretch.hpp"

#include <algorithm>
#include <cmath>

namespace g2c {

AudioStretch::AudioStretch(int sampleRate)
    : mSeq(std::max(64, sampleRate * 40 / 1000)), mOverlap(std::max(16, sampleRate * 8 / 1000)), mSeek(std::max(16, sampleRate * 15 / 1000)) {}

void AudioStretch::setTempo(double tempo) { mTempo = std::clamp(tempo, 0.5, 1.0); }

void AudioStretch::put(std::vector<std::int16_t>& out, float l, float r) {
    out.push_back(static_cast<std::int16_t>(std::lround(std::clamp(l, -32768.0f, 32767.0f))));
    out.push_back(static_cast<std::int16_t>(std::lround(std::clamp(r, -32768.0f, 32767.0f))));
}

std::size_t AudioStretch::heldFrames() const { return mIn.size() / kChannels + (mPrimed ? static_cast<std::size_t>(mOverlap) : 0); }

// The offset in 0..mSeek-1 where the input lines up best with the held tail: the highest
// normalised cross-correlation of the (mono) overlap regions.
int AudioStretch::bestOffset() const {
    int best = 0;
    double bestScore = -1e300;
    const float* in = mIn.data();
    for (int k = 0; k < mSeek; k++) {
        double corr = 0, energy = 1e-9;
        for (int i = 0; i < mOverlap; i++) {
            const float m = mMid[i * 2] + mMid[i * 2 + 1];
            const float x = in[(k + i) * 2] + in[(k + i) * 2 + 1];
            corr += static_cast<double>(m) * x;
            energy += static_cast<double>(x) * x;
        }
        const double score = corr / std::sqrt(energy);
        if (score > bestScore) bestScore = score, best = k;
    }
    return best;
}

void AudioStretch::process(const std::int16_t* in, std::size_t frames, std::vector<std::int16_t>& out) {
    if (!stretching() && !mPrimed && mIn.empty()) {  // pass-through
        out.insert(out.end(), in, in + frames * kChannels);
        return;
    }
    for (std::size_t i = 0; i < frames * kChannels; i++) mIn.push_back(static_cast<float>(in[i]));
    if (!stretching()) {  // stopped stretching: hand everything over and pass through from now
        flush(out);
        return;
    }
    if (!mPrimed) {
        if (mIn.size() < static_cast<std::size_t>(mOverlap) * kChannels) return;
        // The first tail is the first overlap of input, as it is: the output carries on from the
        // last passed-through sample.
        mMid.assign(mIn.begin(), mIn.begin() + mOverlap * kChannels);
        mIn.erase(mIn.begin(), mIn.begin() + mOverlap * kChannels);
        mPrimed = true;
        mTailPos = 0;
        mSkipFrac = 0.0;
    }
    const std::size_t need = static_cast<std::size_t>(mSeek + mSeq) * kChannels;
    while (mIn.size() >= need) {
        const int k = bestOffset();
        const float* x = mIn.data() + static_cast<std::size_t>(k) * kChannels;
        // cross-fade the held tail into the new sequence's start
        for (int i = 0; i < mOverlap; i++) {
            const float w = static_cast<float>(i) / static_cast<float>(mOverlap);
            put(out, mMid[i * 2] * (1 - w) + x[i * 2] * w, mMid[i * 2 + 1] * (1 - w) + x[i * 2 + 1] * w);
        }
        // the sequence's middle, as it is
        for (int i = mOverlap; i < mSeq - mOverlap; i++) put(out, x[i * 2], x[i * 2 + 1]);
        // its end becomes the next tail
        mMid.assign(x + static_cast<std::size_t>(mSeq - mOverlap) * kChannels, x + static_cast<std::size_t>(mSeq) * kChannels);
        // advance the input by tempo x the output just made (mSeq - mOverlap frames)
        const double skip = mTempo * (mSeq - mOverlap) + mSkipFrac;
        const std::size_t whole = static_cast<std::size_t>(skip);
        mSkipFrac = skip - static_cast<double>(whole);
        mTailPos = static_cast<std::size_t>(k + mSeq) - whole;
        mIn.erase(mIn.begin(), mIn.begin() + static_cast<std::ptrdiff_t>(whole * kChannels));
    }
}

void AudioStretch::flush(std::vector<std::int16_t>& out) {
    if (mPrimed) {
        for (int i = 0; i < mOverlap; i++) put(out, mMid[i * 2], mMid[i * 2 + 1]);
        // the input after the tail's source (what has not been played in any form)
        const std::size_t from = std::min(mTailPos * kChannels, mIn.size());
        for (std::size_t i = from; i + 1 < mIn.size(); i += 2) put(out, mIn[i], mIn[i + 1]);
    } else {
        for (std::size_t i = 0; i + 1 < mIn.size(); i += 2) put(out, mIn[i], mIn[i + 1]);
    }
    mIn.clear();
    mMid.clear();
    mPrimed = false;
    mTailPos = 0;
    mSkipFrac = 0.0;
}

}  // namespace g2c
