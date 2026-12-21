#pragma once

#include <cassert>

#include <algorithm>
#include <array>
#include <ranges>
#include <string>
#include <string_view>
#include <utility>

#include <fe/enum.h>
#include <fe/span.h>
#include <fe/vector.h>

#include <mim/util/types.h>

namespace mim::plug::mach {

/// What `llvm-mca --instruction-tables` reports for an instruction on one µarch; all `0` without a model of it.
struct Cost {
    u16 latency;
    u16 uops;
    u16 rthroughput; ///< Reciprocal throughput in hundredths of a cycle.

    constexpr bool known() const { return uops != 0 || latency != 0 || rthroughput != 0; }
};

enum class OpcodeFlags : u8 {
    None        = 0,
    Commutes    = 1 << 0,
    MayLoad     = 1 << 1,
    MayStore    = 1 << 2,
    SideEffects = 1 << 3,
    CodeGenOnly = 1 << 4,
};

} // namespace mim::plug::mach

#ifndef DOXYGEN
// clang-format off
template<> struct fe::is_bit_enum<mim::plug::mach::OpcodeFlags> : std::true_type {};
// clang-format on
#endif

namespace mim::plug::mach {

/// One opcode of an LLVM target as `scripts/td2cpp.py` writes it to a backend's `catalog.h`, whose array `costs` holds
/// a row with its Cost per µarch of `archs`.
/// Operand lists are space-separated `kind:$name` pairs, registers and predicates space-separated TableGen names.
struct Opcode {
    std::string_view name;
    std::string_view asm_string; ///< GAS syntax (AT&T on x86), with `$operand` placeholders.
    std::string_view outs;
    std::string_view ins;
    s8 tied; ///< The input the first output is tied to, or -1.
    OpcodeFlags flags;
    std::string_view defs; ///< Implicitly defined registers.
    std::string_view uses; ///< Implicitly used registers.
    std::string_view predicates;
    std::string_view
        assembles_to; ///< The opcode the assembler picks for `asm_string` if another, such as for a CodeGenOnly twin.
    u8 size;          ///< Encoding size in bytes; `0` if the assembler took no instance.

    constexpr bool is(OpcodeFlags f) const { return fe::has_flag(flags, f); }
};

/// An alias of an Opcode that LLVM's printer prefers where the fixed operands of `ops` match.
struct Alias {
    std::string_view opcode;
    std::string_view asm_string;
    /// Per operand of the opcode: `kind:$name` if the alias names it, `=r` for the register with the encoding `r`, `#n`
    /// for the immediate `n`.
    std::string_view ops;
    u8 priority;
};

/// The names that LLVM's printer gives the registers of a class, by encoding; empty where the class has none.
using RegNames = std::array<std::string_view, 32>;

/// An operand kind of a catalog, as `scripts/td2cpp.py` classifies it.
struct Kind {
    static constexpr u8 No_Names = 255;

