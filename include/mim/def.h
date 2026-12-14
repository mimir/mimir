#pragma once

#include <concepts>

#include <algorithm>
#include <format>
#include <limits>
#include <optional>
#include <span>
#include <type_traits>
#include <utility>

#include <fe/algo.h>
#include <fe/cast.h>
#include <fe/container.h>
#include <fe/enum.h>
#include <fe/patricia.h>
#include <fe/term.h>
#include <fe/vector.h>

#include "mim/config.h"

#include "mim/util/dbg.h"
#include "mim/util/gid.h"
#include "mim/util/types.h"

// clang-format off
#define MIM_NODE(X)                                                                                                \
    X(Lit,    Judge::Intro) /* keep this first - causes Lit to appear left in Def::less/Def::greater*/             \
    X(Axm,    Judge::Intro)                                                                                        \
    X(Var,    Judge::Intro)                                                                                        \
    X(Proxy,  Judge::Intro)                                                                                        \
    X(Hole,   Judge::Hole )                                                                                        \
    X(Type,   Judge::Meta ) X(Level, Judge::Meta ) X(LMax,    Judge::Meta) X(LSucc,  (Judge::Meta               )) \
    X(Pi,     Judge::Form ) X(Lam,   Judge::Intro) X(App,     Judge::Elim)                                         \
    X(Sigma,  Judge::Form ) X(Tuple, Judge::Intro) X(Extract, Judge::Elim) X(Insert, (Judge::Intro | Judge::Elim)) \
    X(Arr,    Judge::Form ) X(Pack,  Judge::Intro)                                                                 \
    X(Variant, Judge::Form) X(Inj,  Judge::Intro) X(Match,   Judge::Elim)                                         \
    X(Top,    Judge::Intro) X(Bot,   Judge::Intro)                                                                 \
    X(Rho,    Judge::Form ) X(Rule,  Judge::Intro) X(Fire,    Judge::Elim)                                         \
    X(Single, Judge::Form ) X(Wrap,  Judge::Intro)                                                                 \
    X(Nom,    Judge::Form ) X(Name,  Judge::Intro) X(Struc,   Judge::Elim)                                         \
    X(Nat,    Judge::Form )                                                                                        \
    X(Idx,    Judge::Intro)

#define MIM_IMM_NODE(X)                                                                                            \
    X(Lit)                                                                                                         \
    X(Axm)                                                                                                         \
    X(Var)                                                                                                         \
    X(Proxy)                                                                                                       \
    X(Type)   X(Level) X(LMax)    X(LSucc)                                                                         \
    X(Pi)     X(Lam)   X(App)                                                                                      \
    X(Sigma)  X(Tuple) X(Extract) X(Insert)                                                                        \
    X(Arr)    X(Pack)                                                                                              \
    X(Variant) X(Inj)  X(Match)                                                                                    \
    X(Top)    X(Bot)                                                                                               \
    X(Rho)    X(Rule)  X(Fire)                                                                                     \
    X(Single) X(Wrap)                                                                                              \
    X(Nat)                                                                                                         \
    X(Idx)                                                                                                         \
    X(Nom)    X(Name)  X(Struc)

#define MIM_MUT_NODE(X)                                                                                            \
    X(Hole)                                                                                                        \
    X(Pi)    X(Lam)                                                                                                \
    X(Sigma)                                                                                                       \
    X(Arr)   X(Pack)                                                                                               \
    X(Variant)                                                                                                     \
    X(Rho)   X(Rule)
// clang-format on

namespace mim {

class App;
class Axm;
class Var;
class Def;
class Driver;
class World;

/// Grants fe::Patricia access to Def::gid_.
struct DefKey {
    static u32 key(const Def*) noexcept;
    static std::ostream& stream(std::ostream&, const Def*);
};

/// @name Def
/// GIDSet / GIDMap keyed by Def::gid of `const Def*`.
///@{
template<class To>
using DefMap  = GIDMap<const Def*, To>;
using DefSet  = GIDSet<const Def*>;
using Def2Def = DefMap<const Def*>;
using Defs    = fe::View<const Def*>;

using DefVec = fe::Vector<const Def*>;
///@}

/// @name Def (Mutable)
/// GIDSet / GIDMap keyed by Def::gid of `Def*`.
///@{
template<class To>
using MutMap = GIDMap<Def*, To>;
using MutSet = GIDSet<Def*>;
using Muts   = fe::Patricia<Def, DefKey>::Set;
///@}

/// @name Var
/// GIDSet / GIDMap keyed by Var::gid of `const Var*`.
///@{
template<class To>
using VarMap = GIDMap<const Var*, To>;
using Vars   = fe::Patricia<const Var, DefKey>::Set;
///@}

using NormalizeFn = const Def* (*)(const Def*, const Def*, const Def*);

/// @name Enums that classify certain aspects of Def%s.
///@{

enum class Node : node_t {
#define CODE(node, _) node,
    MIM_NODE(CODE)
#undef CODE
};

#define CODE(node, _) +size_t(1)
static constexpr size_t Num_Nodes = size_t(0) MIM_NODE(CODE);
#undef CODE

/// The Node%s that may be *mutable*, with the same values as their Node.
/// A switch over Def::mut_node without a `default` must handle each of them, so a new one breaks the build there.
enum class MutNode : node_t {
#define CODE(node) node = node_t(Node::node),
    MIM_MUT_NODE(CODE)
#undef CODE
};

constexpr bool is_mut_node(Node node) noexcept {
    switch (node) {
#define CODE(node) case Node::node:
        MIM_MUT_NODE(CODE)
#undef CODE
        return true;
        default: return false;
    }
}

static_assert(
    [] {
        bool buildable[Num_Nodes] = {};
#define CODE(node) buildable[node_t(Node::node)] = true;
        MIM_IMM_NODE(CODE)
        MIM_MUT_NODE(CODE)
#undef CODE
        return std::ranges::all_of(buildable, std::identity());
    }(),
    "every Node must be in MIM_IMM_NODE, MIM_MUT_NODE, or both");

/// [Judgement](https://ncatlab.org/nlab/show/judgment).
enum class Judge : u32 {
    // clang-format off
    Form  = 1 << 0, ///< [Type Formation](https://ncatlab.org/nlab/show/type+formation) like `T -> T`.
    Intro = 1 << 1, ///< [Term Introduction](https://ncatlab.org/nlab/show/natural+deduction) like `λ(x: Nat): Nat = x`.
    Elim  = 1 << 2, ///< [Term Elimination](https://ncatlab.org/nlab/show/term+elimination) like `f a`.
    Meta  = 1 << 3, ///< Meta rules for universe and Type levels.
    Hole  = 1 << 4, ///< Special rule for Hole.
    // clang-format on
};
///@}

} // namespace mim

