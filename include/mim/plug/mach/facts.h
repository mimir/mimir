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
    bool sized_by_op = false; ///< Does its opcode take the width and format of operand 0 rather than of its result?
    u8 num_ops       = 0;     ///< Its operands, `mach.Flags` included.
    u8 num_res       = 0;     ///< Its results, `mach.Flags` included.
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

/// The float format `(p, e)` of the lanes of a row of the table `vopcodes`; `{0, 0}` for a row of `opcodes`.
using Format = std::array<u8, 2>;

/// The column of a register width of @p w bits in a row of format @p f: 8, 16, 32, and 64 bits for `opcodes`, and one
/// lane, 128, 256, and 512 bits for `vopcodes`.
constexpr size_t column(Format f, u64 w) {
    if (f == Format{}) return std::countr_zero(w / 8);
    return w <= 64 ? 0 : std::countr_zero(w / 64);
}

/// The register copies that a backend's emit prints for the classes `Gpr`, `Vec`, and `Mask`, as the `vopcodes` of
/// one lane and 128, 256, and 512 bits; `Gpr` and `Mask` take the first.
using Copies = std::array<std::array<std::string_view, 4>, 3>;

/// The column of Copies of a value of @p bits bits, `0` unless it is a vector (`Target::value_bits`).
constexpr size_t copy_column(u64 bits) { return column({1, 0}, bits); }

/// The LLVM opcodes that a backend's emit prints for an instruction in one form, per column(); empty for none, and `+`
/// joins a sequence.
struct Opcodes {
    flags_t base;
    std::string_view form;
    std::array<std::string_view, 4> names;
    Format format = {};

    /// The opcode for a register width of @p w bits.
    constexpr std::string_view operator[](u64 w) const { return names[column(format, w)]; }
};

/// Is @p base generic in the lane count, i.e., has a row of @p opcodes, which are sorted by base, a format?
inline bool is_vinsn(fe::View<Opcodes> opcodes, flags_t base) {
    auto rows = std::ranges::equal_range(opcodes, base, {}, &Opcodes::base);
    return std::ranges::any_of(rows, [](const Opcodes& row) { return row.format != Format{}; });
}

/// The Opcodes of @p base in the form @p form for lanes of format @p f in @p opcodes, which are sorted by base.
inline const Opcodes* lookup(fe::View<Opcodes> opcodes, flags_t base, std::string_view form, Format f = {}) {
    for (auto i = std::ranges::lower_bound(opcodes, base, {}, &Opcodes::base); i != opcodes.end() && i->base == base;
         ++i)
        if (i->form == form && i->format == f) return &*i;
    return nullptr;
}

} // namespace mim::plug::mach