    std::string_view kind;
    u8 names;     ///< The RegNames at this index of a catalog's `reg_names` if it names a register, else `No_Names`.
    bool imm;     ///< An immediate, like AArch64's lane index and vector shift count.
    bool mem;     ///< A memory operand: x86's `i32mem` or the offset `uimm12s4` of AArch64's `[xN, #off]`.
    u16 reg_bits; ///< The bits of the register that it names, or 0.
    u16 mem_bits; ///< The bits of memory that it accesses if it says so, or 0.
};

/// The Kind @p kind of @p kinds, which are sorted by kind.
constexpr const Kind& lookup(fe::View<Kind> kinds, std::string_view kind) {
    auto i = std::ranges::lower_bound(kinds, kind, {}, &Kind::kind);
    assert(i != kinds.end() && i->kind == kind);
    return *i;
}

/// The name of the register @p r as an operand of the kind @p kind, by the @p names and @p kinds of a catalog.
constexpr std::string_view reg_name(fe::View<RegNames> names, fe::View<Kind> kinds, std::string_view kind, size_t r) {
    auto& k = lookup(kinds, kind);
    assert(k.names != Kind::No_Names && r < 32);
    auto res = names[k.names][r];
    assert(!res.empty());
    return res;
}

/// The Opcode named @p name in the @p opcodes of a catalog, which are sorted by name.
constexpr const Opcode* lookup(fe::View<Opcode> opcodes, std::string_view name) {
    auto i = std::ranges::lower_bound(opcodes, name, {}, &Opcode::name);
    return i != opcodes.end() && i->name == name ? &*i : nullptr;
}

/// The cost of the `+`-joined opcodes @p names on the µarch @p arch, where @p costs holds a row of @p num_archs per
/// opcode of @p opcodes: each one's `llvm-mca` latency plus one, so of two equally fast covers the shorter wins.
inline u32
opcode_cost(fe::View<Opcode> opcodes, fe::View<Cost> costs, size_t num_archs, std::string_view names, size_t arch) {
    u32 res = 0;
    for (auto name : names | std::views::split('+')) {
        auto op = lookup(opcodes, std::string_view(name));
        assert(op);
        res += costs[size_t(op - opcodes.data()) * num_archs + arch].latency + 1;
    }
    return res;
}

/// The space-separated words of @p list.
inline fe::Vector<std::string_view> words(std::string_view list) {
    auto res = fe::Vector<std::string_view>();
    for (auto word : list | std::views::split(' '))
        if (auto w = std::string_view(word); !w.empty()) res.emplace_back(w);
    return res;
}

/// The `(kind, name)` of each `kind:$name` in @p list; another word has an empty name.
inline fe::Vector<std::pair<std::string_view, std::string_view>> operands(std::string_view list) {
    auto res = fe::Vector<std::pair<std::string_view, std::string_view>>();
    for (auto w : words(list))
        if (auto colon = w.find(':'); colon != std::string_view::npos)
            res.emplace_back(w.substr(0, colon), w.substr(colon + 2));
        else
            res.emplace_back(w, std::string_view());
    return res;
}

/// The `(kind, name)` of each operand of @p op, its outputs first.
inline fe::Vector<std::pair<std::string_view, std::string_view>> operands(const Opcode& op) {
    auto res = operands(op.outs);
    for (auto o : operands(op.ins))
        res.emplace_back(o);
    return res;
}

/// The asm template @p s with each `$name` or `${name}` replaced by the text at its position in @p ops of @p texts.
inline std::string
fill(std::string_view s, fe::View<std::pair<std::string_view, std::string_view>> ops, fe::View<std::string> texts) {
    assert(ops.size() == texts.size());
    auto res = std::string();
    for (size_t j = 0; j != s.size();) {
        if (s[j] != '$') {
            res += s[j++];
            continue;
        }
        auto brace = s[++j] == '{';
        auto end   = brace ? s.find('}', j)
                           : s.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_", j);
        auto var   = s.substr(j + brace, std::min(end, s.size()) - j - brace);
        auto i     = std::ranges::find(ops, var, &std::pair<std::string_view, std::string_view>::second);
        assert(i != ops.end());
        res += texts[size_t(i - ops.begin())];
        j = brace ? end + 1 : std::min(end, s.size());
    }
    return res;
}

/// The asm template of @p op with each operand replaced by its text in @p texts, in the order of operands(op).
inline std::string fill(const Opcode& op, fe::View<std::string> texts) {
    return fill(op.asm_string, operands(op), texts);
}

/// The text of @p op through its alias of the highest priority in @p aliases, which are sorted by opcode, whose fixed
/// operands match: `fixed(i, w)` says whether the `i`-th operand is the register `=r` or the immediate `#n` @p w, and
/// `text(i, kind)` prints the `i`-th operand as one of the kind @p kind; operands that an alias names alike print
/// alike.
inline std::string print(const Opcode& op, fe::View<Alias> aliases, auto fixed, auto text) {
    auto i    = std::ranges::lower_bound(aliases, op.name, {}, &Alias::opcode);
    auto best = static_cast<const Alias*>(nullptr);
    for (; i != aliases.end() && i->opcode == op.name; ++i) {
        auto ws = operands(i->ops);
        auto ok = true;
        for (size_t k = 0; ok && k != ws.size(); ++k) {
            auto [kind, name] = ws[k];
            if (kind[0] == '=' || kind[0] == '#') {
                ok = fixed(k, kind);
            } else if (auto j = std::ranges::find(ws, name, &std::pair<std::string_view, std::string_view>::second);
                       j - ws.begin() < std::ptrdiff_t(k)) {
                ok = text(k, kind) == text(size_t(j - ws.begin()), kind);
            }
        }
        if (ok && (!best || i->priority > best->priority)) best = &*i;
    }
    auto ops   = best ? operands(best->ops) : operands(op);
    auto texts = fe::Vector<std::string>();
    for (size_t k = 0; k != ops.size(); ++k)
        texts.emplace_back(ops[k].second.empty() ? std::string() : text(k, ops[k].first));
    return fill(best ? best->asm_string : op.asm_string, ops, texts);
}

} // namespace mim::plug::mach
