#pragma once

#include <optional>

#include <mim/phase.h>
#include <mim/use.h>

#include <mim/plug/vec/vec.h>

#include "mim/plug/mach/target.h"

namespace mim::plug::mach {

/// Turns every `Nat` value, every pointer, and every function that is a value into an `I64`, so that instruction
/// selection only sees register types.
/// `Nat` literals stay `Nat` as type-level arguments and become `I64` only as values.
/// `mem.lea` becomes a `core.wrap.add` of the byte offset by the layout of `core.trait`, `mem.load`/`mem.store` become
/// `mach.load`/`mach.store` of each scalar and vector, `mem.mslot` becomes `mach.slot`, and the `Nat` operations become
/// their `I64` counterparts.
/// A vector of floats wider than Target::vec_bits() becomes a tuple of the widest vectors that fit and the remaining
/// lanes, and `vec.zip` over it a tuple of `vec.zip`s; a dynamic index into an array of more than two values becomes a
/// tree of selects on the bits of the index.
/// A vector comparison of floats or integers yields a `mach.Pred` with the width of their lanes, or one per chunk, as
/// does a `bit2` over such predicates and `vec.select` blends by one; a block parameter takes the predicate type of the
/// first jump to it, and coercion converts between widths by `mach.pwiden` and `mach.pnarrow` or through the `Bool`s
/// (`mach.pbits`, `mach.punbits`). `vec.bits`, `vec.unbits`, and an `or` or `and` of lanes of a predicate become
/// integer arithmetic on its bits.
class Legalize : public RWPhase {
public:
    Legalize(World& world, flags_t annex, const Target& target)
        : RWPhase(world, annex)
        , target_(target) {}

private:
    /// The lane @p j of the rewritten vector @p vec of @p n lanes, which Target::chunks splits into @p cs unless it is
    /// a parameter list.
    static const Def* lane(const Def* vec, u64 n, fe::View<u64> cs, u64 j);
    /// The vector of @p lanes, split into @p cs unless @p like has as many lanes.
    static const Def* group(World&, Defs lanes, fe::View<u64> cs, const Def* like);

    /// The core.sat @p id, signed if @p sign, of @p x and @p y, scalars or vectors of the old World, without
    /// saturation.
    const Def* desat(const Def* blame, core::sat id, bool sign, const Def* x, const Def* y);
    /// Does the Target compute the `vec.pzip` @p zip by a vector instruction, or by one per chunk?
    bool has_vop(Axm::IsA<vec::pzip, App> zip) const;
    /// The widening `core.conv` of @p zip register by register, or `nullptr` if the Target lacks a step.
    const Def* widen(Axm::IsA<vec::pzip, App> zip);
    /// Appends the registers of the lanes of the register @p v, extended to `Idx` @p d, to @p res, if the Target can.
    bool widen(const Def* v, bool sign, const Def* d, DefVec& res);
    /// The `vec.pzip` @p zip of a shift of integers by `‹n; c›` as `mach.vshl`, `mach.vshr`, or `mach.vsar` by `c`.
    const Def* uniform_shift(Axm::IsA<vec::pzip, App> zip);
    /// Does the old program only read lanes of the vector of integers that @p load yields, by literal indices?
    /// Then it loads them one by one instead.
    bool lanes_only(const App* load);
    /// The rewritten type of the function or continuation @p at of type @p pi, whose only parameter that stays a `Cn`
    /// is its return continuation; a return continuation itself, @p is_ret, has none.
    const Pi* fun_type(const Pi* pi, const Def* at, bool is_ret = false);
    /// The rewritten codomain of @p pi; a `Cn` there is what a curried function takes next and no value.
    const Def* codom(const Pi* pi) {
        auto res = pi->codom()->isa<Pi>();
        return res && !res->isa_mut() ? fun_type(res, res) : rewrite(pi->codom());
    }
    /// The `mach.code` of the rewritten function @p f, or its `mach.cont` if it does not return; a choice between
    /// functions chooses between their addresses.
    const Def* address(const Def* f);
    /// Bails unless the first parameter of the continuation @p at of type @p pi is its memory.
    void check_mem(const Pi* pi, const Def* at) const;
    /// The call or jump @p app of a function that is a value.
    const Def* indirect(const App* app, const Def* addr, const Def* arg);
    /// Are the rewritten @p args no type-level `Nat`s, such as a size bound by a Pi?
    bool is_value(const Def* args);
    /// The rewritten @p def with a `Nat` literal as `I64`.
    const Def* val(const Def* def);
    /// The rewritten array index @p i at register size.
    const Def* index(const Def* i);
    /// `core.mulrem` @p mr on `I64`: a product and a remainder, or doubling and adding modulo a modulus beyond 2^32.
    const Def* mulrem(const App* mr);
    /// The rewritten @p x of another size as @p type: a scalar zero-extended or truncated through its bits, or an array
    /// of integers packed little-endian; `nullptr` if neither applies.
    const Def* bitcast(const Def* type, const Def* x);
    /// `a / d` or `a % d` of @p id by a multiplication with a magic number where the normalizer leaves a division.
    const Def* div_const(core::divnz id, const Def* a, u64 d);
    /// `a / b` or `a % b` of @p id as the Target divides: by a literal through div_const(), at 32 bits for a narrower
    /// `a`, and guarded where the Target's division traps.
    const Def* divide(core::divnz id, const Def* a, const Def* b);
    /// The integer @p x at @p bits bits, sign-extended if @p sign.
    const Def* resize(bool sign, const Def* x, u64 bits, core::Mode mode = core::Mode::none);
    /// The element of the rewritten @p level at the old dynamic index @p i as a tree of selects.
    const Def* select_tree(DefVec level, const Def* i);
    /// `t#i` of the rewritten @p t of the old @p type at the old scalar index @p i: a lane of a split vector, a tree of
    /// selects for a dynamic index into more than two scalars or lanes.
    const Def* extract(const Def* type, const Def* t, const Def* i);
    /// `t#(is…)` of the rewritten @p t along the axes of the old @p types.
    const Def* extract(Defs types, const Def* t, Defs is);

