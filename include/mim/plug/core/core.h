#pragma once

#include <algorithm>
#include <bit>
#include <optional>

#include <mim/axm.h>
#include <mim/lam.h>
#include <mim/world.h>

#include "mim/plug/core/autogen.h"

namespace mim::plug::core {

constexpr u32 icmp_mask = 0b00011111; // low 5 bits encode X Y G L E as bits 4..0

/// @name Mode
///@{
/// What should happen if Idx arithmetic overflows?
enum class Mode : u64 {
    none = 0,      ///< Wrap around.
    nsw  = 1 << 0, ///< No Signed Wrap around.
    nuw  = 1 << 1, ///< No Unsigned Wrap around.
    nsuw = nsw | nuw,
};

/// Give Mode as mim::plug::core::Mode, mim::nat_t or const Def*.
using VMode = std::variant<Mode, nat_t, const Def*>;

/// mim::plug::core::VMode -> const Def*.
inline const Def* mode(World& w, VMode m) {
    if (auto def = std::get_if<const Def*>(&m)) return *def;
    if (auto nat = std::get_if<nat_t>(&m)) return w.lit_nat(*nat);
    return w.lit_nat(std::to_underlying(std::get<Mode>(m)));
}
///@}

/// The core.wrap that core.sat @p id clamps.
constexpr wrap wrapping(sat id) { return Annex::id<wrap>(Annex::base<wrap>() | flags_t(Annex::flags2sub(id))); }
/// The core.sat that clamps core.wrap @p id.
constexpr sat saturating(wrap id) { return Annex::id<sat>(Annex::base<sat>() | flags_t(Annex::flags2sub(id))); }
/// The core.div that may trap where core.divnz @p id yields ⊥.
constexpr div trapping(divnz id) { return Annex::id<div>(Annex::base<div>() | flags_t(Annex::flags2sub(id))); }
/// The core.divnz that yields ⊥ where core.div @p id may trap.
constexpr divnz nontrapping(div id) { return Annex::id<divnz>(Annex::base<divnz>() | flags_t(Annex::flags2sub(id))); }

/// The size of the smallest of `I8`, `I16`, `I32`, and `I64` that holds the values of `Idx s`.
inline nat_t widen_idx(nat_t s) { return Idx::bitwidth2size(std::max<u64>(8, std::bit_ceil(Idx::size2bitwidth(s)))); }

/// The literal size of the `Idx` @p type if it is no `Bool`, `I8`, `I16`, `I32`, or `I64`.
inline std::optional<nat_t> isa_odd_idx(const Def* type) {
    if (auto s = Idx::isa_lit(type); s && *s > 2 && *s < Idx::bitwidth2size(64) && widen_idx(*s) != *s) return s;
    return {};
}

inline const Def* zext(World& w, const Def* x) {
    return w.call(conv::u, Mode::none, w.lit_i64(), x);
} ///< Zero-extends @p x to `I64`.

/// The mode of the core.conv @p op.
inline const Def* conv_mode(const Def* op) { return op->as<App>()->decurry()->decurry()->decurry()->arg(); }

/// The mode of the core.wrap @p op.
inline const Def* wrap_mode(const Def* op) { return op->as<App>()->decurry()->decurry()->arg(); }

/// Is @p mode a literal that has @p flag?
inline bool has_flag(const Def* mode, Mode flag) {
    auto m = Lit::isa<Mode>(mode);
    return m && (std::to_underlying(*m) & std::to_underlying(flag)) == std::to_underlying(flag);
}

/// Does every value of the core.conv @p op fit into `Idx d`, by its mode's @p flag or by its source size?
inline bool conv_fits(const Def* op, Mode flag, nat_t d) {
    auto src = Idx::isa_lit(op->as<App>()->arg()->type());
    return has_flag(conv_mode(op), flag) || (src && *src != 0 && *src <= d);
}

/// `a / b` or `a % b` of @p id that a hardware division does not trap on: a divisor `0` or, if signed, `-1` becomes
/// `1`. `a / -1` is `0 - a`, which also serves for the ⊥ of `a / 0`.
inline const Def* guard_div(World& w, divnz id, const Def* a, const Def* b) {
    if (Lit::isa(b)) return w.call(id, Defs{a, b});
    auto t   = b->type();
    auto one = w.lit(t, 1);
    if (id == divnz::udiv || id == divnz::urem) return w.call(id, Defs{a, w.call(extrema::umax, Defs{b, one})});
    auto low = w.call(icmp::ule, Defs{w.call(wrap::add, Mode::none, Defs{b, one}), one});
    auto res = w.call(id, Defs{a, w.select(low, one, b)});
    if (id == divnz::srem) return res;
    return w.select(low, w.call(wrap::sub, Mode::none, Defs{w.lit(t, 0), a}), res);
}

/// Does core.icmp @p id give the same result on the canonical values of any `Idx s`?
inline bool is_unsigned(icmp id) {
    switch (id) {
        case icmp::f:
        case icmp::e:
        case icmp::ug:
        case icmp::uge:
        case icmp::ul:
        case icmp::ule:
        case icmp::ne:
        case icmp::t: return true;
        default: return false;
    }
}

/// The isa_odd_idx size whose modulus the core operation @p def depends on.
/// Neither core.wrap without unsigned wrap-around nor core.idx with a mode depends on it.
/// core.legalize_idx handles core.conv.u into such an `Idx` before it asks.
inline std::optional<nat_t> isa_odd_idx_op(const Def* def) {
    auto mode = [](const App* op) { return Lit::isa(op->decurry()->decurry()->arg()); };
    if (auto op = Axm::isa<wrap>(def)) {
        if (auto m = mode(op); m && (*m & std::to_underlying(Mode::nuw))) return {};
        return isa_odd_idx(def->type());
    }
    if (auto op = Axm::isa<idx>(def)) return mode(op) == 0 ? isa_odd_idx(def->type()) : std::nullopt;
    if (Axm::isa<bitcast>(def) || Axm::isa<sat>(def)) return isa_odd_idx(def->type());
    if (auto op = Axm::isa<conv>(def); op && op.id() == conv::s)
        return isa_odd_idx(def->type()).or_else([&] { return isa_odd_idx(op->arg()->type()); });
    if (auto op = Axm::isa<icmp>(def); op && !is_unsigned(op.id())) return isa_odd_idx(op->arg(2, 0)->type());
    if (auto op = Axm::isa<shr>(def); op && op.id() == shr::a) return isa_odd_idx(def->type());
    if (auto op = Axm::isa<extrema>(def); op && (op.id() == extrema::smin || op.id() == extrema::smax))
        return isa_odd_idx(def->type());
    if (Axm::isa<abs>(def)) return isa_odd_idx(def->type());
    if (auto op = Axm::isa<div>(def); op && (op.id() == div::sdiv || op.id() == div::srem))
        return isa_odd_idx(op->arg(2, 1)->proj(2, 0)->type());
    if (auto op = Axm::isa<divnz>(def); op && (op.id() == divnz::sdiv || op.id() == divnz::srem))
        return isa_odd_idx(def->type());
    return {};
}

/// @name core.trait
///@{
inline const Def* op(trait o, const Def* type) {
    World& w = type->world();
    return w.app(w.annex(o), type);
}

/// The memory layout of a Sigma or, if @p overlap, a Union of @p fields; `size` is not padded to `align`.
struct Layout {
    fe::Vector<u64> offsets;
    u64 size  = 0;
    u64 align = 1;
};

/// The Layout of @p fields, unless one of them has no literal size or alignment.
inline std::optional<Layout> layout(Defs fields, bool overlap = false) {
    auto res = Layout();
    for (auto t : fields) {
        auto a = Lit::isa<u64>(op(trait::align, t));
        auto s = Lit::isa<u64>(op(trait::size, t));
        if (!a || !s) return {};
        auto offset = overlap ? 0 : u64(fe::pad(res.size, *a));
        res.offsets.emplace_back(offset);
        res.align = std::max(res.align, *a);
        res.size  = std::max(res.size, offset + *s);
    }
    return res;
}
///@}

/// @name core.nat / core.wrap
///@{
inline const Def* op(nat id, const Def* a, const Def* b) { return a->world().call(id, Defs{a, b}); }
/// Gets Mode::none, as a rewrite cannot vouch for the original overflow flags.
inline const Def* op(wrap id, const Def* a, const Def* b) { return a->world().call(id, Mode::none, Defs{a, b}); }
///@}

/// @name core.pe
///@{
inline const Def* op(pe o, const Def* def) {
    World& w = def->world();
    return w.app(w.app(w.annex(o), def->type()), def);
}
///@}

/// @name core.bit2
///@{
/// Use like this: `a op b = tab[a][b]`
constexpr std::array<std::array<bool, 2>, 2> make_truth_table(bit2 id) {
    auto s = sub_t(id);
    return {{{(s & 0b0001) != 0, (s & 0b0010) != 0}, {(s & 0b0100) != 0, (s & 0b1000) != 0}}};
}
///@}

/// @name core.M
///@{

inline Lam* mut_con(World& w, nat_t a = 0) { return w.mut_con(w.call<M>(a)); } ///< Yields `con[core.M 0]`.

/// Yields `con[core.M 0, dom]`.
inline Lam* mut_con(const Def* dom) {
    World& w = dom->world();
    return w.mut_con({w.call<M>(0), dom});
}

/// If @p def is a `core.M`-typed value, yields its memory type `core.M a`; otherwise `nullptr`.
inline const App* isa_mem(const Def* def) { return Axm::isa<M>(def->type()); }

namespace detail {
inline const Def* mem_def(const Def* def, auto is_mem) {
    if (is_mem(def)) return def;
    if (def->isa<Arr>() || def->type()->isa<Arr>()) return {}; // don't look into possibly gigantic arrays
    if (def->num_projs() > 1)
        for (auto proj : def->projs())
            if (is_mem(proj)) return proj;
    return {};
}
} // namespace detail

/// Returns @p def if it is a `core.M a`, or else its first projection that is.
/// A memory is never nested deeper, which also keeps this from unfolding a recursive type.
inline const Def* mem_def(const Def* def) {
    return detail::mem_def(def, [](const Def* d) { return isa_mem(d) != nullptr; });
}

/// As above, but only a `core.M` of address space @p a.
inline const Def* mem_def(const Def* def, const Def* a) {
    return detail::mem_def(def, [a](const Def* d) {
        auto m = isa_mem(d);
        return m && m->arg() == a;
    });
}

/// The memory @p app acts on: the mem_def() of the last argument along its curried spine that has one.
inline const Def* op_mem(const App* app) {
    for (; app; app = app->callee()->isa<App>())
        if (auto mem = mem_def(app->arg())) return mem;
    return {};
}

/// @p def with the memory @p from in it replaced by @p to.
inline const Def* replace_mem(const Def* def, const Def* from, const Def* to) {
    if (def == from) return to;
    auto n = def->num_projs();
    if (n <= 1 || def->isa<Arr>() || def->type()->isa<Arr>()) return def;
    return def->world().tuple(DefVec(n, [&](size_t i) { return replace_mem(def->proj(n, i), from, to); }));
}

/// @p app acting on the memory @p to where its op_mem() was @p from.
inline const Def* with_mem(const App* app, const Def* from, const Def* to) {
    auto& w = app->world();
    if (mem_def(app->arg())) return w.app(app->callee(), replace_mem(app->arg(), from, to));
    if (auto callee = app->callee()->isa<App>()) return w.app(with_mem(callee, from, to), app->arg());
    return app;
}

/// Returns the memory argument of a function if it has one.
inline const Def* mem_var(Lam* lam) { return mem_def(lam->var()); }
/// Returns the memory argument of a function in address space @p a if it has one.
inline const Def* mem_var(Lam* lam, const Def* a) { return mem_def(lam->var(), a); }

/// Is @p type `core.M` or a Sigma with a `core.M` component?
inline bool has_mem_ty(const Def* type) {
    if (Axm::isa<M>(type)) return true;
    if (auto sigma = type->isa<Sigma>())
        return std::ranges::any_of(sigma->ops(), [](const Def* op) { return Axm::isa<M>(op); });
    return false;
}

/// Removes recusively all occurences of mem from a type (sigma).
inline const Def* strip_mem_ty(const Def* def) {
    auto& world = def->world();

    if (auto sigma = def->isa<Sigma>()) {
        DefVec new_ops;
        for (auto op : sigma->ops())
            if (auto new_op = strip_mem_ty(op); new_op != world.sigma()) new_ops.push_back(new_op);

        return world.sigma(new_ops);
    } else if (Axm::isa<M>(def)) {
        return world.sigma();
    }

    return def;
}
///@}

/// @name core.Ptr
///@{
inline const Def* pointee(const Def* ptr) {
    auto [pointee, _] = Axm::as<Ptr>(ptr->type())->args<2>();
    return pointee;
}
///@}

} // namespace mim::plug::core

