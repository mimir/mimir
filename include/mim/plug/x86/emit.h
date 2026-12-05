#pragma once

#include <mim/plug/mach/asm.h>

#include "mim/plug/x86/target.h"

namespace mim::plug::x86 {

/// Writes GNU assembler code (AT&T syntax) for the scheduled world; see AsmEmit for the output file.
/// Values live in the registers `mach.regalloc` assigned; jumps, calls, returns, and the entry are parallel copies.
class Emit : public mach::AsmEmit {
public:
    using mach::AsmEmit::AsmEmit;

private:
    void emit(std::ostream& os, Lam* fun, bool global) final;
};

} // namespace mim::plug::x86