    /// The type of a predicate on the lanes of the vector type @p vec of floats or integers: a `mach.Pred` of their
    /// width (1 for Target::mask_preds), or a Sigma of one per chunk if Target::chunks splits @p vec, with a single
    /// lane as `Bool`.
    const Def* pred_type(const Def* vec);
    /// The predicate @p pred of the old_world() as the pred_type() of the vector type @p vec.
    const Def* mask(const Def* vec, const Def* pred);
    /// Accesses the old_world() memory @p mem for a vector of the old_world() type @p vec under the predicate @p pred
    /// register by register, and yields the last memory and, for a load, the vector.
    /// `emit(T, mem, p, first, part)` accesses the chunk of type `T` from lane `first` on where `p` holds, whose lanes
    /// `part` takes from a vector of the old_world().
    const Def* access(const Def* vec, const Def* mem, const Def* pred, auto emit);
    /// The lane counts of the chunks of a predicate of @p type that pred_type() made.
    static std::optional<fe::Vector<u64>> pchunks(const Def* type);
    /// The chunk @p c, at lane @p first, of the rewritten vector @p v of @p n lanes that splits into @p cs unless it is
    /// a parameter list.
    static const Def* chunk(const Def* v, u64 n, fe::View<u64> cs, size_t c, u64 first);
    /// The lanes of the predicate @p p as `Bool`s.
    DefVec bools(const Def* p);
    /// Lane @p i of the predicate or predicates @p p as a `Bool`.
    const Def* bool_lane(const Def* p, u64 i);
    /// Lane @p j of the chunk @p chunk, a `mach.Pred` or a `Bool`, as a `Bool`.
    const Def* bool_of(const Def* chunk, u64 j);
    /// The lanes @p bs as a predicate of @p type; a chunk of the predicate @p like with the same lanes and type stays,
    /// and one of another width converts directly where repred() can.
    const Def* pred(const Def* type, Defs bs, const Def* like = nullptr);
    /// The `mach.Pred` of @p m lanes of @p bits bits from lane @p first on, by `mach.pwiden` or `mach.pnarrow` of the
    /// chunks @p srcs of another width or size, the first at lane @p start, or `nullptr` if the Target has no such
    /// conversion.
    const Def* repred(u64 bits, u64 m, u64 first, Defs srcs, u64 start);
    /// The predicate or the `Bool`s @p v as an `Idx s`, lane `i` as bit `i`.
    const Def* bits(const Def* v, const Def* s);
    /// The predicate that @p zip yields, if it compares floats or integers or combines predicates.
    const Def* predicate(Axm::IsA<vec::pzip, App> zip);
    /// The rewritten `vec.select` @p sel: blends by a predicate, or selects each lane.
    const Def* select(const App* sel);

    const Def* rewrite_imm_Nat(const Nat*) final { return new_world().type_i64(); }
    const Def* rewrite_imm_Bot(const Bot*) final;
    const Def* rewrite_imm_Lit(const Lit*) final;
    const Def* rewrite_imm_App(const App*) final;
    const Def* rewrite_imm_Extract(const Extract*) final;
    const Def* rewrite_imm_Arr(const Arr*) final;
    const Def* rewrite_imm_Pi(const Pi*) final;
    const Def* rewrite_mut_Pi(Pi*) final;
    const Def* rewrite_imm_Pack(const Pack*) final;
    const Def* rewrite_imm_Tuple(const Tuple*) final;
    const Def* rewrite_imm_Insert(const Insert*) final;
    const Def* rewrite_mut_Lam(Lam*) final;
    const Def* coerce_leaf(const Def*, const Def*) final;

    const Target& target_;
    std::optional<UseMap> uses_;
    /// The rewritten argument of the first jump to each Lam that is not rewritten yet.
    DefMap<const Def*> first_arg_;
    DefMap<const Def*> addrs_; ///< A function ↦ its address(), which is that of a wrapper.
};

} // namespace mim::plug::mach