namespace mim {

/// @name is_commutative/is_associative
///@{
// clang-format off
constexpr bool is_commutative(plug::core::nat  id) { return id == plug::core::nat ::add || id == plug::core::nat ::mul; }
constexpr bool is_commutative(plug::core::ncmp id) { return id == plug::core::ncmp::  e || id == plug::core::ncmp:: ne; }
constexpr bool is_commutative(plug::core::wrap id) { return id == plug::core::wrap::add || id == plug::core::wrap::mul; }
constexpr bool is_commutative(plug::core::sat  id) { return id == plug::core::sat ::add || id == plug::core::sat ::mul; }
constexpr bool is_commutative(plug::core::icmp id) { return id == plug::core::icmp::  e || id == plug::core::icmp:: ne; }
// clang-format on

constexpr bool is_commutative(plug::core::bit2 id) {
    auto tab = make_truth_table(id);
    return tab[0][1] == tab[1][0];
}

constexpr bool is_associative(plug::core::bit2 id) {
    switch (id) {
        case plug::core::bit2::t:
        case plug::core::bit2::xor_:
        case plug::core::bit2::and_:
        case plug::core::bit2::nxor:
        case plug::core::bit2::fst:
        case plug::core::bit2::snd:
        case plug::core::bit2::or_:
        case plug::core::bit2::f: return true;
        default: return false;
    }
}

// clang-format off
constexpr bool is_associative(plug::core::nat  id) { return is_commutative(id); }
constexpr bool is_associative(plug::core::ncmp id) { return is_commutative(id); }
constexpr bool is_associative(plug::core::icmp id) { return is_commutative(id); }
constexpr bool is_associative(plug::core::wrap id) { return is_commutative(id); }
// clang-format on
///@}

} // namespace mim

#ifndef DOXYGEN
template<>
struct fe::is_bit_enum<mim::plug::core::Mode> : std::true_type {};
#endif
