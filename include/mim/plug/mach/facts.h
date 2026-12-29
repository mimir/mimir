#pragma once

#include <algorithm>
#include <array>
#include <bit>
#include <functional>
#include <optional>
#include <string_view>

#include <fe/span.h>

#include <mim/util/types.h>

#include "mim/plug/mach/catalog.h"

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

    std::optional<size_t> tied_op() const { return tied < 0 ? std::nullopt : std::optional<size_t>(tied); }
};

/// An operand or result of an instruction in a given register, or a register that it clobbers.
struct Fixed {
    enum Kind : u8 { Operand, Result, Clobber };

    flags_t base;
    Kind kind;
    u8 index; ///< The operand or result; unused for a Clobber.
    u8 reg;   ///< The hardware encoding.
};

/// The registers of a class in the order of a calling convention.
struct RegList {
    u8 size                 = 0;
    std::array<u8, 16> regs = {};
};

/// The register file and C ABI of a backend, per register class `Gpr`, `Vec`, `Mask`, `Flags`, and `Stack`, whose entry
/// stays empty; see the tables of the same names in `x86_isel.mim`.
struct RegFile {
    std::array<u8, 5> num_regs      = {};
    std::array<u64, 5> reserved     = {}; ///< A bit per register.
    std::array<u64, 5> callee_saved = {}; ///< A bit per register.
    std::array<u16, 5> saved_bits   = {};
    std::array<RegList, 5> arg_regs = {};
    std::array<RegList, 5> ret_regs = {};
    std::array<u8, 5> c_ret_regs    = {};
    std::array<s8, 5> scratch       = {-1, -1, -1, -1, -1};
    s8 sret_reg                     = -1; ///< A `Gpr`.
};

/// What a backend does in one instruction; see the tables of the same names in `x86_isel.mim`.
struct Caps {
    u64 scales            = 0; ///< Bit `c` for the scale `c`.
    bool traps_div        = true;
    bool big_by_reference = false;
    bool stack_takes_regs = false;
};

/// The isel rules cover a `vec.pzip` of the operation @p op, or @p op itself for one of `mach`, given wide enough
/// registers; `gen` derives it from them.
struct VOp {
    flags_t op;
    u8 lanes;     ///< Bit `k` for lanes of `8 << k` bits.
    u16 vec_bits; ///< The least Target::vec_bits.
};

/// A row of the table `untie`: @p base becomes @p twin as the subtag @p how of `mach.untie` says.
struct Untie {
    flags_t base;
    flags_t twin;
    u8 how;
};

/// A row of the table `shares_flags`, whose readers are `share_readers[first, last)`, or any if empty.
struct Share {
    flags_t producer;
    flags_t setter;
    u8 how;  ///< The subtag of `mach.share`.
    u8 bits; ///< Bit `k` for a result of `8 << k` bits, at which the `rr` opcode of @p producer writes all of it.
    u16 first;
    u16 last;
};

/// The Facts of @p base in @p facts, which are sorted by base; none of them hold without an entry.
inline const Facts& lookup(fe::View<Facts> facts, flags_t base) {
    static constexpr Facts none = {};
    auto i                      = std::ranges::lower_bound(facts, base, {}, &Facts::base);
    return i != facts.end() && i->base == base ? *i : none;
}

/// The float format `(p, e)` of the lanes of a row of the table `vopcodes`; `{0, 0}` for a row of `opcodes`.
using Format = std::array<u8, 2>;

/// The width of the register that holds a value @p bits bits wide, rounded up to 8, 16, 32, or 64.
constexpr u64 reg_width_bits(u64 bits) { return std::bit_ceil(std::max<u64>(bits, 8)); }

/// The column of a value of @p w bits in a row of format @p f: registers of 8, 16, 32, and 64 bits for `opcodes`, and
/// one lane, 128, 256, and 512 bits for `vopcodes`.
constexpr size_t column(Format f, u64 w) {
    if (f == Format{}) return std::countr_zero(reg_width_bits(w) / 8);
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
    u8 pools      = 0; ///< Bit column() if the backend's emit reads a literal last operand at that width from its pool.

    /// The opcode for a value of @p w bits.
    constexpr std::string_view operator[](u64 w) const { return names[column(format, w)]; }
};

/// The form in which `print_insn` prints an instruction whose rows of opcodes, each with the form @p form, are @p rows:
/// `ri` for a literal last operand (@p lit), for one the memory form `rm`, else `rmx`, if @p mem admits it, `rr`, the
/// conversion @p conv, or else its only form; empty if none.
template<class Rows, class Proj, class Mem>
std::string_view pick_form(Rows&& rows, Proj form, bool lit, Mem&& mem, std::string_view conv) {
    auto has = [&](std::string_view f) { return !f.empty() && std::ranges::contains(rows, f, form); };
    if (lit && has("ri")) return "ri";
    if (auto m = has("rm") ? "rm" : "rmx"; lit && has(m) && mem(std::string_view(m))) return m;
    if (has("rr")) return "rr";
    if (has(conv)) return conv;
    auto first = std::ranges::begin(rows);
    if (first == std::ranges::end(rows)) return {};
    std::string_view only = std::invoke(form, *first);
    return std::ranges::all_of(rows, [&](const auto& r) { return std::invoke(form, r) == only; }) ? only : "";
}

/// Is @p base generic in the lane count, i.e., has a row of @p opcodes, which are sorted by base, a format?
inline bool is_vinsn(fe::View<Opcodes> opcodes, flags_t base) {
    auto rows = std::ranges::equal_range(opcodes, base, {}, &Opcodes::base);
    return std::ranges::any_of(rows, [](const Opcodes& row) { return row.format != Format{}; });
}

/// The Opcodes of @p base in the form @p form for lanes of format @p f in @p opcodes, which are sorted by base.
inline const Opcodes* lookup(fe::View<Opcodes> opcodes, flags_t base, std::string_view form, Format f = {}) {
    for (const auto& row : std::ranges::equal_range(opcodes, base, {}, &Opcodes::base))
        if (row.form == form && row.format == f) return &row;
    return nullptr;
}

/// The tables of a backend's `insn_table.h`.
struct Tables {
    fe::View<std::string_view> archs; ///< The µarchs of the cost tables.
    fe::View<Opcode> catalog;
    fe::View<Cost> costs;
    Copies copies;
    fe::View<Facts> facts;
    fe::View<Fixed> fixed;
    fe::View<Opcodes> opcodes;
    fe::View<Alias> aliases;
    fe::View<RegNames> reg_names;
    fe::View<Kind> kinds;
    RegFile reg_file;
    Caps caps;
    fe::View<u16> vec_bits; ///< Per µarch of archs.
    fe::View<u16> gathers;  ///< Per µarch of archs.
    fe::View<VOp> vops;
    fe::View<Untie> untie; ///< Sorted by base.
    fe::View<Share> shares;
    fe::View<flags_t> share_readers;
};

} // namespace mim::plug::mach
