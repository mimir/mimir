#pragma once

#include <array>
#include <string_view>
#include <utility>

#include <fe/span.h>

#include <mim/util/types.h>

namespace mim {
class Def;
class World;
} // namespace mim

/// The closed rewrite rules of a backend's isel plugin as C++; its `gen` writes them to the backend's `isel_rules.h`.
namespace mim::plug::mach::rules {

// clang-format off
#define MIM_MACH_RULE_WANTS(X) \
    X(Param) X(Lit) X(Reg) X(FReg) X(Imm) X(Sh) X(Log2) X(Mask) \
    X(RegImm) X(RegSh) X(RegMask) X(Pool) X(FRegPool) X(Base) X(Index) X(Addr) X(Scaled) X(Zx)
// clang-format on

/// What a rule wants of the term a meta variable matches; a Param is bound but no operand.
/// A Lit is a Param that must be a literal.
/// Reg is a general-purpose register, FReg a floating-point one, and Base/Index an address without/with an index.
/// Addr is either address form, and Scaled an index with its scale.
/// Zx is a general-purpose register that holds its value zero-extended, which `mach.zext` reads without an instruction.
/// Imm is a literal that fits the backend's immediates, Sh a literal shift count, which the machine masks.
/// Log2 is a literal power of two, which the rhs takes as its base-2 logarithm.
/// Mask is a literal that the backend's logical instructions encode.
/// RegImm, RegSh, and RegMask are a Reg, or an Imm, a Sh, and a Mask for a literal that is one.
/// Pool is a literal that the backend reads from its constant pool, and FRegPool an FReg or a Pool.
enum class Want : u8 {
#define X(w) w,
    MIM_MACH_RULE_WANTS(X)
#undef X
};

#define MIM_MACH_RULE_TYS(X) X(Reg) X(FReg) X(Base) X(Index) X(Scaled) X(Zx) X(Lit)

/// The non-terminal a rule yields by the type of its rhs: a register of either class, an address without/with an index,
/// `[I64, I2]`, or a register that holds its value zero-extended. Lit is no rule's type but that of a literal operand.
enum class Ty : u8 {
#define X(t) t,
    MIM_MACH_RULE_TYS(X)
#undef X
};

constexpr std::string_view name(Ty ty) {
    switch (ty) {
#define X(t) \
    case Ty::t: return #t;
        MIM_MACH_RULE_TYS(X)
#undef X
    }
    std::unreachable();
}

constexpr std::string_view name(Want want) {
    switch (want) {
#define X(w) \
    case Want::w: return #w;
        MIM_MACH_RULE_WANTS(X)
#undef X
    }
    std::unreachable();
}

/// Matches the root @p def with the commuting nodes in @p swap swapped and binds @p metas and @p refs.
using MatchFn = bool (*)(const Def* def, u32 swap, const Def** metas, const Def** refs);
/// Builds the rhs from @p holes, one per meta variable, already in the new world.
using BuildFn = const Def* (*)(World&, const Def* const* holes);
/// Evaluates the guard atoms that only the backend's normalizers decide on the literal @p holes, in the new world.
using CheckFn = bool (*)(World&, const Def* const* holes);

/// How the lhs refers to one of its inner nodes.
enum class Ref : u8 {
    Value, ///< As an operand of its owner, which nothing outside the match uses.
    Mem,   ///< By its memory, which only the match uses.
};

/// A ref of a matcher: its cover and how the lhs refers to it.
struct RefInfo {
    u8 cover;
    Ref kind;
};

/// An operand position of a matcher in preorder: meta variable or Value ref @p index of the node @p owner.
struct Use {
    u8 owner;
    u8 index;
    bool ref;
};

/// A matcher and the shape of its lhs; a cover's operands follow it in preorder.
struct Matcher {
    MatchFn fn;
    u32 uses;
    u8 num_uses;
    u32 refs;
    u8 num_refs;
    u8 num_covers;
};

/// A closed rule `lhs ↦ rhs`, whose metas want `num_metas` consecutive entries of `wants`.
struct Rewrite {
    std::string_view name;
    std::string_view insns; ///< The instructions its rhs builds, operands first; only for `-X <backend>:isel-dot=`.
    flags_t root;           ///< The axiom at the head of its lhs, or 0 for an Extract.
    Ty type;                ///< The non-terminal its rhs yields.
    const Matcher* match;
    BuildFn build;
    u32 wants;
    u8 num_metas;
    u32 swaps;      ///< The swaps of `match` that may yield another match.
    u32 copy_swaps; ///< Those of `swaps` whose operands differ only in a literal form (RegImm, FRegPool), which the
                    ///< normalizers put right.
    u64 tied;       ///< The meta variables that a two-address instruction of the rhs overwrites.
    flags_t tie;    ///< The instruction that overwrites them, which Target::untied may untie, or 0 for several.
    u8 maps;        ///< `k + 1` if the rhs replaces cover `k` as a whole, or 0.
    CheckFn check;  ///< The guard atoms left for isel, or `nullptr`.
};

/// The root of the rules whose lhs applies no axiom, in place of an axiom's flags: an Extract at a dynamic or at a
/// literal index, a Tuple, or a Pack.
enum class Other : u8 { Select, Lane, Tuple, Pack };

/// The rewrites `rewrites[first, first + num)` with the root axiom @p flags; `roots` is sorted by it.
struct Root {
    flags_t flags;
    u32 first;
    u32 num;
};

/// A conversion rule `x ↦ rhs`, whose lhs is all of its meta variables: a value of non-terminal `from` as one of `to`.
/// Its builder takes the `arity` projections of the value.
struct Conversion {
    std::string_view name;
    std::string_view insns; ///< As in Rewrite.
    Ty from, to;
    u8 arity;
    BuildFn build;
};

/// @name Costs
/// Shared by an isel plugin's `gen`, which checks the rule set with them, and isel.
///@{
inline constexpr u32 Inf = u32(-1);

#define X(_) +1
inline constexpr size_t Num_Tys = 0 MIM_MACH_RULE_TYS(X);
#undef X

constexpr u32 add(u32 a, u32 b) { return a == Inf || b == Inf ? Inf : a + b; }

/// Is a meta variable that @p w wants bound to its rewrite rather than an operand?
constexpr bool is_param(Want w) { return w == Want::Param || w == Want::Lit; }

/// Does a hole of type @p want take a literal rather than a replacement?
constexpr bool is_literal(Want want) {
    return want == Want::Imm || want == Want::Sh || want == Want::Log2 || want == Want::Mask || want == Want::Pool;
}

/// The literal form of a hole of type @p want, or @p want itself.
constexpr Want literal_of(Want want) {
    return want == Want::RegImm   ? Want::Imm
         : want == Want::RegSh    ? Want::Sh
         : want == Want::RegMask  ? Want::Mask
         : want == Want::FRegPool ? Want::Pool
                                  : want;
}

/// The register form of a hole of type @p want, or @p want itself.
constexpr Want reg_of(Want want) {
    return want == Want::FRegPool ? Want::FReg : literal_of(want) != want ? Want::Reg : want;
}

/// Does a value of non-terminal @p ty fill a hole of type @p want as it is?
constexpr bool fills(Ty ty, Want want) {
    switch (want) {
        case Want::Reg:
        case Want::RegImm:
        case Want::RegSh:
        case Want::RegMask: return ty == Ty::Reg;
        case Want::FReg:
        case Want::FRegPool: return ty == Ty::FReg;
        case Want::Base: return ty == Ty::Base;
        case Want::Index: return ty == Ty::Index;
        case Want::Addr: return ty == Ty::Base || ty == Ty::Index;
        case Want::Scaled: return ty == Ty::Scaled;
        case Want::Zx: return ty == Ty::Zx;
        default: return false;
    }
}

/// The register hole that a value of non-terminal @p ty fills.
constexpr Want reg_want(Ty ty) { return ty == Ty::FReg ? Want::FReg : Want::Reg; }

/// Is a value of non-terminal @p ty in the same register class as a hole of type @p want?
/// Conversions never cross between general-purpose and floating-point registers.
constexpr bool same_class(Ty ty, Want want) {
    if (want == Want::FReg || want == Want::FRegPool) return ty == Ty::FReg;
    return ty != Ty::FReg;
}

/// The cheapest chains of conversions between two non-terminals: their costs and each one's first conversion.
struct Chains {
    std::array<std::array<u32, Num_Tys>, Num_Tys> cost{};
    std::array<std::array<u32, Num_Tys>, Num_Tys> first{};
    /// The non-terminals of the backend: Reg, Lit, and those its conversions mention.
    std::array<bool, Num_Tys> used{};