#ifndef DOXYGEN
// clang-format off
template<> struct fe::is_bit_enum<mim::Judge> : std::true_type {};
// clang-format on
#endif

namespace mim {

// clang-format off
template<class F> concept Projector = std::invocable<F, const Def*>; /// Used by Def::proj & friends.
// clang-format on

/// Use as mixin to wrap all kind of Def::proj and Def::projs variants.
/// @note The Projector overloads must stay constrained: an unconstrained one is an *exact* match for an integer
/// argument and would hijack `NAME##s(nat_t)` wherever `size_t` is not `nat_t` - as on macOS arm64.
#define MIM_PROJ(NAME, CONST)                                                                            \
    size_t num_##NAME##s() CONST noexcept { return ((const Def*)NAME())->num_projs(); }                  \
    size_t num_t##NAME##s() CONST noexcept { return ((const Def*)NAME())->num_tprojs(); }                \
    const Def* NAME(nat_t a, nat_t i) CONST noexcept { return ((const Def*)NAME())->proj(a, i); }        \
    const Def* t##NAME(nat_t i) CONST noexcept { return ((const Def*)NAME())->tproj(i); }                \
    template<size_t A = std::dynamic_extent>                                                             \
    auto NAME##s(Projector auto f) CONST noexcept {                                                      \
        return ((const Def*)NAME())->projs<A>(f);                                                        \
    }                                                                                                    \
    auto t##NAME##s(Projector auto f) CONST noexcept { return ((const Def*)NAME())->tprojs(f); }         \
    template<size_t A = std::dynamic_extent>                                                             \
    auto NAME##s() CONST noexcept {                                                                      \
        return ((const Def*)NAME())->projs<A>();                                                         \
    }                                                                                                    \
    auto t##NAME##s() CONST noexcept { return ((const Def*)NAME())->tprojs(); }                          \
    auto NAME##s(nat_t a, Projector auto f) CONST noexcept { return ((const Def*)NAME())->projs(a, f); } \
    auto NAME##s(nat_t a) CONST noexcept { return ((const Def*)NAME())->projs(a); }

/// CRTP-based mixin to declare setters for Def::loc \& Def::name using a *covariant* return type.
/// Forwards every argument list the Def::set%ters accept and hands back a @p P instead of a Def.
/// @note Setters::Fwd keeps this variadic out of the overload set of the `set` members subclasses declare
/// themselves (Pi::set, Sigma::set, ...) - none of those is a template on @p Ow, so they keep winning.
template<class P, class D = Def>
class // D is only needed to make the resolution `D::template set` lazy
#ifdef _MSC_VER
    __declspec(empty_bases)
#endif
    Setters {
private:
    P* super() { return static_cast<P*>(this); }
    const P* super() const { return static_cast<const P*>(this); }

    /// Is `D::set<Ow>(Args...)` a thing?
    template<bool Ow, class... Args>
    static constexpr bool Fwd = requires(D* d, Args&&... args) { d->template set<Ow>(std::forward<Args>(args)...); };

public:
    // clang-format off
    template<bool Ow = false, class... Args> requires Fwd<Ow, Args...>
    const P* set(Args&&... args) const { super()->D::template set<Ow>(std::forward<Args>(args)...); return super(); }
    template<bool Ow = false, class... Args> requires Fwd<Ow, Args...>
          P* set(Args&&... args)       { super()->D::template set<Ow>(std::forward<Args>(args)...); return super(); }
    // clang-format on
};

/// Options for Def::dot, World::dot, and Nest::dot.
/// @note Def::dot and World::dot honor DotConfig::max.
/// Nest::dot only honors DotConfig::dark.
struct DotConfig {
    int max           = std::numeric_limits<int>::max(); ///< Maximum recursion depth.
    bool follow_types = false;                           ///< Follow Def::type() dependencies.
    bool show_hidden  = false; ///< Render otherwise-transparent detached edges (Var→binder back-edges,
                               ///< type edges, and with lean_labels shared leaves) with a visible color.
    bool dark        = false;  ///< Drop the white background and lighten the edges for a dark backdrop.
    bool no_tooltip  = false;  ///< Omit the per-node tooltip; it is by far the bulkiest part of the output.
    bool lean_labels = false;  ///< Label a node `<node_name> <unique_name>` instead of the HTML table.
                               ///< This drops the per-op cells, so its edges dock at the node and leaves become nodes.
    bool no_nest = false;      ///< Don't group the nodes into nested clusters by their Nest::Place::Early placement.
};

/// Base class for all Def%s.
///
/// These are the most important subclasses:
/// | Type Formation    | Term Introduction | Term Elimination  |
/// | ----------------- | ----------------- | ----------------- |
/// | Pi                | Lam               | App               |
/// | Sigma / Arr       | Tuple / Pack      | Extract           |
/// |                   | Insert            | Insert            |
/// | Single            | Wrap              |                   |
/// | Nom               | Name              | Struc             |
/// | Variant           | Inj               | Match             |
/// | Rho               | Rule              | Fire              |
/// | Nat               | Lit               |                   |
/// | Idx               | Lit               |                   |
/// In addition there is:
/// * Var: A variable. Currently the following Def%s may be binders:
///     * Pi, Lam, Sigma, Arr, Pack, Rho, Rule
/// * Axm: To introduce new entities.
/// * Proxy: Used for intermediate values during optimizations.
/// * Hole: A metavariable filled in by the type inference (always mutable as holes are filled in later).
/// * Type, Level, LMax, LSucc: To keep track of type levels.
///
/// The data layout (see World::alloc and Def::deps) looks like this:
/// ```
/// Def| type | op(0) ... op(num_ops-1) |
///           |-----------ops-----------|
///                  deps
///    |--------------------------------| if type() != nullptr &&  is_set()
///           |-------------------------| if type() == nullptr &&  is_set()
///    |------|                           if type() != nullptr && !is_set()
///    ||                                 if type() == nullptr && !is_set()
/// ```
/// @attention This means that any subclass of Def **must not** introduce additional members.
/// @see @ref mut
class Def : public fe::RuntimeCast {
private:
    Def& operator=(const Def&) = delete;
    Def(const Def&)            = delete;
    Def(Def&&)                 = delete;

protected:
    /// @name C'tors and D'tors
    ///@{
    Def(World*, Node, const Def* type, Defs ops, flags_t flags); ///< Constructor for an *immutable* Def.
    Def(Node, const Def* type, Defs ops, flags_t flags);         ///< As above but World retrieved from @p type.
    Def(Node, const Def* type, size_t num_ops, flags_t flags);   ///< Constructor for a *mutable* Def.
    Def(Node, Def* binder);                                      ///< Constructor for a Var; stores its @p binder.
    ///@}

