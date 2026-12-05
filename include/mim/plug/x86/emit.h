#pragma once

#include <array>
#include <map>

#include <mim/plug/mach/asm.h>

#include "mim/plug/x86/target.h"

namespace mim::plug::x86 {

/// Writes GNU assembler code (AT&T syntax) for the scheduled world; see AsmEmit for the output file.
/// Values live in the registers `mach.regalloc` assigned; jumps, calls, returns, and the entry are parallel copies.
class Emit : public mach::AsmEmit {
public:
    using mach::AsmEmit::AsmEmit;

    /// The index of the 16-byte constant (@p lo, @p hi) in the `.rodata` pool; allocated on first use.
    size_t pool(u64 lo, u64 hi) { return pool_.emplace(std::pair(lo, hi), pool_.size()).first->second; }
    /// The index of the 32-byte constant @p qs in its own pool.
    size_t pool32(std::array<u64, 4> qs) { return pool32_.emplace(qs, pool32_.size()).first->second; }
    /// The index of the vector literal @p c in the pool of vectors, which are as wide as they are aligned.
    size_t vpool(const Def* c) { return vpool_.emplace(c, vpool_.size()).first->second; }

private:
    void emit(std::ostream& os, Lam* fun, bool global) final;
    void finish(std::ostream& os) final;

    std::map<std::pair<u64, u64>, size_t> pool_;
    std::map<std::array<u64, 4>, size_t> pool32_;
    DefMap<size_t> vpool_;
};

} // namespace mim::plug::x86
