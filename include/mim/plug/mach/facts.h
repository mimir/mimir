#pragma once

#include <algorithm>
#include <span>

#include <mim/util/types.h>

namespace mim::plug::mach {

/// What a backend's `.mim` states about one of its instructions, keyed by the base of its axiom.
/// `<isel>.gen` writes them to `-X <isel>:facts=<file>`; an instruction without an entry has none of these facts.
struct Facts {
    flags_t base;
    s8 tied          = -1;    ///< The operand whose register the result of a two-address instruction takes, or -1.
    bool commutes    = false; ///< Does a two-address instruction compute the same with its operands swapped?
    bool keeps_flags = false; ///< Does it leave the flags alone?
};

/// An operand or result of an instruction in a given register, or a register that it clobbers.
struct Fixed {
    enum Kind : u8 { Operand, Result, Clobber };

    flags_t base;
    Kind kind;
    u8 index; ///< The operand or result; unused for a Clobber.
    u8 reg;   ///< The hardware encoding.
};

/// The Facts of @p base in @p facts, which are sorted by base.
inline const Facts* lookup(std::span<const Facts> facts, flags_t base) {
    auto i = std::ranges::lower_bound(facts, base, {}, &Facts::base);
    return i != facts.end() && i->base == base ? &*i : nullptr;
}

} // namespace mim::plug::mach