    void collect_locals(); ///< Fills in an immutable's local Vars and Muts once it is in the sea.

public:
    /// @name Getters
    ///@{
    World& world() const noexcept;
    Driver& driver() const noexcept;
    constexpr flags_t flags() const noexcept { return flags_; }
    constexpr u32 gid() const noexcept { return gid_; }   ///< Global id - *unique* number for this Def.
    constexpr u32 mark() const noexcept { return mark_; } ///< Used internally by free_vars().
    constexpr size_t hash() const noexcept { return hash_; }
    constexpr Node node() const noexcept { return node_; }
    /// node() of a Def whose Node *may* be mutable, whether this one is or not; see MutNode.
    constexpr MutNode mut_node() const noexcept {
        assert(is_mut_node(node_));
        return MutNode(node_);
    }
    std::string_view node_name() const;
    ///@}

    /// @name Diagnostics
    ///@{
    fe::Error& error() const noexcept;

    /// Returns a blame Loc from World::get_loc, this Def, or its nearest located dependency, in that order.
    Loc err_loc() const;

    /// Reports an error that blames *this*; chain Error::n for Note%s and Error::bail to throw.
    template<class... Args>
    fe::Error& blame(fe::cite_string<Args...> s, Args&&... args) const {
        return error().e(err_loc(), s, std::forward<Args>(args)...);
    }

    /// Blames *this* for not being @p what and bails; where Def::expect and friends funnel their diagnostic.
    [[noreturn]] void bail_expected(fe::Cite what) const;
    ///@}

    /// @name Judgement
    /// What kind of Judge%ment represents this Def?
    ///@{
    Judge judge() const noexcept;
    // clang-format off
    bool is_form()  const noexcept { return fe::has_flag(judge(), Judge::Form);  }
    bool is_intro() const noexcept { return fe::has_flag(judge(), Judge::Intro); }
    bool is_elim()  const noexcept { return fe::has_flag(judge(), Judge::Elim);  }
    bool is_meta()  const noexcept { return fe::has_flag(judge(), Judge::Meta);  }
    // clang-format on
    ///@}

    /// @name type
    ///@{

    /// Yields the "raw" type of this Def (maybe `nullptr`).
    /// @see Def::unfold_type.
    const Def* type() const noexcept;
    /// Yields the type of this Def and builds a new `Type (LSucc n)` if necessary.
    const Def* unfold_type() const;
    /// Is Def::unfold_type a @p T? Yields `nullptr` for Level, which has no type at all.
    template<class T>
    const T* isa_type() const {
        auto t = unfold_type();
        return t ? t->template isa<T>() : nullptr;
    }
    bool is_term() const;     ///< Is this Def a *term*, i.e. is its type() a Type?
    const Def* arity() const; ///< Number of elements available to Extract / Insert (may be dynamic).
    ///@}

    /// @name ops
    ///@{
    template<size_t N = std::dynamic_extent>
    constexpr auto ops() const noexcept {
        return fe::View<const Def*, N>(ops_ptr(), num_ops_);
    }
    const Def* op(size_t i) const noexcept { return ops()[i]; }
    constexpr size_t num_ops() const noexcept { return num_ops_; }
    ///@}

    /// @name Setting Ops (Mutables Only)
    /// @anchor set_ops
    /// A mutable is *unsealed* after construction.
    /// [Set](@ref Def::set) its [operands](@ref Def::ops) from left to right or all at once.
    /// Setting the last operand invokes Def::check().
    /// While unsealed, Def::unset() lets you start over: `mut->unset()->set({a, b, c});`
    /// The Sealer seals it as soon as it and all unsealed mutables it references are Def::is_complete.
    /// A Sealer::Defer postpones this, whereas a complete type former may be sealed before the rest of its group.
    /// Once Def::is_sealed(), ops and type are final.
    /// Sealing may forward this mutable via Def::find to an isomorphic twin or to its Def::immutabilize%d version.
    /// Externals, annexes, and mutables passed to Sealer::keep are exempt.
    ///@{
    /// Yields `true` if empty or the last op is set.
    bool is_set() const {
        if (num_ops() == 0) return true;
        bool result = ops().back();
        assert((!result || std::ranges::all_of(ops().rsubspan(1), [](auto op) { return op; }))
               && "the last operand is set but others in front of it aren't");
        return result;
    }
    /// Is this a set mutable other than a Hole, none of whose Def::deps has a Hole?
    bool is_complete() const;
    /// Has the Sealer sealed this mutable together with its strongly connected component?
    bool is_sealed() const { return sealed_; }
    /// Successively set from left to right; setting the last op yields the representative as Def::set(Defs) does.
    [[nodiscard]] const Def* set(size_t i, const Def*);
    /// Set @p ops all at once (no Def::unset necessary beforehand).
    /// Yields the representative, since sealing may forward this mutable right away; don't use `this` afterwards.
    [[nodiscard]] const Def* set(Defs ops);
    Def* unset(); ///< Unsets all Def::ops; works even, if not set at all or only partially set.

    /// Update type.
    /// @warning Only make type-preserving updates such as removing Hole%s.
    /// Do this even before updating all other ops()!
    Def* set_type(const Def*);
    Def* set_op(size_t i, const Def*); ///< Def::set of an op other than the last one, which keeps this mutable.
    ///@}

    /// @name Union-Find
    /// Each Def links to the representative of its equivalence class; a solved Hole, e.g., links to its solution.
    ///@{
    const Def* find() const; ///< The representative of this Def's class; path-compresses along the way.
    static const Def* canonical(const Def* def) { return def->repr_ ? def->find() : def; }
    ///@}

    /// @name deps
    /// All *dependencies* of a Def and includes:
    /// * Def::type() (if not `nullptr`) and
    /// * the other Def::ops() (only included, if Def::is_set()) in this order.
    ///@{
    Defs deps() const noexcept;
    const Def* dep(size_t i) const noexcept { return deps()[i]; }
    size_t num_deps() const noexcept { return deps().size(); }
    ///@}

    /// Is this a Hole or does it reach one through Def::deps() up to (and excluding) the next *mutable*?
    /// E.g., `(?, lam (x: Nat) = ?)` has a Hole, while `(0, lam (x: Nat) = ?)` doesn't.
    bool has_hole() const noexcept { return has_hole_; }

