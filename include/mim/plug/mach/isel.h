#pragma once

#include <bit>
#include <memory>
#include <optional>

#include <pbqp/graph.h>

#include <mim/driver.h>
#include <mim/phase.h>
#include <mim/use.h>

#include "mim/plug/mach/rule_table.h"
#include "mim/plug/mach/target.h"

namespace mim::plug::mach {

/// @name Rules
/// A rule rewrites a pattern over `core`/`mach`/`math` into a backend's term; the holes of the pattern are typed.
///@{

using rules::Ty;
using rules::Want;

/// What a match needs of the operand @p def: a hole of type @p want or, if @p inner is set, that inner pattern node.
/// While matching, @p inner is one plus the index of its Cover; `analyze()` turns it into the id of the inner
/// alternative.
struct Demand {
    const Def* def;
    Want want    = Want::Reg;
    size_t inner = 0;

    bool operator==(const Demand&) const = default;
};

/// An inner node a match covers, with what it needs of its own operands.
struct Cover {
    const Def* def;
    size_t inner = 0;
    fe::Vector<Demand> demands;
    bool through = false; ///< The match only looks through it, since something else uses it.
};

/// An alternative of a PBQP node: a match rooted there, or the class of all matches covering it as the same inner node.
struct Alt {
    const rules::Rewrite* rule = nullptr; ///< `nullptr` for an inner alternative, whose id is its index plus one.
    fe::Vector<Demand> demands;
    fe::Vector<Cover> covers;
    DefVec metas;          ///< What the meta variables of its rule match.
    u32 copies    = 0;     ///< The operands its two-address instructions overwrite although something else uses them.
    u32 copy_cost = 0;     ///< The summed Target::copy_cost of their copies.
    bool dead     = false; ///< No register holds the node, since every match that reaches it looks through it.
};

using Alts = fe::Vector<Alt>;

///@}

/// A new ISel for the annex @p annex of a backend, with the rules @p table; compiled once into `libmim_mach`.
extern "C" MIM_EXPORT Phase* mim_mach_isel(World&, flags_t annex, const rules::Table& table);

/// Registers ISel with the rules @p table as the Phase of the backend's annex @p A.
template<class A>
void hook_isel(Flags2Phases& phases, const rules::Table& table) {
    fe::assert_emplace(phases, Annex::base<A>(), [&table](World& world, const App*) {
        return std::unique_ptr<Phase>(
            world.driver().GET_FUN_PTR("mach", mim_mach_isel)(world, Annex::base<A>(), table));
    });
}

/// Rewrites the `core`, `mach`, and `math` operations of a world that `mach.legalize` lowered into the
/// instructions of a backend by the rules of its generated rules::Table. Everything this phase does not know is an
/// error.
///
/// Selection is a cover of the program by matches of rules, found as a PBQP (Buchwald & Zwinkau, CASES 2010), where
/// the holes of a pattern are typed.
/// Every operation is a node; its alternatives are the matches rooted there and the inner nodes other matches cover it
/// with.
/// An edge prices the conversion between the type of the operand's rule and the type of the user's hole.
/// The first alternative of every node is an atomic rule, so choosing it everywhere is a valid cover.
class ISel : public RWPhase {
public:
    ISel(World& world, flags_t annex, const Target& target, const rules::Table& table)
        : RWPhase(world, annex)
        , target_(target)
        , table_(table) {}

private:
    /// @name Table
    ///@{
    fe::View<rules::Rewrite> rewrites(flags_t flags) const;
    std::optional<flags_t> root_of(const Def* def) const;
    Want want_of(const rules::Rewrite& r, size_t i) const { return table_.wants[r.wants + i]; }
    bool atomic(const rules::Rewrite& r) const;
    pbqp::Cost conv(Ty from, Want want) const;
    Ty leaf_ty(const Def* def) const;
    pbqp::Cost leaf(const Def* def, Want want) const { return conv(leaf_ty(def), want); }
    bool literal(const Def* def, Want want) const {
        if (want == Want::Pool) return is_lit(def) && !is_idiom(def);
        if (!Lit::isa(def)) return false;
        if (want == Want::Log2) return std::has_single_bit(Lit::as<u64>(def));
        if (want == Want::Mask) return target_.fits_mask(def);
        return want == Want::Sh || target_.fits_imm(def);
    }
    Want resolve(const Def* def, Want want) const;
    /// Is @p type a vector of several lanes in one register?
    bool is_lanes(const Def* type) const { return num_lanes(type) > 1 && target_.is_vec(type); }
    ///@}

