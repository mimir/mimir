#pragma once

#include <mim/plug/mach/asm.h>

#include "mim/plug/arm/target.h"

namespace mim::plug::arm {

/// Writes GNU assembler code (AArch64 syntax) for the scheduled world; see AsmEmit for the output file.
/// Values live in the registers `mach.regalloc` assigned; jumps, calls, returns, and the entry are parallel copies.
class Emit : public mach::AsmEmit {
public:
    using mach::AsmEmit::AsmEmit;

    /// The index of the vector literal @p c in the `.rodata` pool; allocated on first use.
    size_t vpool(const Def* c) { return vpool_.emplace(c, vpool_.size()).first->second; }

private:
    void emit(std::ostream& os, Lam* fun, bool global) final;
    void finish(std::ostream& os) final;

    DefMap<size_t> vpool_;
};

} // namespace mim::plug::arm