    /// @name proj
    /// @anchor proj
    /// Splits this Def via Extract%s or directly accessing the Def::ops in the case of Sigma%s or Arr%ays.
    /// ```
    /// std::array<const Def*, 2> ab = def->projs<2>();
    /// std::array<u64, 2>        xy = def->projs<2>([](auto def) { return Lit::as(def); });
    /// auto [a, b]                  = def->projs<2>();
    /// auto [x, y]                  = def->projs<2>([](auto def) { return Lit::as(def); });
    /// fe::Vector<const Def*> projs1    = def->projs(); // "projs1" has def->num_projs() many elements
    /// fe::Vector<const Def*> projs2    = def->projs(n);// "projs2" has n elements - asserts if incorrect
    /// // same as above but applies Lit::as<nat_t>(def) to each element
    /// fe::Vector<const Lit*> lits1     = def->projs(   [](auto def) { return Lit::as(def); });
    /// fe::Vector<const Lit*> lits2     = def->projs(n, [](auto def) { return Lit::as(def); });
    /// ```
    ///@{

    /// Yields Def::arity(), if it is a Lit, or `1` otherwise; saturates an arity beyond `size_t`.
    size_t num_projs() const;
    size_t num_tprojs() const; ///< As above but yields 1, if an Arr/Pack exceeds Flags::scalarize_threshold.

    /// Similar to World::extract while assuming an arity of @p a, but also works on Sigma%s and Arr%ays.
    const Def* proj(nat_t a, nat_t i) const;
    /// As above but takes Def::num_tprojs.
    /// @note Keeps the one-arg form Def::proj lost: it only ever indexes a Pi domain, an App argument or a Lam
    /// var, where peeling a 1-tuple is the calling convention (`Cn [X]` ≡ `Cn X`) rather than an accident.
    const Def* tproj(nat_t i) const { return proj(num_tprojs(), i); }

    /// Splits this Def via Def::proj%ections into an Array (if `A == std::dynamic_extent`) or `std::array` (otherwise).
    /// Applies @p f to each element.
    template<size_t A = std::dynamic_extent>
    auto projs(Projector auto f) const {
        using R = std::decay_t<decltype(f(this))>;
        if constexpr (A == std::dynamic_extent) {
            return projs(num_projs(), f);
        } else {
            std::array<R, A> array;
            for (size_t i = 0; i != A; ++i)
                array[i] = f(proj(A, i));
            return array;
        }
    }

    auto tprojs(Projector auto f) const { return projs(num_tprojs(), f); }

    auto projs(nat_t a, Projector auto f) const {
        using R = std::decay_t<decltype(f(this))>;
        return fe::Vector<R>(size_t(a), [&](size_t i) { return f(proj(a, i)); });
    }
    template<size_t A = std::dynamic_extent>
    auto projs() const {
        return projs<A>([](const Def* def) { return def; });
    }
    auto tprojs() const {
        return tprojs([](const Def* def) { return def; });
    }
    auto projs(nat_t a) const {
        return projs(a, [](const Def* def) { return def; });
    }
    ///@}

    /// @name var
    /// @anchor var
    /// Retrieve Var for *mutables*.
    /// @see @ref proj
    ///@{
    MIM_PROJ(var, )
    const Def* var();      ///< Not necessarily a Var: E.g., if the return type is `[]`, this will yield `()`.
    const Def* var_type(); ///< If `this` is a binder, compute the type of its Var%iable.

    const Var* has_var() { return var_; } ///< Only returns not `nullptr`, if Var of this mutable has ever been created.
    /// As above if `this` is a *mutable*.
    const Var* has_var() const { return mut_ ? var_ : nullptr; }

    /// Is `this` a mutable that introduces a Var?
    /// @returns `{nullptr, nullptr}` otherwise.
    template<class D = Def>
    std::pair<D*, const Var*> isa_binder() const {
        if (auto mut = isa_mut<D>()) {
            if (auto var = mut->has_var()) return {mut, var};
        }
        return {nullptr, nullptr};
    }
    ///@}

    /// @name Free Vars and Muts
    /// MimIR splits the free-variable analysis into a *local* and a *global* layer:
    /// * local_muts() / local_vars() only look at the *immutable* fan-out and are cheap, cached, and hash-consed.
    /// * free_vars() close over the *mutable* boundary as well and are the actual set of free Var%s.
    ///   They are computed on demand via a fixed-point iteration and cached in mutables.
    ///   Mutating a mutable transitively invalidates these caches by following users().
    ///@{

    /// Mutables reachable by following *immutable* deps(); `mut->local_muts()` is by definition the set `{ mut }`.
    Muts local_muts() const {
        if (auto mut = isa_mut()) return Muts(mut);
        return muts_;
    }

    /// Var%s reachable by following *immutable* deps().
    /// @note `var->local_vars()` is by definition the set `{ var }`.
    Vars local_vars() const { return mut_ ? Vars() : vars_; }

    /// Global set of free Var%s: extends local_vars() by transitively following *mutables* as well.
    /// @note On a *mutable* this simply forwards to the caching non-`const` overload below.
    Vars free_vars() const;
    Vars free_vars();              ///< As above but drives (and caches) the fixed-point iteration for *mutables*.
    Muts users() { return muts_; } ///< Set of mutables where this mutable is locally referenced.
    bool is_open() const { return has_free_vars(); } ///< Same as has_free_vars().
    bool is_closed() const;                          ///< Same as `!has_free_vars()`.

    /// Immutable that contains neither mutables nor Var%s.
    bool is_ground() const { return !mut_ && local_muts().empty() && local_vars().empty(); }

    /// Transitively walks up free_vars() till the outermoust binder has been found.
    /// @returns `nullptr`, if is_closed() and not a mutable.
    Def* outermost_binder() const;

    /// Does @p this nest @p mut?
    /// The relation is strict: `f->nests(f)` is `false`.
    bool nests(Def* mut);
    /// Does @p this nest @p def?
    /// Also strict: a @p def that only uses @p this%'s own Var sits at @p this%'s level and is *not* nested.
    bool nests(const Def* def);
    /// Is every free Var of @p this bound by @p mut or by a mutable that nests @p mut?
    /// I.e., may @p mut use @p this?
    bool in_scope(Def* mut) const;
    ///@}