    /// @name For Rules
    ///@{
    size_t uses(const Def* def) const { return uses_.num_uses(def); }
    size_t operands(const Def* def) const {
        auto n = fe::lookup(operands_, def);
        return n ? *n : 0;
    }
    /// Does overwriting @p def cost a copy, since something else uses it?
    /// The other uses of a parameter are mostly in other continuations, so it never does.
    bool overwritten(const Def* def) const;
    /// The memory operation of old_world() that @p def is the value of, if nothing else uses this value.
    const App* sole_value(const Def* def) const;
    /// The old_world() operand @p def as @p want in new_world().
    const Def* hole(const Def* def, Want want = Want::Reg);
    /// Builds the rhs of the rule of @p alt.
    const Def* build(const Alt& alt);
    ///@}

    bool analyze() final;
    /// Appends the matches rooted at @p def to @p alts.
    void match(const Def* def, Alts& alts);
    /// Appends the matches of @p rule rooted at @p root to @p alts.
    void append(const rules::Rewrite& rule, const Def* root, Alts& alts);
    /// Appends the match of @p rule rooted at @p root with the commuting nodes in @p swap swapped and yields its
    /// copies. A swap of `copy_swaps` only counts if it needs fewer copies than the @p rival without it.
    std::optional<u32>
    append(const rules::Rewrite& rule, const Def* root, u32 swap, std::optional<u32> rival, Alts& alts);
    /// The inner node the operand @p def of @p parent stands for, if nothing outside the match uses it.
    const App* sole(const Def* parent, const Def* def) const;
    /// Does the match @p alt meet the side condition of its rule?
    bool holds(const Alt& alt);
    /// The node Def @p def stands for: a memory operation stands for its value.
    const Def* key(const Def* def) const;
    class Dot; ///< Writes the nodes with their alternatives for `isel-dot`; those of a chosen match form a cluster.
    /// The chosen alternative of @p def, if it is a node.
    const Alt* choice(const Def* def) const { return fe::lookup(choices_, def); }
    /// The replacement of the node @p def as its rule built it.
    const Def* select(const Def* def);
    /// The replacement of @p def in registers, if @p def is a node.
    const Def* selected(const Def* def);
    /// The cheapest chain of conversion rules that turns a value of non-terminal @p from into @p want.
    fe::Vector<const rules::Conversion*> conversions(Ty from, Want want) const;
    /// @p x of non-terminal @p from as @p want, by the cheapest chain of conversion rules.
    const Def* convert(const Def* x, Ty from, Want want);

    const Def* rewrite_imm_App(const App*) final;
    const Def* rewrite_imm_Extract(const Extract*) final;
    const Def* rewrite_imm_Tuple(const Tuple*) final;
    const Def* rewrite_imm_Pack(const Pack*) final;

    const Target& target_;
    const rules::Table& table_;
    size_t arch_ = 0; ///< The µarch of `table_.archs` whose costs isel minimizes, Target::arch_index.
    UseMap uses_;
    DefMap<size_t> operands_; ///< How often a Def is the argument of an axiom.
    DefMap<Alts> alts_;
    DefVec metas_, refs_; ///< Scratch space of append().
    DefMap<const Alt*> choices_;
    Def2Def roots_; ///< inner node → root of the match covering it
    Def2Def repls_;
};

} // namespace mim::plug::mach
