#pragma once

#include <ankerl/unordered_dense.h>

#include "mim/def.h"

namespace mim {

class Prod;
class Seq;

/// This node is a hole in the IR that is inferred by its context later on.
/// It is modelled as a *mutable* Def.
/// If inference was successful, it's Hole::op will be set to the inferred Def.
/// @note Hole%s are not type-checked as they are used during type-checking - causing a chicken-and-egg problem.
class Hole : public Def {
private:
    Hole(const Def* type)
        : Def(Node, type, 1, 0) {}

public:
    using Setters::set;

    /// @name op
    ///@{
    const Def* op() const { return Def::op(0); }
    ///@}

    /// Also makes this Hole a member of @p op's class; see Def::repr.
    Hole* set(const Def* op);

    /// If unset, explode to Tuple.
    /// @returns the new Tuple, or `this` if unsuccessful.
    const Def* tuplefy(nat_t);

    /// @name isa
    ///@{
    static const Def* isa_set(const Def* def) {
        if (auto hole = def->isa<Hole>(); hole && hole->is_set()) return hole->repr();
        return nullptr;
    }

    static Hole* isa_unset(const Def* def) {
        if (auto hole = def->isa_mut<Hole>(); hole && !hole->is_set()) return hole;
        return nullptr;
    }

    /// If @p def is a Hole, its solution or the last unset Hole in its chain; otherwise @p def itself.
    static const Def* find(const Def* def) { return def->isa_mut<Hole>() ? def->repr() : def; }
    ///@}

    static constexpr auto Node      = mim::Node::Hole;
    static constexpr size_t Num_Ops = 1;

private:
    friend class World;
    friend class Check;
};

class Check {
public:
    explicit Check(World& world)
        : world_(world) {}

    World& world() { return world_; }

    enum Mode {
        /// In Mode::Check, type inference is happening and Hole%s will be resolved, if possible.
        /// Also, two *free* but *different* Var%s **are** considered α-equivalent.
        C,
        /// In Mode::Test, no type inference is happening and Hole%s will not be touched.
        /// Also, Two *free* but *different* Var%s are **not** considered α-equivalent.
        T,
    };

    template<Mode mode = C>
    static bool alpha(const Def* d1, const Def* d2) {
        if (d1->repr() == d2->repr()) return true;
        auto checker = Check(d1->world());
        if (!checker.alpha_<mode>(d1, d2)) return false;
        checker.commit();
        return true;
    }

    static bool test_alpha(const Def* d1, const Def* d2) { return alpha<T>(d1, d2); }

    /// Can @p value be assigned to sth of @p type?
    /// @note This is different from `equiv(type, value->type())` since @p type may be dependent.
    [[nodiscard]] static const Def* coerce(const Def* type, const Def* value) {
        if (type == value->type()) return value;
        auto checker = Check(type->world());
        auto res     = checker.coerce_(type, value);
        if (res) checker.commit();
        return res;
    }

    /// As above, but blames @p value with @p fmt / @p args and bails if it is not assignable to @p type.
    template<class... Args>
    static const Def* coerce(const Def* type, const Def* value, fe::cite_string<Args...> fmt, Args&&... args) {
        if (auto res = coerce(type, value)) return res;
        value->blame(fmt, std::forward<Args>(args)...).n("expected `{}`, got `{}`", type, type_of(value)).bail();
    }

    /// Yields `defs.front()`, if all @p defs are Check::alpha-equivalent (`Mode::Test`) and `nullptr` otherwise.
    static const Def* is_uniform(Defs defs);

private:
    template<Mode>
    bool fail();
    const Def* fail() { return fail<C>(), nullptr; }

    [[nodiscard]] const Def* coerce_(const Def* type, const Def* value);
    template<Mode>
    [[nodiscard]] bool alpha_(const Def* d1, const Def* d2);
    template<Mode>
    [[nodiscard]] bool alpha_impl_(const Def* d1, const Def* d2);

    /// Fast path for alpha_ that needs neither binders_ nor memo_ and hence doesn't allocate.
    /// @returns `std::nullopt`, if the full alpha_impl_ machinery is needed.
    template<Mode>
    [[nodiscard]] std::optional<bool> try_alpha_(const Def* d1, const Def* d2);

    template<Mode>
    [[nodiscard]] bool check(const Prod*, const Def*);
    template<Mode>
    [[nodiscard]] bool check(const Seq*, const Seq*);
    [[nodiscard]] bool check(Hole*, const Def*);
    [[nodiscard]] bool check_rank(const Seq*, Hole* rank, const Def*);
    [[nodiscard]] bool check1(const Seq*, const Def*);
    [[nodiscard]] bool check(Seq*, const Seq*);
    [[nodiscard]] bool check(const LMax*, const Def*);
    [[nodiscard]] bool check(const LSucc*, const Def*);
    void commit(); ///< Hands deferred_ over to World::postpone and unites unite_ once the whole check has succeeded.

    /// Symmetric key for the alpha_ memo: the two gids packed into one u64, smaller first.
    /// Canonicalizing by gid is what lets alpha_ get away with a single probe.
    static constexpr u64 memo_key(const Def* d1, const Def* d2) noexcept {
        auto g1 = u64(d1->gid()), g2 = u64(d2->gid());
        return g1 < g2 ? g1 << 32 | g2 : g2 << 32 | g1;
    }

    bool depends_on_binders(const Def* d1, const Def* d2) const {
        return bound_ && (d1->has_free_vars_in(bound_) || d2->has_free_vars_in(bound_));
    }

    using Binders = MutMap<const Def*>;
    std::pair<Binders::iterator, bool> bind(Def* mut, const Def* d);

    World& world_;
    Binders binders_;
    Vars bound_; ///< Var%s of all binders_; these are the Var%s subject to renaming.
    std::array<ankerl::unordered_dense::set<u64>, 2> memo_;
    ankerl::unordered_dense::set<u64> assumed_; ///< memo_key%s of mutables without Var%s assumed α-equivalent.
    fe::Vector<std::pair<const LMax*, const Def*>> deferred_;
    fe::Vector<std::pair<const Def*, const Def*>> unite_; ///< Proven α-equivalent independently of binders_.
};

} // namespace mim