    /// @name free_vars predicates
    /// `free_vars()` of an *immutable* is **not** cached: it merges `free_vars()` of every local_muts() entry on
    /// every call, and each merge allocates, hashes, and probes the pool.
    /// Since free_vars() is a union, any predicate over it distributes over that union - so these answer the
    /// question without ever materializing the merged set.
    /// Prefer them over `free_vars().contains(...)` / `.empty()` / `has_intersection(...)`.
    ///@{
    bool has_free_var(const Var*) const; ///< Same as `free_vars().contains(var)`.
    bool has_free_vars() const;          ///< Same as `!free_vars().empty()`.
    bool has_free_vars_in(Vars) const;   ///< Same as `vars.has_intersection(free_vars())`.
    ///@}

    /// @name external
    ///@{
    bool is_external() const noexcept { return external_; }
    void externalize();
    void internalize();
    void transfer_external(Def* to);
    bool is_annex() const noexcept { return annex_; }
    ///@}

    /// @name Casts
    /// @see @ref cast_builtin
    ///@{
    bool is_mutable() const noexcept { return mut_; }

    // clang-format off
    template<class T = Def> const T* isa_imm() const { return isa_mut<T, true>(); }
    template<class T = Def> const T*  as_imm() const { return  as_mut<T, true>(); }
    // clang-format on

    /// If `this` is *mutable*, it will cast `const`ness away and perform a `dynamic_cast` to @p T.
    template<class T = Def, bool invert = false>
    T* isa_mut() const {
        if constexpr (std::is_same_v<T, Def>)
            return mut_ ^ invert ? const_cast<Def*>(this) : nullptr;
        else
            return mut_ ^ invert ? const_cast<Def*>(this)->template isa<T>() : nullptr;
    }

    /// Asserts that `this` is a *mutable*, casts `const`ness away and performs a `static_cast` to @p T.
    template<class T = Def, bool invert = false>
    T* as_mut() const {
        assert(mut_ ^ invert);
        if constexpr (std::is_same_v<T, Def>)
            return const_cast<Def*>(this);
        else
            return const_cast<Def*>(this)->template as<T>();
    }

    /// Like Def::as but - instead of merely asserting in `Debug` builds - bails via Def::bail_expected when the
    /// cast fails; hides fe::RuntimeCast::expect, as a Def can blame itself with a Loc.
    /// @p fmt / @p args describe what was expected; a plain string works, as does a fe::cite_string plus arguments.
    template<class T, class... Args>
    T* expect(fe::cite_string<Args...> fmt, Args&&... args) {
        if (auto res = isa<T>()) return res;
        bail_expected(fe::format_cite(fmt, std::forward<Args>(args)...));
    }

    /// `const` version.
    template<class T, class... Args>
    const T* expect(fe::cite_string<Args...> fmt, Args&&... args) const {
        return const_cast<Def*>(this)->template expect<T>(fmt, std::forward<Args>(args)...);
    }

    /// The mutable counterpart of Def::expect.
    template<class T = Def, class... Args>
    T* expect_mut(fe::cite_string<Args...> fmt, Args&&... args) const {
        if (auto res = isa_mut<T>()) return res;
        bail_expected(fe::format_cite(fmt, std::forward<Args>(args)...));
    }
    ///@}

    /// @name Dbg Getters
    ///@{
    Dbg dbg() const;                        ///< Looks up Def::dbg_ in Driver::dbg.
    DbgKey dbg_key() const { return dbg_; } ///< Cheap handle for `other->set(this->dbg_key())`.
    Loc loc() const { return dbg().loc(); }
    Sym sym() const { return dbg().sym(); }
    std::string unique_name() const; ///< name + "_" + Def::gid
    ///@}

    /// @name Dbg Setters
    /// Every subclass `S` of Def has the same setters that return `S*`/`const S*` via the mixin Setters.
    ///@{
    // clang-format off
    template<bool Ow = false> const Def* set(Loc l) const { if (auto d = dbg(); Ow || !d.loc()) set_dbg(d.set(l)); return this; }
    template<bool Ow = false>       Def* set(Loc l)       { if (auto d = dbg(); Ow || !d.loc()) set_dbg(d.set(l)); return this; }
    template<bool Ow = false> const Def* set(Sym s) const { if (auto d = dbg(); Ow || !d.sym()) set_dbg(d.set(s)); return this; }
    template<bool Ow = false>       Def* set(Sym s)       { if (auto d = dbg(); Ow || !d.sym()) set_dbg(d.set(s)); return this; }
    template<bool Ow = false> const Def* set(       std::string s) const { set<Ow>(sym(std::move(s))); return this; }
    template<bool Ow = false>       Def* set(       std::string s)       { set<Ow>(sym(std::move(s))); return this; }
    template<bool Ow = false> const Def* set(Loc l, Sym s        ) const { set<Ow>(l); set<Ow>(s); return this; }
    template<bool Ow = false>       Def* set(Loc l, Sym s        )       { set<Ow>(l); set<Ow>(s); return this; }
    template<bool Ow = false> const Def* set(Loc l, std::string s) const { set<Ow>(l); set<Ow>(sym(std::move(s))); return this; }
    template<bool Ow = false>       Def* set(Loc l, std::string s)       { set<Ow>(l); set<Ow>(sym(std::move(s))); return this; }
    template<bool Ow = false> const Def* set(Dbg d) const { set_dbg_(d, Ow); return this; }
    template<bool Ow = false>       Def* set(Dbg d)       { set_dbg_(d, Ow); return this; }
    /// Adopts the Dbg behind @p key - just copies the interned index, so nothing is re-interned.
    /// Prefer `a->set(b->dbg_key())` over `a->set(b->dbg())`.
    template<bool Ow = false> const Def* set(DbgKey key) const { set_dbg_key_(key, Ow); return this; }
    template<bool Ow = false>       Def* set(DbgKey key)       { set_dbg_key_(key, Ow); return this; }
    // clang-format on
    ///@}

    /// @name debug_prefix/suffix
    /// Prepends/Appends a prefix/suffix to Def::name - but only in `Debug` build.
    ///@{
#ifndef NDEBUG
    const Def* debug_prefix(std::string) const;
    const Def* debug_suffix(std::string) const;
#else
    const Def* debug_prefix(std::string) const { return this; }
    const Def* debug_suffix(std::string) const { return this; }
#endif
    ///@}

    /// @name Rebuild
    ///@{
    /// Tries to make an immutable from a mutable.
    /// This usually works if the mutable isn't recursive and its var isn't used.
    const Def* immutabilize();
    bool is_immutabilizable();

    /// @see World::reduce
    template<size_t N = std::dynamic_extent>
    constexpr auto reduce(const Def* arg) const {
        return reduce_(arg).span<N>();
    }

    /// First Def::op that needs to be dealt with during reduction; e.g. for a Pi we don't reduce the Pi::dom.
    /// @see World::reduce
    size_t reduction_offset() const noexcept;
    ///@}

