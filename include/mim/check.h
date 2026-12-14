#pragma once

#include <ankerl/unordered_dense.h>

#include "mim/def.h"
#include "mim/seal.h"

namespace mim {

class Prod;
class Seq;

/// This node is a hole in the IR that is inferred by its context later on.
/// It is modelled as a *mutable* Def.
/// A successful inference sets Hole::op to the inferred Def, which also becomes its Def::find representative.
/// @note Hole%s are not type-checked as they are used during type-checking - causing a chicken-and-egg problem.
class Hole : public Def, public Setters<Hole> {
private:
    Hole(const Def* type)
        : Def(Node, type, 1, 0) {}

public:
    using Setters<Hole>::set;

    const Def* op() const { return Def::op(0); }

    /// Solves this Hole with @p op; set only once, since Def::find path-compresses instead.
    Hole* set(const Def* op);

    /// If unset, explode to Tuple.
    /// @returns the new Tuple, or `this` if unsuccessful.
    const Def* tuplefy(nat_t);

    /// @name isa
    ///@{
    static const Def* isa_set(const Def* def) {
        if (auto hole = def->isa<Hole>(); hole && hole->is_set()) return hole->op();
        return nullptr;
    }

    static Hole* isa_unset(const Def* def) {
        if (auto hole = def->isa_mut<Hole>(); hole && !hole->is_set()) return hole;
        return nullptr;
    }
    ///@}

    static constexpr auto Node      = mim::Node::Hole;
    static constexpr size_t Num_Ops = 1;

private:
    friend class World;
    friend class Check;
};

/// The outcome of mim::alpha, which holds the two Def%s it compared.
class Alpha {
public:
    Alpha(const Def* d1, const Def* d2)
        : d1_(d1)
        , d2_(d2) {}

    /// α-equivalent: the same pointer, which no later forward changes.
    explicit operator bool() const { return d1_ == d2_; }
    /// Not α-equivalent: both are Sealer::is_settled, so no later forward merges them.
    bool different() const;
    /// Undecided: one side is unsettled and may still merge with the other.
    bool unknown() const { return d1_ != d2_ && !different(); }

private:
    const Def* d1_;
    const Def* d2_;
};

/// Brings @p d1 and @p d2 up to date via Def::rewire and Def::find in place and compares them by pointer.
/// Never solves a Hole.
Alpha alpha(const Def*& d1, const Def*& d2);

/// Like above, but updates only an argument that is a `const Def*` lvalue, as updating may change the node.
template<class D1, class D2>
Alpha alpha(D1&& d1, D2&& d2) {
    const Def* a = d1;
    const Def* b = d2;
    auto res     = alpha(a, b);
    if constexpr (std::is_same_v<D1, const Def*&>) d1 = a;
    if constexpr (std::is_same_v<D2, const Def*&>) d2 = b;
    return res;
}

class Check {
public:
    explicit Check(World& world)
        : world_(world) {}

    World& world() { return world_; }

    /// Structural equality that solves Hole%s on the way; two *free* but *different* Var%s unify.
    static bool unify(const Def* d1, const Def* d2) {
        if (d1 == d2) return true;
        auto checker = Check(d1->world());
        if (!checker.unify_(d1, d2)) return false;
        checker.commit();
        return true;
    }

    /// Can @p value be assigned to sth of @p type?
    /// @note This is different from `equiv(type, value->type())` since @p type may be dependent.
    [[nodiscard]] static const Def* coerce(const Def* type, const Def* value) {
        if (type == value->type()) return value;
        auto checker = Check(type->world());
        auto res     = checker.coerce_(type, value);
        if (res) checker.commit();
        return res;
    }

    /// Yields `defs.front()`, if all @p defs are mim::alpha-equivalent and `nullptr` otherwise.
    static const Def* is_uniform(Defs defs);

private:
#ifdef MIM_ENABLE_CHECKS
    template<class R = bool>
    R fail();
#else
    template<class R = bool>
    R fail() {
        return {};
    }
#endif

    [[nodiscard]] const Def* coerce_(const Def* type, const Def* value);
    [[nodiscard]] bool unify_(const Def* d1, const Def* d2);
    [[nodiscard]] bool unify_impl_(const Def* d1, const Def* d2);

    /// Fast path for unify_ that needs neither binders_ nor memo_ and hence doesn't allocate.
    /// @returns `std::nullopt`, if the full unify_impl_ machinery is needed.
    [[nodiscard]] std::optional<bool> try_unify_(const Def* d1, const Def* d2);

    [[nodiscard]] bool check(const Prod*, const Def*);
    [[nodiscard]] bool check(const Seq*, const Seq*);
    [[nodiscard]] bool check(Hole*, const Def*);
    [[nodiscard]] bool check_rank(const Seq*, Hole* rank, const Def*);
    [[nodiscard]] bool check1(const Seq*, const Def*);
    [[nodiscard]] bool check(Seq*, const Seq*);
    [[nodiscard]] bool check(const LMax*, const Def*);
    [[nodiscard]] bool check(const LSucc*, const Def*);
    void commit(); ///< Hands deferred_ over to World::postpone once the whole check has succeeded.

    /// Symmetric key for the unify_ memo: the two gids packed into one u64, smaller first.
    /// Canonicalizing by gid is what lets unify_ get away with a single probe.
    static constexpr u64 memo_key(const Def* d1, const Def* d2) noexcept {
        auto g1 = u64(d1->gid()), g2 = u64(d2->gid());
        return g1 < g2 ? g1 << 32 | g2 : g2 << 32 | g1;
    }

    using Binders = MutMap<const Def*>;
    std::pair<Binders::iterator, bool> bind(Def* mut, const Def* d);

    World& world_;
    Binders binders_;
    Vars bound_; ///< Var%s of all binders_; these are the Var%s subject to renaming.
    ankerl::unordered_dense::set<u64> memo_;
    ankerl::unordered_dense::set<u64> assumed_; ///< memo_key%s of mutables without Var%s assumed to unify.
    bool pair(const Def* d1, const Def* d2);    ///< Pairs two binders; `false` if they were paired already.
    bool is_paired(const Def* b1, const Def* b2);

    struct Append {
        void operator()(DefVec& v, DefVec&& w) const { v.insert(v.end(), w.begin(), w.end()); }
    };
    CanonMap<DefVec, Append> paired_; ///< The binders whose Var%s match the key's, in both directions.
    fe::Vector<std::pair<const LMax*, const Def*>> deferred_;
};

} // namespace mim
