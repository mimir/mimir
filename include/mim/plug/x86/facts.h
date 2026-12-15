#pragma once

#include <optional>

#include <mim/plug/mach/facts.h>
#include <mim/plug/mach/target.h>

#include "mim/plug/x86/insn_table.h"
#include "mim/plug/x86/x86.h"

namespace mim::plug::x86::insn {

/// The operand whose register the result of the two-address instruction @p base takes.
inline std::optional<size_t> tied(flags_t base) {
    if (auto f = mach::lookup(facts, base); f && f->tied >= 0) return size_t(f->tied);
    return {};
}

/// The operand whose register the result of the two-address instruction @p app takes.
/// `x86.rm f (m, a, addr)` and `x86.rrm f (m, a, b, addr)` overwrite `a` if `f` overwrites its first operand.
inline std::optional<size_t> tied(const App* app) {
    auto base = app->axm()->base();
    if (base != Annex::Base<rm> && base != Annex::Base<rrm>) return tied(base);
    if (tied(x86::op(app)) == 0) return 1;
    return {};
}

/// Does the two-address instruction @p base compute the same with its operands swapped?
inline bool commutes(flags_t base) {
    auto f = mach::lookup(facts, base);
    return f && f->commutes;
}

/// Does the instruction @p base leave the flags alone?
inline bool keeps_flags(flags_t base) {
    auto f = mach::lookup(facts, base);
    return f && f->keeps_flags;
}

/// Does the memory form or memory instruction @p app leave the flags alone?
inline bool keeps_flags(const App* app) {
    auto base = app->axm()->base();
    if (base == Annex::Base<rm> || base == Annex::Base<rrm> || base == Annex::Base<rm1> || base == Annex::Base<mr>)
        return keeps_flags(x86::op(app));
    return keeps_flags(base);
}

/// Adds the operands and results in fixed registers and the clobbered registers of the instruction @p base to @p c.
inline void fix(flags_t base, mach::Constraint& c) {
    for (const auto& f : fixed) {
        if (f.base != base) continue;
        if (f.kind == mach::Fixed::Operand) c.fixed.emplace_back(f.index, f.reg);
        if (f.kind == mach::Fixed::Result) c.results.emplace_back(f.index, f.reg);
        if (f.kind == mach::Fixed::Clobber) c.clobbers.emplace_back(f.reg);
    }
}

} // namespace mim::plug::x86::insn