    /// @name Type Checking
    ///@{

    /// Checks whether the `i`th operand can be set to `def`.
    /// The method returns a possibly updated version of `def` (e.g. where Hole%s have been resolved).
    /// This is the actual `def` that will be set as the `i`th operand.
    const Def* check(size_t i, const Def* def);

    /// After all Def::ops have been Def::set, this method will be invoked to check the type of this mutable.
    /// The method returns a possibly updated version of its type (e.g. where Hole%s have been resolved).
    /// If different from Def::type, it will update its Def::type to a Def::zonk%ed version of that.
    const Def* check();

    /// Yields `true`, if Def::local_muts() contain a Hole that is set.
    /// Rewriting (Def::zonk%ing) will resolve the Hole to its operand.
    bool needs_zonk() const;

    /// If Hole%s have been filled, reconstruct the program without them.
    /// Only goes up to but excluding other mutables.
    /// @see https://stackoverflow.com/questions/31889048/what-does-the-ghc-source-mean-by-zonk
    const Def* zonk() const;

    /// If *mutable*, zonk()%s all ops and tries to immutabilize it; otherwise just zonk.
    const Def* zonk_mut() const;
    ///@}

    /// zonk%s all @p defs and returns a new DefVec.
    static DefVec zonk(Defs defs);

    /// @name Concatenation
    ///@{
    static DefVec cat(Defs a, Defs b);
    static DefVec cat(const Def* a, Defs bs) { return cat(Defs{a}, bs); }
    static DefVec cat(Defs as, const Def* b) { return cat(as, Defs{b}); }
    ///@}

    /// @name dump
    /// The output uses Mim syntax and - decls aside - reads back again.
    ///@{
    /// How much of a Def's context a dump reproduces.
    /// Only Dump::Expr asks no analysis, so that is the one to reach for while a Nest would choke.
    enum class Dump {
        Expr,  ///< Only this Def; whatever does not inline is referenced by its name.
        Scope, ///< Plus its operands as `let`s and the mutables that live in its scope.
        All,   ///< Plus everything else that is reachable.
    };

    void dump() const; ///< Dump::Expr - one line, no analysis.
    void dump(Dump) const;
    void write(Dump) const;
    void write(Dump, const char* file) const;
    std::ostream& stream(std::ostream&, Dump) const;
    ///@}

    /// @name Syntactic Comparison
    /// Establishes an arbitrary but deterministic total order on Def%s that is stable across runs.
    ///@{
    enum class Cmp {
        L, ///< Less
        G, ///< Greater
        E, ///< Equal
        U, ///< Unknown
    };
    [[nodiscard]] static Cmp cmp(const Def* a, const Def* b);
    [[nodiscard]] static bool less(const Def* a, const Def* b);
    [[nodiscard]] static bool greater(const Def* a, const Def* b);
    /// Do the operands of a commutative operation swap places? A Lit goes right, otherwise the smaller one goes left.
    [[nodiscard]] static bool commute(const Def* a, const Def* b);
    ///@}

    /// @name dot
    /// Streams dot to @p os, configured via @p cfg (see DotConfig).
    ///@{
    void dot(std::ostream& os, DotConfig cfg = {}) const;
    /// Same as above but write to @p file or `std::cout` if @p file is `nullptr`.
    void dot(const char* file = nullptr, DotConfig cfg = {}) const;
    void dot(const std::string& file, DotConfig cfg = {}) const { return dot(file.c_str(), cfg); }
    ///@}

protected:
    /// @name Wrappers for World::sym
    /// These are here to have Def::set%ters inline without including `mim/world.h`.
    ///@{
    Sym sym(const char*) const;
    Sym sym(std::string_view) const;
    Sym sym(std::string) const;
    void set_dbg(Dbg) const;                  ///< Interns @p dbg via Driver::dbg and stores the key in Def::dbg_.
    void set_dbg_(Dbg, bool ow) const;        ///< Backs Def::set(Dbg).
    void set_dbg_key_(DbgKey, bool ow) const; ///< Backs Def::set(DbgKey).
    ///@}

    void unite(const Def* repr) const { repr_ = repr; } ///< Makes @p repr the representative of this Def's class.

private:
    Defs reduce_(const Def* arg) const;

    void watch() const; ///< Trips World::watchpoints in `MIM_ENABLE_CHECKS` builds; a no-op otherwise.
    Def* finalize();    ///< Runs Def::check once the last op has been set; @see @ref set_ops.

    template<bool init>
    Vars free_vars(World&, bool&, u32);
    void invalidate();
    const Def** ops_ptr() const { return &type_ + 1; }
    bool equal(const Def* other) const;
    bool nests(Def*, MutSet&);

    template<Cmp>
    [[nodiscard]] static bool cmp_(const Def* a, const Def* b);

protected:
    flags_t flags_; // first, since a native u128 is 16-byte aligned
    union {
        NormalizeFn normalizer_; ///< Axm only: Axm%s use this member to store their normalizer.
        const Axm* axm_;         ///< App only: Curried App%s of Axm%s use this member to propagate the Axm.
        const Var* var_;         ///< Mutable only: Var of a mutable.
        Def* binder_;            ///< Var only: the binder this Var refers to (*not* an official op).
        mutable World* world_;
    };
    u8 curry_ = 0;
    u8 trip_  = 0;

private:
    Node node_; // node_t is u8; the flags below fill the remaining byte of this word
    bool mut_             : 1;
    bool external_        : 1;
    mutable bool annex_   : 1;
    bool has_hole_        : 1;
    bool sealed_          : 1;
    mutable bool settled_ : 1; // an immutable that no forward can make stale; @see Sealer::is_stale
    bool cyclic_          : 1; // a mutable on a cycle of ops; @see Sealer::is_recursive
    bool                  : 1; // free for future flags
    u32 mark_ = 0;
    u32 gid_;
    u32 num_ops_;
    size_t hash_;
    Vars vars_;                         // Mutable: local vars; Immutable: free vars.
    Muts muts_;                         // Immutable: local_muts; Mutable: users;
    mutable const Def* repr_ = nullptr; // nullptr: this Def is its own representative; @see Def::find
    /// Handle into the Driver's Dbg table rather than a full Dbg: this keeps `sizeof(Def)` down by
    /// 20 bytes on *every* node, and Dbg%s are shared roughly 10:1 in practice.
    mutable DbgKey dbg_;
    mutable u32 fresh_ = 0; // Sealer::epoch in which this Def was last found not stale; shares dbg_'s 8-byte slot
#ifndef NDEBUG
    u32 curr_op_ = 0; // an operand index, so u32 suffices (num_ops_ is u32 too)
#endif
    mutable const Def* type_; ///< Must stay last: Def::ops_ptr places the operands behind it.

