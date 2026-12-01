#pragma once

#include <algorithm>
#include <array>
#include <bit>
#include <string_view>

#include <fe/span.h>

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
inline const Facts* lookup(fe::View<Facts> facts, flags_t base) {
    auto i = std::ranges::lower_bound(facts, base, {}, &Facts::base);
    return i != facts.end() && i->base == base ? &*i : nullptr;
}

/// The LLVM opcodes that a backend's emit prints for an instruction in one form, for a register width of 8, 16, 32, and
/// 64 bits; empty for none, and `+` joins a sequence.
struct Opcodes {
    flags_t base;
    std::string_view form;
    std::array<std::string_view, 4> names;

    /// The opcode for a register width of @p w bits.
    constexpr std::string_view operator[](u64 w) const { return names[std::countr_zero(w / 8)]; }
};

/// The Opcodes of @p base in the form @p form in @p opcodes, which are sorted by base.
inline const Opcodes* lookup(fe::View<Opcodes> opcodes, flags_t base, std::string_view form) {
    for (auto i = std::ranges::lower_bound(opcodes, base, {}, &Opcodes::base); i != opcodes.end() && i->base == base;
         ++i)
        if (i->form == form) return &*i;
    return nullptr;
}

} // namespace mim::plug::mach