    /// The closure of @p conversions, a range of Conversion-like rules with `from` and `to`, where `conv_cost(n)` is
    /// the cost of the `n`th.
    constexpr Chains(const auto& conversions, auto conv_cost) {
        for (size_t i = 0; i != Num_Tys; ++i)
            for (size_t j = 0; j != Num_Tys; ++j)
                cost[i][j] = i == j ? 0 : Inf, first[i][j] = Inf;
        used[size_t(Ty::Reg)] = used[size_t(Ty::Lit)] = true;
        u32 n                                         = 0;
        for (const auto& c : conversions) {
            used[size_t(c.from)] = used[size_t(c.to)] = true;
            if (auto& d = cost[size_t(c.from)][size_t(c.to)]; conv_cost(n) < d)
                d = conv_cost(n), first[size_t(c.from)][size_t(c.to)] = n;
            ++n;
        }
        for (size_t k = 0; k != Num_Tys; ++k)
            for (size_t i = 0; i != Num_Tys; ++i)
                for (size_t j = 0; j != Num_Tys; ++j)
                    if (auto c = add(cost[i][k], cost[k][j]); c < cost[i][j]) cost[i][j] = c, first[i][j] = first[i][k];
    }

    /// The non-terminal that @p from converts to most cheaply for a hole of type @p want, and the cost.
    constexpr std::pair<Ty, u32> target(Ty from, Want want) const {
        auto res = std::pair(from, Inf);
        for (size_t t = 0; t != Num_Tys; ++t)
            if (auto c = cost[size_t(from)][t]; fills(Ty(t), want) && c < res.second) res = {Ty(t), c};
        return res;
    }

