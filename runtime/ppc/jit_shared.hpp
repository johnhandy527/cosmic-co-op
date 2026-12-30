#pragma once

// What both JIT backends (x86-64 jit.cpp, arm64 jit_arm64.cpp) share with the dispatcher's
// diagnostics: where a block ends. jit_common.cpp; the fallback histogram and its names are declared
// in jit.hpp.

#include "cpu.hpp"

#include <string>

namespace g2c {

// Instructions that end a block when run through the interpreter: they may change the PC,
// the MSR, translation or code, or deliver an exception.
bool isTerminator(u32 w);

// Records what jitStatus() reports (backends, when a Jit is made or found unusable).
void setJitStatus(const std::string& s);

}  // namespace g2c
