// Disc-free test of runtime/audio_stretch.cpp (the audio time-stretch used when the game runs slow).
// Checks: tempo 1 passes samples through untouched; at tempo 0.8 / 0.6 the output is 1/tempo as
// long, keeps the pitch (zero crossings of a 440 Hz tone) and has no clicks (sample-to-sample
// steps stay those of a sine); switching stretching on and off mid-stream loses no sound and
// stays click-free. Exit code 0 = all passed.

#include "audio_stretch.hpp"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <vector>

using g2c::AudioStretch;

namespace {

int gFails = 0;
void check(bool ok, const char* what, double got, double want) {
    std::printf("  %-52s %s (%.4g, want %.4g)\n", what, ok ? "ok" : "FAIL", got, want);
    if (!ok) gFails++;
}

constexpr int kRate = 32028;
constexpr double kAmp = 12000.0;

std::vector<std::int16_t> tone(std::size_t frames, double hz, std::size_t start = 0) {
    std::vector<std::int16_t> v(frames * 2);
    for (std::size_t i = 0; i < frames; i++) {
        const double t = static_cast<double>(start + i) / kRate;
        v[i * 2] = static_cast<std::int16_t>(std::lround(kAmp * std::sin(2 * M_PI * hz * t)));
        v[i * 2 + 1] = static_cast<std::int16_t>(std::lround(kAmp * 0.5 * std::sin(2 * M_PI * hz * t + 1.0)));
    }
    return v;
}

double zeroCrossHz(const std::vector<std::int16_t>& v, std::size_t from, std::size_t to) {
    int n = 0;
    for (std::size_t i = from + 1; i < to; i++) n += (v[(i - 1) * 2] < 0) != (v[i * 2] < 0);
    return n / 2.0 / (static_cast<double>(to - from) / kRate);
}

double maxStep(const std::vector<std::int16_t>& v) {
    double m = 0;
    for (std::size_t i = 2; i < v.size(); i++) m = std::max(m, std::fabs(static_cast<double>(v[i]) - v[i - 2]));
    return m;
}

// Feeds `frames` of a 440 Hz tone in chunks of `chunk` frames (as the DSP hands them over).
std::vector<std::int16_t> run(AudioStretch& s, std::size_t frames, std::size_t chunk, std::size_t& start) {
    std::vector<std::int16_t> out;
    for (std::size_t done = 0; done < frames; done += chunk) {
        const std::size_t n = std::min(chunk, frames - done);
        const std::vector<std::int16_t> in = tone(n, 440.0, start);
        start += n;
        s.process(in.data(), n, out);
    }
    return out;
}

}  // namespace

int main() {
    // a sine's largest step between samples, with a margin for rounding and the cross-fades
    const double sineStep = kAmp * 2 * M_PI * 440.0 / kRate;
    std::printf("audio stretch:\n");
    {
        AudioStretch s;
        std::size_t start = 0;
        const std::vector<std::int16_t> out = run(s, kRate, 160, start);
        const std::vector<std::int16_t> ref = tone(kRate, 440.0);
        check(out == ref, "tempo 1 passes samples through unchanged", static_cast<double>(out.size()), static_cast<double>(ref.size()));
    }
    for (double tempo : {0.8, 0.6}) {
        AudioStretch s;
        s.setTempo(tempo);
        std::size_t start = 0;
        const std::size_t frames = 3 * kRate;
        std::vector<std::int16_t> out = run(s, frames, 160, start);
        const double outFrames = static_cast<double>(out.size() / 2 + s.heldFrames() / tempo);
        char what[96];
        std::snprintf(what, sizeof what, "tempo %.1f: output 1/tempo as long", tempo);
        check(std::fabs(outFrames / (frames / tempo) - 1.0) < 0.03, what, outFrames, frames / tempo);
        std::snprintf(what, sizeof what, "tempo %.1f: pitch kept (Hz)", tempo);
        const double hz = zeroCrossHz(out, kRate / 10, out.size() / 2);
        check(std::fabs(hz - 440.0) < 440.0 * 0.02, what, hz, 440.0);
        std::snprintf(what, sizeof what, "tempo %.1f: no clicks (largest step)", tempo);
        const double st = maxStep(out);
        check(st < sineStep * 1.6, what, st, sineStep);
    }
    {
        // pass-through, then stretching, then pass-through again: nothing lost, nothing clicks
        AudioStretch s;
        std::size_t start = 0;
        std::vector<std::int16_t> out = run(s, kRate, 160, start);
        s.setTempo(0.75);
        std::vector<std::int16_t> mid = run(s, 2 * kRate, 160, start);
        s.setTempo(1.0);
        std::vector<std::int16_t> after = run(s, kRate, 160, start);
        out.insert(out.end(), mid.begin(), mid.end());
        out.insert(out.end(), after.begin(), after.end());
        const double want = kRate + 2.0 * kRate / 0.75 + kRate;
        check(std::fabs(out.size() / 2 / want - 1.0) < 0.03, "on and off mid-stream: length", out.size() / 2.0, want);
        check(maxStep(out) < sineStep * 1.6, "on and off mid-stream: no clicks (largest step)", maxStep(out), sineStep);
        // the last second is passed through: exactly the input's last second
        const std::vector<std::int16_t> ref = tone(kRate, 440.0, 3 * kRate);
        const bool tailSame = std::equal(ref.begin() + 2 * 4000, ref.end(), out.end() - (ref.size() - 2 * 4000));
        check(tailSame, "after stretching stops: input passes through again", tailSame, 1);
    }
    {
        AudioStretch s;
        s.setTempo(0.7);
        std::vector<std::int16_t> out;
        const std::vector<std::int16_t> in = tone(100, 440.0);
        s.process(in.data(), 100, out);
        s.flush(out);
        check(out.size() == in.size() && out == in, "flush before a whole sequence returns the input", out.size() / 2.0, 100);
    }
    std::printf("%s (%d failure(s))\n", gFails ? "FAILED" : "ALL PASSED", gFails);
    return gFails ? 1 : 0;
}