    friend struct DefKey;
    friend class Sealer;
    friend class World;
    friend void swap(World&, World&) noexcept;
    friend std::ostream& operator<<(std::ostream&, const Def*);
};

inline u32 DefKey::key(const Def* d) noexcept { return d->gid_; }

/// Def must never become polymorphic: a vptr costs 8 bytes on *every* node in the World and would shift Def::type_.
/// Def dispatches on its own Def::node() tag instead - see the `dispatch` section in `def.cpp`.
/// @note A *subclass* growing a `virtual` is caught by the `sizeof(Def) == sizeof(T)` assert in World::allocate.
static_assert(!std::is_polymorphic_v<Def>, "Def must not have a vtable; dispatch on Def::node() instead");

/// Table-driven and defined here instead of in `def.cpp`, so that Def::is_form \& friends stay inlinable:
/// `libmim` is a shared object, so an out-of-line judge() would be an opaque PLT call from every other TU.
inline Judge Def::judge() const noexcept {
    static constexpr Judge Judges[Num_Nodes] = {
#define CODE(node, judge) judge,
        MIM_NODE(CODE)
#undef CODE
    };
    return Judges[node_t(node_)];
}

/// Holds a mutable @p T under construction that sealing may forward via Def::find.
/// Reading it yields the representative, so only a long-lived holder that outlives Def::set needs one.
template<class T>
class Ref {
public:
    Ref() = default;
    Ref(T* mut)
        : mut_(mut) {}

    /// The mutable itself, to set its ops; it must not have been forwarded yet.
    T* mut() const {
        assert(Def::canonical(mut_) == mut_ && "a forwarded mutable is final");
        return mut_;
    }
    /// The representative; @p T must be a node kind that forwarding keeps, like Lam or Pi.
    const T* get() const { return mut_ ? Def::canonical(mut_)->template as<T>() : nullptr; }
    const T* operator->() const { return get(); }
    operator const T*() const { return get(); }
    explicit operator bool() const { return mut_; }

private:
    T* mut_ = nullptr;
};

/// A variable introduced by a binder (mutable).
/// @note Var will keep its type_ field as `nullptr`.
/// Instead, Def::type() and Var::type() will compute the type via Def::var_type().
/// The reason is that the type could need a Def::zonk().
/// But we don't want to have several Var%s that belong to the same binder.
class Var : public Def, public Setters<Var> {
private:
    Var(Def* mut)
        : Def(Node, mut) {}

public:
    using Setters<Var>::set;

    /// The binder of this Var.
    /// It is *not* an official Def::op but stored in Def::binder_, so it is out of the operand graph but still hashed.
    Def* binder() const { return binder_; }
    const Def* type() const { return binder()->var_type(); }

    /// Matches a Var `v` itself or an Extract `v#j` of it.
    /// @returns `{v, i}` if @p def is `v->tproj(i)`, `{v, std::nullopt}` for any other match,
    /// and `{nullptr, std::nullopt}` otherwise.
    static std::pair<const Var*, std::optional<nat_t>> isa_tproj(const Def* def);

    static constexpr auto Node      = mim::Node::Var;
    static constexpr size_t Num_Ops = 0;

private:
    friend class World;
};

class Level : public Def, public Setters<Level> {
public:
    using Setters<Level>::set;
    static constexpr auto Node      = mim::Node::Level;
    static constexpr size_t Num_Ops = 0;

private:
    Level(World& world)
        : Def(&world, Node, nullptr, Defs{}, 0) {}

    friend class World;
};

class LMax : public Def, public Setters<LMax> {
public:
    using Setters<LMax>::set;
    static constexpr auto Node      = mim::Node::LMax;
    static constexpr size_t Num_Ops = std::dynamic_extent;

private:
    LMax(World&, Defs ops);

    friend class World;
};

class LSucc : public Def, public Setters<LSucc> {
private:
    LSucc(const Def* op, level_t offset)
        : Def(Node, op->type()->as<Level>(), {op}, offset) {}

public:
    using Setters<LSucc>::set;

    /// @name ops
    ///@{
    const Def* op() const { return Def::op(0); }
    level_t offset() const { return level_t(flags()); }
    ///@}

    static constexpr auto Node      = mim::Node::LSucc;
    static constexpr size_t Num_Ops = 1;

private:
    friend class World;
};

class Type : public Def, public Setters<Type> {
private:
    Type(const Def* level)
        : Def(Node, nullptr, {level}, 0) {}

public:
    using Setters<Type>::set;

    /// @name ops
    ///@{
    const Def* level() const { return op(0); }
    ///@}

    static constexpr auto Node      = mim::Node::Type;
    static constexpr size_t Num_Ops = 1;

private:
    friend class World;
};

class Lit : public Def, public Setters<Lit> {
private:
    Lit(const Def* type, flags_t val)
        : Def(Node, type, Defs{}, val) {}

public:
    using Setters<Lit>::set;

    /// @name Get actual Constant
    ///@{
    template<class T = flags_t>
    T get() const {
        if constexpr (std::is_same_v<T, flags_t>)
            return flags();
        else if constexpr (std::is_enum_v<T>)
            return T(get<std::underlying_type_t<T>>());
        else if constexpr (std::is_integral_v<T>)
            return T(flags_);
        else if constexpr (sizeof(T) <= sizeof(u64))
            return fe::bitcast_resize<T>(u64(flags_));
        else
            return fe::bitcast_resize<T>(flags_);
    }
    ///@}

    using Def::as;
    using Def::isa;

    /// @name Casts
    ///@{
    /// @see @ref cast_lit
    /// @note Unlike every other `isa` helper, this one accepts a `nullptr` @p def and yields `std::nullopt`.
    /// A `nullptr` means "no match" in a chain like `Lit::isa(Idx::isa(x))` or a pattern that did not apply,
    /// so folding that case in here keeps the normalizers - the hottest code in the compiler - free of
    /// intermediate checks.
    template<class T = nat_t>
    static std::optional<T> isa(const Def* def) {
        if (!def) return {};
        if (auto lit = def->isa<Lit>()) return lit->get<T>();
        return {};
    }
    template<class T = nat_t>
    static T as(const Def* def) {
        return def->as<Lit>()->get<T>();
    }
    /// Like Lit::as but bails via Def::bail_expected instead of merely asserting in `Debug`; see Def::expect.
    template<class T = nat_t, class... Args>
    static T expect(const Def* def, fe::cite_string<Args...> fmt, Args&&... args) {
        if (auto res = isa<T>(def)) return *res;
        def->bail_expected(fe::format_cite(fmt, std::forward<Args>(args)...));
    }
    ///@}