    /// Cost of converting a replacement or operand of non-terminal @p from into a hole of type @p want.
    constexpr u32 conv(Ty from, Want want) const {
        if (is_literal(want)) return from == Ty::Lit ? 0 : Inf;
        return target(from, want).second;
    }

    /// Does every non-terminal of @p w's register class convert into a hole of type @p w, as an atomic rule's holes
    /// must?
    constexpr bool total(Want w) const {
        for (size_t t = 0; t != Num_Tys; ++t)
            if (used[t] && same_class(Ty(t), w) && conv(Ty(t), w) == Inf) return false;
        return true;
    }

    /// Does some non-terminal of the register class of a rule convert into a hole of type @p w?
    constexpr bool reachable(Want w) const {
        for (size_t t = 0; t != Num_Tys; ++t)
            if (Ty(t) != Ty::Lit && same_class(Ty(t), w) && conv(Ty(t), w) != Inf) return true;
        return false;
    }
};
///@}

/// The generated tables of one backend, as its `isel_rules.h` defines them.
/// The costs are per µarch of `archs`, whose first is the default.
struct Table {
    fe::View<Want> wants;
    fe::View<Use> uses;
    fe::View<RefInfo> refs;
    fe::View<Matcher> matchers;
    fe::View<Rewrite> rewrites;
    fe::View<Root> roots;
    fe::View<Conversion> conversions;
    fe::View<std::string_view> archs;
    fe::View<u32> costs;            ///< A row per rewrite: the summed instruction costs of its rhs.
    fe::View<u32> conversion_costs; ///< A row per conversion.
    fe::View<Chains> chains;        ///< One per µarch.
    size_t max_refs, max_covers, max_metas;

    u32 cost(const Rewrite& r, size_t arch) const { return costs[size_t(&r - rewrites.data()) * archs.size() + arch]; }
};

} // namespace mim::plug::mach::rules
