#pragma once

#include <optional>

#include <mim/phase.h>

#include "mim/plug/mach/target.h"

namespace mim::plug::mach {

/// Turns every `Nat` value and every pointer into an `I64`, so that instruction selection only sees register types.
/// `Nat` literals stay `Nat` as type-level arguments and become `I64` only as values.
/// `mem.lea` becomes a `core.wrap.add` of the byte offset by the layout of `core.trait`, `mem.load`/`mem.store` become
/// `mach.load`/`mach.store` of each scalar and vector, `mem.mslot` becomes `mach.slot`, and the `Nat` operations become
/// their `I64` counterparts.
/// A vector of floats wider than Target::vec_bits() becomes a tuple of the widest vectors that fit and the remaining
/// lanes, and `vec.zip` over it a tuple of `vec.zip`s; a dynamic index into an array of more than two values becomes a
/// tree of selects on the bits of the index.
class Legalize : public RWPhase {
public:
    /// Without a backend, nothing is a vector, as in `lit/mach/legalize_index.mim`.
    Legalize(World& world, flags_t annex)
        : RWPhase(world, annex)
        , target_(static_cast<const Target*>(world.driver().isa_target())) {}

private:
    /// The lane counts of the registers that the vector @p type splits into, if it is wider than the Target's.
    std::optional<fe::Vector<nat_t>> chunks(const Def* type) const;
    /// The lane @p j of the rewritten vector @p vec of @p n lanes, which chunks() splits into @p cs unless it is a
    /// parameter list.
    static const Def* lane(const Def* vec, nat_t n, const fe::Vector<nat_t>& cs, nat_t j);
    /// The vector of @p lanes, split into @p cs unless @p like has as many lanes.
    static const Def* group(World&, Defs lanes, const fe::Vector<nat_t>& cs, const Def* like);

    /// Are the rewritten @p args no type-level `Nat`s, such as a size bound by a Pi?
    bool is_value(const Def* args);
    /// The rewritten @p def with a `Nat` literal as `I64`.
    const Def* val(const Def* def);
    /// The rewritten array index @p i at register size.
    const Def* index(const Def* i);

    /// Short-circuits a branch on `a ∨ b` or `a ∧ b` into branches on `a` and `b`, so isel branches on their flags.
    const Def* split(const Def* cond, const Def* ff, const Def* tt, const Def* arg);

    std::array<const Def*, 2> rewrite_filter_body(Lam*, Lam*) final;
    const Def* rewrite_imm_Nat(const Nat*) final { return new_world().type_i64(); }
    const Def* rewrite_imm_Lit(const Lit*) final;
    const Def* rewrite_imm_App(const App*) final;
    const Def* rewrite_imm_Extract(const Extract*) final;
    const Def* rewrite_imm_Arr(const Arr*) final;
    const Def* rewrite_imm_Pi(const Pi*) final;
    const Def* rewrite_imm_Pack(const Pack*) final;
    const Def* rewrite_imm_Tuple(const Tuple*) final;
    const Def* rewrite_imm_Insert(const Insert*) final;
    const Def* coerce_leaf(const Def*, const Def*) final;

    const Target* target_;
};

} // namespace mim::plug::mach