    static constexpr auto Node      = mim::Node::Lit;
    static constexpr size_t Num_Ops = 0;

private:
    friend class World;
};

class Nat : public Def, public Setters<Nat> {
public:
    using Setters<Nat>::set;
    static constexpr auto Node      = mim::Node::Nat;
    static constexpr size_t Num_Ops = 0;

private:
    Nat(World& world);

    friend class World;
};

/// A built-in constant of type `Nat -> *`.
class Idx : public Def, public Setters<Idx> {
private:
    Idx(const Def* type)
        : Def(Node, type, Defs{}, 0) {}

public:
    using Setters<Idx>::set;
    using Def::as;
    using Def::isa;

    /// @name isa
    ///@{

    /// Checks if @p def is a `Idx s` and returns `s` or `nullptr` otherwise.
    static const Def* isa(const Def* def);
    static const Def* as(const Def* def) {
        auto res = isa(def);
        assert(res);
        return res;
    }
    static std::optional<nat_t> isa_lit(const Def* def);
    ///@}

    /// @name Convert between Idx::isa and bitwidth and vice versa
    ///@{
    // clang-format off
    static constexpr nat_t bitwidth2size(u64 n) { assert(1 <= n && n <= 64); return 1_n << n; }
    static constexpr u64 size2bitwidth(nat_t n) { return n == 0 ? 0 : u64(fe::bit_width(n - 1_n)); }
    // clang-format on
    /// A size only known at runtime is a `Nat`, which backends lower to 64 bits.
    static u64 size2bitwidth(const Def* size);

    /// Yields the bit width of the `Idx` @p type or bails if @p type is not an `Idx`; see Def::expect.
    template<class... Args>
    static u64 expect_bitwidth(const Def* type, fe::cite_string<Args...> fmt, Args&&... args) {
        if (auto size = isa(type)) return size2bitwidth(size);
        type->bail_expected(fe::format_cite(fmt, std::forward<Args>(args)...));
    }
    ///@}

    static constexpr auto Node      = mim::Node::Idx;
    static constexpr size_t Num_Ops = 0;

private:
    friend class World;
};

/// Used as intermediate value during optimizatinos such as Analysis.
/// @note Def::ops() are hashed as normal, but they only contribute to Def::local_vars() / Def::local_muts() -
/// and hence to Def::free_vars() - if tracks_vars() / tracks_muts() is set.
/// Ops are typically meta information to memoize certain things that do not carry semantic information per se.
class Proxy : public Def, public Setters<Proxy> {
public:
    static constexpr flags_t Vars_Bit = flags_t(1) << 63;
    static constexpr flags_t Muts_Bit = flags_t(1) << 62;

private:
    Proxy(const Def* type, flags_t flags, Defs ops)
        : Def(Node, type, ops, flags) {}

    static constexpr flags_t mk_flags(u32 tag, bool vars, bool muts) {
        return flags_t(tag) | (vars ? Vars_Bit : 0) | (muts ? Muts_Bit : 0);
    }

public:
    using Setters<Proxy>::set;

    /// @name Getters
    ///@{
    u32 tag() const { return u32(flags_); }
    bool tracks_vars() const { return bool(flags() & Vars_Bit); }
    bool tracks_muts() const { return bool(flags() & Muts_Bit); }
    ///@}

    template<u32 Tag>
    static const Proxy* isa(const Def* def) {
        if (auto proxy = def->isa<Proxy>(); proxy && proxy->tag() == Tag) return proxy;
        return nullptr;
    }

    static constexpr auto Node      = mim::Node::Proxy;
    static constexpr size_t Num_Ops = std::dynamic_extent;

private:
    friend class World;
};

// Def - hot inline definitions
// These need Level, Type, Var, and Lit to be complete, so they live here rather than in the class body.
// They are tiny and called millions of times, and `libmim` is a shared object - out of line they would be
// opaque PLT calls in every other TU.
inline World& Def::world() const noexcept {
    // Walks up the type chain till it bottoms out in Level - the only node that actually stores its World.
    // clang-format off
    for (auto def = this;;) {
        switch (def->node_) {
            case Node::Level: return *def->world_;
            case Node::Type: return *def->op(0)->type()->as<Level>()->world_; // op(0) is Type::level
            case Node::Var:  def = def->binder_; break;                      // a Var has no type_ of its own
            default:         def = def->type_;   break;
        }
    }
    // clang-format on
}

inline const Def* Def::type() const noexcept {
    if (auto var = isa<Var>()) return var->binder()->var_type();
    return type_;
}

inline bool Def::equal(const Def* other) const {
    // Level is a singleton and mutables are never hash-consed, so for those identity *is* equality.
    if (mut_ || other->mut_ || node_ == Node::Level) return this == other;

    // A Var carries no ops and flags == 0, so it is identified solely by its binder
    if (auto var = isa<Var>()) return other->isa<Var>() && var->binder() == other->as<Var>()->binder();

    bool result = this->node() == other->node() && this->flags() == other->flags()
               && this->num_ops() == other->num_ops() && this->type() == other->type();

    for (size_t i = 0, e = num_ops(); result && i != e; ++i)
        result &= this->op(i) == other->op(i);

    return result;
}

inline size_t Def::num_projs() const {
    auto a = Lit::isa(arity()).value_or(1);
    return a > std::numeric_limits<size_t>::max() ? std::numeric_limits<size_t>::max() : size_t(a);
}

/// Def::unfold_type of @p def for a diagnostic - Level is the one Def that has no type at all.
/// Streams lazily so that it still renders under the PlainNames guard Error::msg formats within.
inline auto type_of(const Def* def) {
    return fe::StreamFn{[def](std::ostream& os) -> std::ostream& {
        if (auto t = def->unfold_type()) return os << t;
        return os << "<no type>";
    }};
}

} // namespace mim

#ifndef DOXYGEN // clang-format off
/// Format any pointer to a `mim::Def` (or subclass) via its `operator<<`.
template<class T> requires std::derived_from<T, mim::Def> struct std::formatter<      T*> : fe::ostream_formatter {};
template<class T> requires std::derived_from<T, mim::Def> struct std::formatter<const T*> : fe::ostream_formatter {};
template<> struct std::formatter<mim::Muts> : fe::ostream_formatter {};
template<> struct std::formatter<mim::Vars> : fe::ostream_formatter {};
#endif // clang-format on
