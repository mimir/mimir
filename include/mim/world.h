#pragma once

#include <concepts>

#include <functional>
#include <map>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>

#include <fe/arena.h>
#include <fe/log.h>
#include <fe/restore.h>
#include <fe/span.h>
#include <fe/vla.h>

#include "mim/axm.h"
#include "mim/flags.h"
#include "mim/rewrite.h"
#include "mim/seal.h"

#include "mim/util/dbg.h"

namespace mim {

template<class T>
concept Enum = std::is_enum_v<std::remove_reference_t<T>>;

class Driver;
struct Flags;

/// The World represents the whole program and manages creation of MimIR nodes (Def%s).
/// Def%s are hashed into an internal HashSet.
/// The World's factory methods just calculate a hash and lookup the Def, if it is already present, or create a new one
/// otherwise. This corresponds to value numbering.
///
/// You can create several worlds.
/// All worlds are completely independent from each other.
///
/// Note that types are also just Def%s and will be hashed as well.
class World {
public:
    /// World::get_loc together with its interned DbgKey, so pushing/popping a Loc never re-interns it.
    struct CurrLoc {
        Loc loc    = {};
        DbgKey key = {};
    };

    /// @name State
    ///@{
    struct State {
        State() = default;
        State(Sym name)
            : pod{.name = name} {}

        /// [Plain Old Data](https://en.cppreference.com/w/cpp/named_req/PODType)
        struct POD {
            u32 curr_gid     = 0;
            u32 curr_sub     = 0;
            CurrLoc curr_loc = {};
            Sym name;
            mutable bool frozen  = false;
            mutable bool lenient = false;
        } pod;

#ifdef MIM_ENABLE_CHECKS
        ankerl::unordered_dense::set<uint32_t> breakpoints;
        ankerl::unordered_dense::set<uint32_t> watchpoints;
#endif
        friend void swap(State& s1, State& s2) noexcept {
            using std::swap;
            assert((!s1.pod.curr_loc.loc || !s2.pod.curr_loc.loc) && "Why is get_loc() still set?");
            swap(s1.pod, s2.pod);
#ifdef MIM_ENABLE_CHECKS
            swap(s1.breakpoints, s2.breakpoints);
            swap(s1.watchpoints, s2.watchpoints);
#endif
        }
    };

    /// @name Construction & Destruction
    ///@{
    World& operator=(World) = delete;

    explicit World(Driver*, Sym name);
    World(Driver*, const State&);
    World(World&& other) noexcept
        : World(&other.driver(), other.state()) {
        swap(*this, other);
    }
    ~World();

    /// Inherits the State into the new World.
    /// World::curr_gid will be offset to not collide with the original World.
    std::unique_ptr<World> inherit() {
        auto s = state();
        s.pod.curr_gid += move_.sea.size();
        return std::make_unique<World>(&driver(), s);
    }
    ///@}

    /// @name Getters/Setters
    ///@{
    const State& state() const { return state_; }
    Driver& driver() { return *driver_; }
    const Driver& driver() const { return *driver_; }
    fe::Error& error();
    const fe::Error& error() const;

    Sym name() const { return state_.pod.name; }
    void set(Sym name) { state_.pod.name = name; }
    void set(std::string_view name) { state_.pod.name = sym(name); }

    /// Manage global identifier - a unique number for each Def.
    u32 curr_gid() const { return state_.pod.curr_gid; }
    u32 next_gid() { return ++state_.pod.curr_gid; }

    /// Manage run - used to track fixed-point iterations to compute Def::free_vars
    u32 curr_run() const { return data_.curr_run; }
    u32 next_run() { return ++data_.curr_run; }

    /// Retrieve compile Flags.
    Flags& flags();
    ///@}

    using ScopedLoc = fe::Restore<CurrLoc>;
    /// @name Loc
    ///@{
    Loc get_loc() const { return state_.pod.curr_loc.loc; }
    DbgKey dbg_key() const { return state_.pod.curr_loc.key; } ///< World::get_loc, already interned.
    [[nodiscard]] ScopedLoc push(Loc);
    ///@}

    /// @name Sym
    ///@{
    Sym sym(std::string_view);
    Sym sym(const char*);
    Sym sym(const std::string&);
    /// Appends a @p suffix or an increasing number if the suffix already exists.
    Sym append_suffix(Sym name, std::string suffix);
    ///@}

    /// @name Freeze
    /// In frozen state the World does not create any nodes.
    /// Dumping freezes: a dump that allocated gids would perturb the very program you are debugging.
    /// So whatever a frozen query cannot answer from what is already there comes back as `nullptr`.
    ///@{
    bool is_frozen() const { return state_.pod.frozen; }

    /// Freezes the World until the end of the scope and restores the previous frozen state afterwards:
    /// ```
    /// {
    ///     auto _ = world.freeze();
    ///     // do stuff
    /// }
    /// ```
    [[nodiscard]] auto freeze() const { return fe::Restore(state_.pod.frozen, true); }
    ///@}

    /// @name Lenient
    /// A lenient World builds ill-typed App%s and Tuple%s instead of reporting them.
    /// An Analysis rewrites under partial substitutions, which may disagree with dependent types until its fixed point.
    ///@{
    bool is_lenient() const { return state_.pod.lenient; }
    [[nodiscard]] auto lenient() const { return fe::Restore(state_.pod.lenient, true); }
    ///@}

    /// @name Debugging Features
    ///@{
#ifdef MIM_ENABLE_CHECKS
    const auto& breakpoints() { return state_.breakpoints; }
    const auto& watchpoints() { return state_.watchpoints; }

    const Def* gid2def(u32 gid); ///< Lookup Def by @p gid.
    void breakpoint(u32 gid);    ///< Trigger breakpoint in your debugger when creating      a Def with this @p gid.
    void watchpoint(u32 gid);    ///< Trigger breakpoint in your debugger when Def::set%ting a Def with this @p gid.

    World& verify(); ///< Verifies that all externals() and annexes() are Def::is_closed(), if `MIM_ENABLE_CHECKS`.
#else
    World& verify() { return *this; }
#endif
    ///@}

    /// Maps names to external mutables.
    /// Several names may alias one external, and an external may have been forwarded to an α-equivalent one since,
    /// so all lookups go through Def::canonical.
    class Externals {
    public:
        ///@name Get muts
        ///@{
        fe::Vector<Def*> muts() const; ///< Each external once, even if several names alias it.
        /// Same as muts(); the copy allows you to modify the Externals while iterating.
        /// @note The iteration will see all old externals, of course.
        fe::Vector<Def*> mutate() const { return muts(); }
        Def* operator[](Sym name) const;                ///< Lookup by @p name.
        size_t size() const { return sym2mut_.size(); } ///< Number of names.
        /// Each name with its external; an alias is a name other than the external's Def::sym.
        fe::Vector<std::pair<Sym, Def*>> names() const;
        ///@}

        ///@name externalize/internalize
        ///@{
        void externalize(Def*);         ///< Under its Def::sym.
        void alias(Sym name, Def* mut); ///< Adds @p name for the external @p mut.
        void internalize(Def*);         ///< Drops all names of the external.
        ///@}

        friend void swap(Externals& ex1, Externals& ex2) noexcept {
            using std::swap;
            swap(ex1.sym2mut_, ex2.sym2mut_);
        }

    private:
        std::map<Sym, Def*> sym2mut_;
    };

    class Annexes {
    public:
        struct Entry {
            Sym sym;
            const Def* def;
        };

        Annexes(Driver* driver)
            : driver_(driver) {}

        /// @name Getters
        ///@{
        Driver& driver() { return *driver_; }
        /// An annex's flags map to its full name and its Def.
        auto& flags2entry() { return flags2entry_; }
        const auto& flags2entry() const { return flags2entry_; }
        auto entries() const { return flags2entry_ | std::views::values; }
        auto defs() const {
            return entries() | std::views::transform([](const Entry& e) { return e.def; });
        }
        auto& sym2flags() { return sym2flags_; }
        const auto& sym2flags() const { return sym2flags_; }
        /// The flags of the annex @p def, if it is one.
        const flags_t* flags(const Def* d) const { return d->is_annex() ? fe::lookup(def2flags_, d) : nullptr; }
        /// Like flags() but only for an Axm or a non-Lam mutable - whose identity phases must preserve.
        /// An immutable annex is hash-consed with every equal Def, so it has no identity to preserve.
        const flags_t* opaque(const Def* d) const {
            return d->isa<Axm>() || (d->isa_mut() && !d->isa_mut<Lam>()) ? flags(d) : nullptr;
        }
        size_t size() const { return flags2entry_.size(); }
        ///@}

        /// @name attach
        ///@{
        const Def* attach(flags_t, Sym, const Def*);
        const Def* attach(plugin_t p, tag_t t, sub_t s, Sym sym, const Def* def) {
            return attach(Annex::flags(p, t, s), sym, def);
        }

        /// Registers a further Sym for an *already* attach()ed annex, sharing its flags_t; @see mim::ast::AliasDecl.
        void attach_alias(flags_t, Sym);
        void attach_alias(plugin_t p, tag_t t, sub_t s, Sym sym) { attach_alias(Annex::flags(p, t, s), sym); }
        ///@}

        /// @name Iterators
        ///@{
        auto begin() const { return flags2entry_.cbegin(); }
        auto end() const { return flags2entry_.cend(); }
        ///@}

        friend void swap(Annexes& a1, Annexes& a2) noexcept {
            using std::swap;
            // clang-format off
            swap(a1.driver_,      a2.driver_);
            swap(a1.flags2entry_, a2.flags2entry_);
            swap(a1.sym2flags_,   a2.sym2flags_);
            swap(a1.def2flags_,   a2.def2flags_);
            // clang-format on
        }

    private:
        Driver* driver_;
        std::map<flags_t, Entry> flags2entry_; ///< Authoritative annex table; iterated in flags order.
        std::map<Sym, flags_t> sym2flags_;     ///< Reverse index: an annex's full name to its flags.
        DefMap<flags_t> def2flags_;            ///< Reverse index: an annex's Def to its flags.
    };

    /// @name Externals & Annexes
    ///@{
    const Externals& externals() const { return move_.externals; }
    Externals& externals() { return move_.externals; }

    Annexes& annexes() { return move_.annexes; }
    Sealer& sealer() { return move_.sealer; }
    const Annexes& annexes() const { return move_.annexes; }

    /// Lookup annex by Sym.
    const Def* annex(Sym sym);

    /// Lookup annex by flags.
    /// An annex this World does not have yet is imported from Driver::library.
    const Def* annex(flags_t flags) {
        if (auto e = fe::lookup(annexes().flags2entry(), flags)) return e->def;
        return annex_miss(flags);
    }

    /// Lookup annex by Axm::id
    const Def* annex(Enum auto id) { return annex(Annex::flags(id)); }

    /// Get Axm from a plugin.
    /// Can be used to get an Axm without sub-tags.
    /// E.g. use `w.annex<mem::M>();` to get the `mem.M` Axm.
    template<annex_without_subs id>
    const Def* annex() {
        return annex(Annex::base<id>());
    }

    /// Imports @p def of Driver::library into this World.
    const Def* import(const Def* def) { return importer_.import(def); }
    ///@}

    /// @name Level, Type, Var, Proxy, Hole
    ///@{
    const Level* type_level() { return data_.type_level; }
    const Def* lsucc(const Def* op, level_t offset = 1);
    const Def* lmax(Defs levels);
    const Def* level(Defs types); ///< The lmax of the levels of all @p types, each of which must be a `Type level`.
    const Type* type(const Def* level);
    /// Placeholder type of a mutable whose sort Def::finalize infers from its ops.
    const Level* type_pending() { return type_level(); }
    const Type* type_infer_level() { return type(mut_hole_level()); }
    /// Postpones `lmax = level` as it does not determine the level Hole%s of @p lmax yet.
    void postpone(const LMax* lmax, const Def* level) { move_.levels.push_back({lmax, level, get_loc()}); }
    /// Defaults the level Hole%s of all postponed constraints that are still unknown to `0` and checks them.
    void solve_levels();
    template<level_t level = 0>
    const Type* type() {
        if constexpr (level == 0)
            return data_.type_0;
        else if constexpr (level == 1)
            return data_.type_1;
        else
            return type(lit_level(level));
    }
    const Def* var(Def* mut);
    /// The sole inhabitant of @p type, if it has exactly one, `nullptr` otherwise.
    const Def* inhabitant(const Def* type) {
        // Every elimination asks, so the common case is decided inline.
        switch (type->node()) {
            case Node::App: {
                auto app = type->as<App>();
                return app->callee()->isa<Idx>() && Lit::isa(app->arg()) == 1 ? lit_idx_1_0() : nullptr;
            }
            case Node::Single:
            case Node::Sigma:
            case Node::Arr:
            case Node::Variant: return inhabitant_(type);
            default: return nullptr;
        }
    }
    /// @see Proxy::tracks_vars, Proxy::tracks_muts
    const Proxy* proxy(const Def* type, Defs ops, u32 tag, bool vars = false, bool muts = false) {
        return unify<Proxy>(type, Proxy::mk_flags(tag, vars, muts), ops);
    }

    Hole* mut_hole(const Def* type) { return insert<Hole>(type); }
    Hole* mut_hole_level() { return mut_hole(type_level()); }
    Hole* mut_hole_type() { return mut_hole(type_infer_level()); }
    ///@}

    /// @name Axm
    ///@{
    const Axm* axm(NormalizeFn n, u8 curry, u8 trip, const Def* type, plugin_t p, tag_t t, sub_t s) {
        return unify<Axm>(n, curry, trip, type, p, t, s);
    }
    const Axm* axm(const Def* type, plugin_t p, tag_t t, sub_t s) { return axm(nullptr, 0, 0, type, p, t, s); }

    /// Builds a fresh Axm with descending Axm::sub.
    /// This is useful during testing to come up with some entity of a specific type.
    /// It uses the plugin Axm::Global_Plugin and starts with `0` for Axm::sub and counts up from there.
    /// The Axm::tag is set to `0` and the Axm::normalizer to `nullptr`.
    const Axm* axm(NormalizeFn n, u8 curry, u8 trip, const Def* type) {
        return axm(n, curry, trip, type, Annex::Global_Plugin, 0, state_.pod.curr_sub++);
    }
    const Axm* axm(const Def* type) { return axm(nullptr, 0, 0, type); } ///< See above.
    ///@}

    /// @name Pi
    ///@{
    // clang-format off
    const Pi* pi(const Def* dom, const Def* codom, bool implicit = false) { return unify<Pi>(Pi::infer(dom, codom), dom, codom, implicit); }
    const Pi* pi(Defs       dom, const Def* codom, bool implicit = false) { return pi(sigma(dom), codom, implicit); }
    const Pi* pi(const Def* dom, Defs       codom, bool implicit = false) { return pi(dom, sigma(codom), implicit); }
    const Pi* pi(Defs       dom, Defs       codom, bool implicit = false) { return pi(sigma(dom), sigma(codom), implicit); }
    Pi*   mut_pi(const Def* type,                  bool implicit = false) { return insert<Pi>(type, implicit); }
    // clang-format on
    ///@}

    /// @name Cn
    /// Pi with codom mim::Bot%tom
    ///@{
    // clang-format off
    const Pi* cn(                                                       ) { return cn(sigma(   ),                   false); }
    const Pi* cn(const Def* dom,                   bool implicit = false) { return pi(      dom ,    type_bot(), implicit); }
    const Pi* cn(Defs       dom,                   bool implicit = false) { return cn(sigma(dom),                implicit); }
    const Pi* fn(const Def* dom, const Def* codom, bool implicit = false) { return cn({     dom ,    cn(codom)}, implicit); }
    const Pi* fn(Defs       dom, const Def* codom, bool implicit = false) { return fn(sigma(dom),       codom,   implicit); }
    const Pi* fn(const Def* dom, Defs       codom, bool implicit = false) { return fn(      dom , sigma(codom),  implicit); }
    const Pi* fn(Defs       dom, Defs       codom, bool implicit = false) { return fn(sigma(dom), sigma(codom),  implicit); }
    // clang-format on
    ///@}

    /// @name Lam
    ///@{
    const Def* filter(Lam::Filter filter) {
        if (auto b = std::get_if<bool>(&filter)) return lit_bool(*b);
        return std::get<const Def*>(filter);
    }
    const Lam* lam(const Pi* pi, Lam::Filter f, const Def* body) { return unify<Lam>(pi, filter(f), body); }
    Lam* mut_lam(const Pi* pi) { return insert<Lam>(pi); }
    // clang-format off
    const Lam* con(const Def* dom,                   Lam::Filter f, const Def* body) { return unify<Lam>(cn(dom        ), filter(f), body); }
    const Lam* con(Defs       dom,                   Lam::Filter f, const Def* body) { return unify<Lam>(cn(dom        ), filter(f), body); }
    const Lam* lam(const Def* dom, const Def* codom, Lam::Filter f, const Def* body) { return unify<Lam>(pi(dom,  codom), filter(f), body); }
    const Lam* lam(Defs       dom, const Def* codom, Lam::Filter f, const Def* body) { return unify<Lam>(pi(dom,  codom), filter(f), body); }
    const Lam* lam(const Def* dom, Defs       codom, Lam::Filter f, const Def* body) { return unify<Lam>(pi(dom,  codom), filter(f), body); }
    const Lam* lam(Defs       dom, Defs       codom, Lam::Filter f, const Def* body) { return unify<Lam>(pi(dom,  codom), filter(f), body); }
    const Lam* fun(const Def* dom, const Def* codom, Lam::Filter f, const Def* body) { return unify<Lam>(fn(dom,  codom), filter(f), body); }
    const Lam* fun(Defs       dom, const Def* codom, Lam::Filter f, const Def* body) { return unify<Lam>(fn(dom,  codom), filter(f), body); }
    const Lam* fun(const Def* dom, Defs       codom, Lam::Filter f, const Def* body) { return unify<Lam>(fn(dom,  codom), filter(f), body); }
    const Lam* fun(Defs       dom, Defs       codom, Lam::Filter f, const Def* body) { return unify<Lam>(fn(dom,  codom), filter(f), body); }
    Lam*   mut_con(const Def* dom                  ) { return insert<Lam>(cn(dom       )); }
    Lam*   mut_con(Defs       dom                  ) { return insert<Lam>(cn(dom       )); }
    Lam*   mut_lam(const Def* dom, const Def* codom) { return insert<Lam>(pi(dom, codom)); }
    Lam*   mut_lam(Defs       dom, const Def* codom) { return insert<Lam>(pi(dom, codom)); }
    Lam*   mut_lam(const Def* dom, Defs       codom) { return insert<Lam>(pi(dom, codom)); }
    Lam*   mut_lam(Defs       dom, Defs       codom) { return insert<Lam>(pi(dom, codom)); }
    Lam*   mut_fun(const Def* dom, const Def* codom) { return insert<Lam>(fn(dom, codom)); }
    Lam*   mut_fun(Defs       dom, const Def* codom) { return insert<Lam>(fn(dom, codom)); }
    Lam*   mut_fun(const Def* dom, Defs       codom) { return insert<Lam>(fn(dom, codom)); }
    Lam*   mut_fun(Defs       dom, Defs       codom) { return insert<Lam>(fn(dom, codom)); }
    // clang-format on
    ///@}

    /// @name Rho
    ///@{
    // clang-format off
    const Rho* rho(const Def* dom, const Def* codom) { return unify<Rho>(Rho::infer(dom, codom), dom, codom); }
    const Rho* rho(Defs       dom, const Def* codom) { return rho(sigma(dom), codom); }
    const Rho* rho(const Def* dom, Defs       codom) { return rho(dom, sigma(codom)); }
    const Rho* rho(Defs       dom, Defs       codom) { return rho(sigma(dom), sigma(codom)); }
    Rho*   mut_rho(const Def* type                 ) { return insert<Rho>(type); }
    // clang-format on
    ///@}

    /// @name Rule
    ///@{
    const Rule* rule(const Rho* rho, const Def* meta, const Def* lhs, const Def* guard, const Def* rhs);
    Rule* mut_rule(const Rho* rho) { return insert<Rule>(rho); }
    ///@}

    /// @name Fire
    ///@{
    const Def* fire(const Def* callee, const Def* arg);
    const Def* fire(const Def* callee, Defs args) { return fire(callee, tuple(args)); }
    ///@}

    /// @name App
    ///@{
    template<bool Normalize = true>
    const Def* app(const Def* callee, const Def* arg);
    template<bool Normalize = true>
    const Def* app(const Def* callee, Defs args) {
        return app<Normalize>(callee, tuple(args));
    }
    const Def* raw_app(const Axm* axm, u8 curry, u8 trip, const Def* type, const Def* callee, const Def* arg);
    const Def* raw_app(const Def* type, const Def* callee, const Def* arg);
    const Def* raw_app(const Def* type, const Def* callee, Defs args) { return raw_app(type, callee, tuple(args)); }
    ///@}

    /// @name Sigma
    ///@{
    Sigma* mut_sigma(const Def* type, size_t size) { return insert<Sigma>(type, size); }
    /// A *mutable* Sigma of type @p level.
    template<level_t level = 0>
    Sigma* mut_sigma(size_t size) {
        return mut_sigma(type<level>(), size);
    }
    const Def* sigma(Defs ops);
    const Sigma* sigma() { return data_.sigma; } ///< The unit type within Type 0.
    ///@}

    /// @name Arr & Pack
    ///@{
    // clang-format off
    template<level_t level = 0>
    Arr* mut_arr() {
        return mut_arr(type<level>());
    }
    Arr * mut_arr (const Def* type) { return mut_seq(false, type)->as<Arr >(); }
    Pack* mut_pack(const Def* type) { return mut_seq(true , type)->as<Pack>(); }
    const Def* arr (Shape         shape, const Def* body) { return seq(false, shape, body); }
    const Def* pack(Shape         shape, const Def* body) { return seq(true , shape, body); }
    const Def* arr (Defs          shape, const Def* body) { return seq(false, shape, body); }
    const Def* pack(Defs          shape, const Def* body) { return seq(true , shape, body); }
    const Def* arr (fe::View<u64> shape, const Def* body) { return seq(false, shape, body); }
    const Def* pack(fe::View<u64> shape, const Def* body) { return seq(true , shape, body); }
    const Def* arr (u64               n, const Def* body) { return seq(false,     n, body); }
    const Def* pack(u64               n, const Def* body) { return seq(true ,     n, body); }
    // clang-format on
    ///@}

    /// @name prod
    /// Generic constructor for tuple or sigma.
    ///@{
    const Def* prod(bool term, Defs ops) { return term ? tuple(ops) : sigma(ops); }
    const Def* prod(bool term) { return term ? (const Def*)tuple() : (const Def*)sigma(); } ///< `()` or `[]`.
    ///@}

    /// @name Seq
    /// These either build a Pack or an Arr depending on the first argument.
    /// Oftentimes, the logic for Pack%s and Arr%ays can be quite similar; these methods help factoring such code.
    ///@{
    Seq* mut_seq(bool is_pack, const Def* type) { return is_pack ? (Seq*)insert<Pack>(type) : insert<Arr>(type); }
    const Def* seq(bool is_pack, Shape shape, const Def* body);
    const Def* seq(bool is_pack, Defs shape, const Def* body);
    const Def* seq(bool is_pack, u64 n, const Def* body) { return seq(is_pack, lit_nat(n), body); }
    const Def* seq(bool is_pack, fe::View<u64> shape, const Def* body) {
        return seq(is_pack, DefVec(shape, [this](u64 n) { return lit_nat(n); }), body);
    }

    /// @p s without its leading @p k axes - its body once @p k covers all of them; `nullptr` if that isn't a type.
    const Def* drop(const Seq* s, nat_t k);
    /// `«i: a; «j: b; T»»` -> `«v: (a, b); T»` - the inverse of World::peel, for a nest that World::seq
    /// cannot fuse on construction because its body still binds an index. Yields a Def::zonk_mut @p seq if the
    /// nest is ragged, i.e. if the inner extents depend on the outer index.
    const Def* fuse(Seq* seq);
    /// @p seq with the axes covered by @p index peeled off - the element itself once @p index covers all of them.
    const Def* peel(const Seq* seq, const Def* index);
    /// The type of an index into @p shape: `Idx n`, a Sigma of those, or `«i: r; Idx (s#i)»` for a dynamic rank.
    const Def* type_indices(Shape shape);
    ///@}

    /// @name Tuple
    ///@{
    const Def* tuple(Defs ops);
    /// Ascribes @p type to this tuple - needed for dependently typed and mutable Sigma%s.
    const Def* tuple(const Def* type, Defs ops);
    const Tuple* tuple() { return data_.tuple; } ///< the unit value of type `[]`
    const Def* tuple(Sym sym);                   ///< Converts @p sym to a tuple of type '«n; I8»'.
    ///@}

    /// @name Extract
    ///@{
    const Def* extract(const Def* d, const Def* i);
    const Def* extract(const Def* d, nat_t a, nat_t i) { return extract(d, lit_idx(a, i)); }
    const Def* extract(const Def* d, u64 i) { return extract(d, Lit::as(d->arity()), i); }
    /// Builds `(f, t)#cond`.
    /// @note Expects @p cond as first, @p t as second, and @p f as third argument.
    const Def* select(const Def* cond, const Def* t, const Def* f) { return extract(tuple({f, t}), cond); }
    ///@}

    /// @name Insert
    ///@{
    const Def* insert(const Def* d, const Def* i, const Def* val);
    const Def* insert(const Def* d, nat_t a, nat_t i, const Def* val) { return insert(d, lit_idx(a, i), val); }
    const Def* insert(const Def* d, u64 i, const Def* val) { return insert(d, Lit::as(d->arity()), i, val); }
    ///@}

    /// @name Lit
    ///@{
    const Lit* lit(const Def* type, flags_t val);
    const Lit* lit_level(u64 level) {
        return level == 0 ? lit_level_0() : level == 1 ? lit_level_1() : lit(type_level(), level);
    }
    const Lit* lit_level_0() { return data_.lit_level_0; }
    const Lit* lit_level_1() { return data_.lit_level_1; }
    /// Def::arity of a Sigma is `lit_nat(num_ops())` and Def::num_projs reads it straight back out, so a plain
    /// World::lit would hash-cons a Lit just to launder an integer. Worth ~4% of an `-Og` Debug compile.
    static constexpr size_t Num_Lit_Nats = 64;

    const Lit* lit_nat(nat_t a) { return a < Num_Lit_Nats ? data_.lit_nats[size_t(a)] : lit(type_nat(), a); }
    const Lit* lit_nat_0() { return data_.lit_nats[0]; }
    const Lit* lit_nat_1() { return data_.lit_nats[1]; }
    const Lit* lit_nat_max() { return data_.lit_nat_max; }
    const Lit* lit_idx_1_0() { return data_.lit_idx_1_0; }
    // clang-format off
    const Lit* lit_i1()  { return lit_nat(Idx::bitwidth2size( 1)); }
    const Lit* lit_i2()  { return lit_nat(Idx::bitwidth2size( 2)); }
    const Lit* lit_i4()  { return lit_nat(Idx::bitwidth2size( 4)); }
    const Lit* lit_i8()  { return lit_nat(Idx::bitwidth2size( 8)); }
    const Lit* lit_i16() { return lit_nat(Idx::bitwidth2size(16)); }
    const Lit* lit_i32() { return lit_nat(Idx::bitwidth2size(32)); }
    const Lit* lit_i64() { return lit_nat(Idx::bitwidth2size(64)); }
    /// Constructs a Lit of type Idx of size @p size.
    const Lit* lit_idx(nat_t size, nat_t val) { return lit(type_idx(size), val); }

    const Lit* lit_idx(std::integral auto val) { return lit_idx(Idx::bitwidth2size(sizeof(val) * 8), val); }

    /// Constructs a Lit @p of type Idx of size 2^width.
    const Lit* lit_int(u64 width, nat_t val) { return lit_idx(Idx::bitwidth2size(width), val); }
    const Lit* lit_i1 (bool val) { return lit_int( 1, u64(val)); }
    const Lit* lit_i2 (u8   val) { return lit_int( 2, u64(val)); }
    const Lit* lit_i4 (u8   val) { return lit_int( 4, u64(val)); }
    const Lit* lit_i8 (u8   val) { return lit_int( 8, u64(val)); }
    const Lit* lit_i16(u16  val) { return lit_int(16, u64(val)); }
    const Lit* lit_i32(u32  val) { return lit_int(32, u64(val)); }
    const Lit* lit_i64(u64  val) { return lit_int(64, u64(val)); }
    // clang-format on

    /// Constructs a Lit of type Idx of size @p mod.
    /// The value @p val will be adjusted modulo @p mod.
    /// `Idx 0` has no values, so its only literal is the `0` that World::lit tolerates as a placeholder.
    const Lit* lit_idx_mod(nat_t mod, nat_t val) {
        return lit_idx(mod, mod == 0 ? 0 : fe::has_single_bit(mod) ? val & (mod - 1) : val % mod);
    }

    const Lit* lit_bool(bool val) { return data_.lit_bool[size_t(val)]; }
    const Lit* lit_ff() { return data_.lit_bool[0]; }
    const Lit* lit_tt() { return data_.lit_bool[1]; }
    ///@}

    /// @name Lattice
    ///@{
    template<bool Up>
    const Def* ext(const Def* type);
    const Def* bot(const Def* type) { return ext<false>(type); }
    const Def* top(const Def* type) { return ext<true>(type); }
    const Def* type_bot() { return data_.type_bot; }
    const Def* type_top() { return data_.type_top; }
    ///@}

    /// @name Variant
    ///@{
    Variant* mut_variant(const Def* type, size_t size) { return insert<Variant>(type, size); }
    const Def* variant(Defs ops);
    const Def* inj(const Def* type, const Def* value);              ///< Injects @p value into the nominal @p type.
    const Def* inj(const Def* type, nat_t index, const Def* value); ///< Injects @p value as case @p index of a Variant.
    const Def* match(Defs);
    ///@}

    /// @name Types
    ///@{
    const Nat* type_nat() { return data_.type_nat; }
    const Idx* type_idx() { return data_.type_idx; }
    const Def* type_idx(const Def* size) { return app(type_idx(), size); }
    const Def* type_idx(nat_t size) { return type_idx(lit_nat(size)); }

    /// Constructs a type Idx of size 2^width.
    const Def* type_int(u64 width) { return type_idx(lit_nat(Idx::bitwidth2size(width))); }
    // clang-format off
    const Def* type_bool() { return data_.type_bool; }
    const Def* type_i1()   { return data_.type_bool; }
    const Def* type_i2()   { return type_int( 2);    }
    const Def* type_i4()   { return type_int( 4);    }
    const Def* type_i8()   { return type_int( 8);    }
    const Def* type_i16()  { return type_int(16);    }
    const Def* type_i32()  { return type_int(32);    }
    const Def* type_i64()  { return type_int(64);    }
    // clang-format on
    ///@}

    /// @name Nominal Newtypes
    ///@{
    const Nom* nom(flags_t key, const Def* type);      ///< Make @p type Nom%inal under @p key.
    const Def* name(const Def* nom, const Def* struc); ///< Name a @p struc%tural to make it @p nom%inal.
    const Def* struc(const Def* nom);                  ///< Get the structural part of a @p nom%inal.
    ///@}

    /// @name implicit_app - Cope with implicit Arguments
    /// Places Hole%s as demanded by Pi::is_implicit() and then apps @p arg.
    ///@{
    const Def* implicit_holes(const Def* callee); ///< Only places the Hole%s.
    template<bool Normalize = true>
    const Def* implicit_app(const Def* callee, const Def* arg);
    template<bool Normalize = true>
    const Def* implicit_app(const Def* callee, Defs args) {
        return implicit_app<Normalize>(callee, tuple(args));
    }
    template<bool Normalize = true>
    const Def* implicit_app(const Def* callee, nat_t arg) {
        return implicit_app<Normalize>(callee, lit_nat(arg));
    }
    template<bool Normalize = true>
    const Def* implicit_app(const Def* callee, Enum auto arg)
        requires std::is_same_v<std::underlying_type_t<decltype(arg)>, u64> {
        return implicit_app<Normalize>(callee, lit_nat(std::to_underlying(arg)));
    }
    ///@}

    /// @name call
    /// Complete curried call of @p callee obeying implicits.
    ///@{
    template<bool Normalize = true, class... Args>
    const Def* call(const Def* callee, auto&& arg, Args&&... args) {
        return call<Normalize>(implicit_app<Normalize>(callee, std::forward<decltype(arg)>(arg)),
                               std::forward<Args>(args)...);
    }

    /// Base case.
    template<bool Normalize = true>
    const Def* call(const Def* callee, auto&& arg) {
        return implicit_app<Normalize>(callee, std::forward<decltype(arg)>(arg));
    }

    /// Annex overload with enum instance as first argument.
    template<Enum Id, bool Normalize = true, class... Args>
    const Def* call(Id id, Args&&... args) {
        return call<Normalize>(annex(id), std::forward<Args>(args)...);
    }

    /// Annex overload with enum tempalte argument @p Id for annexes w/o subtag.
    template<class Id, bool Normalize = true, class... Args>
    requires std::is_enum_v<Id> const Def* call(Args&&... args) {
        return call<Normalize>(annex<Id>(), std::forward<Args>(args)...);
    }

    /// Annex overload with `flags_t` as first argument.
    template<bool Normalize = true, class... Args>
    const Def* call(flags_t id, Args&&... args) {
        return call<Normalize>(annex(id), std::forward<Args>(args)...);
    }
    ///@}

    /// @name Singletons
    ///@{
    const Def* single(const Def*); ///< Singleton type formation.
    const Def* wrap(const Def*);   ///< Singleton term introduction.
    const Def* unwrap(const Def*); ///< Singleton term elimination. @note There is no explicite Unwrap node.
    ///@}

    /// @name Vars & Muts
    /// Manges sets of Vars and Muts.
    ///@{
    [[nodiscard]] auto& vars() { return move_.vars; }
    [[nodiscard]] auto& muts() { return move_.muts; }
    [[nodiscard]] const auto& vars() const { return move_.vars; }
    [[nodiscard]] const auto& muts() const { return move_.muts; }

    /// Yields the new body of `[mut->var() -> arg]mut`.
    /// The new body may have fewer elements as `mut->num_ops()` according to Def::reduction_offset.
    /// E.g. a Pi has a Pi::reduction_offset of 1, and only Pi::dom will be reduced - *not* Pi::codom.
    Defs reduce(const Var* var, const Def* arg);

    /// As above but reduces *only* the @p i th op.
    /// A dependent Sigma is projected while it is still being built - its later ops do not exist yet - so reducing
    /// all of them is not an option there.
    const Def* reduce(const Var* var, const Def* arg, size_t i);

    /// The type of component @p i of the @p n-ary @p type, given its leading components @p parts.
    const Def* component(const Def* type, Defs parts, size_t n, size_t i);
    ///@}

    /// @name for_each
    /// Visits all closed mutables in this World.
    ///@{
    void for_each(bool elide_empty, std::function<void(Def*)>);

    template<class M>
    void for_each(bool elide_empty, std::invocable<M*> auto f) {
        for_each(elide_empty, [f](Def* m) {
            if (auto mut = m->template isa<M>()) f(mut);
        });
    }
    ///@}

    /// @name dump/log
    ///@{
    const fe::Log& log() const;   ///< Log via `log().e("...", args)` etc.; owned by the Driver.
    void dump(std::ostream& os);  ///< Dump to @p os.
    void dump();                  ///< Dump to `std::cout`.
    void debug_dump();            ///< Dump in Debug build if World::log::level is fe::Log::Level::Debug.
    void write(const char* file); ///< Write to a file named @p file.
    void write();                 ///< Same above but file name defaults to World::name.
    ///@}

    /// @name dot
    /// GraphViz output.
    ///@{

    /// Dumps DOT to @p os, configured via @p cfg (see DotConfig).
    void dot(std::ostream& os, DotConfig cfg = {}) const;
    /// Same as above but write to @p file or `std::cout` if @p file is `nullptr`.
    void dot(const char* file = nullptr, DotConfig cfg = {}) const;
    ///@}

private:
    const Def* annex_miss(flags_t);
    const Def* tuple(const Def* type, Defs ops, bool may_be_uniform);
    void check_tuple(const Tuple*);

    Shape check_index(const Def* index); ///< Validates @p index and folds its size-1 axes away.
    /// Type-checks a *scalar* @p index of `Idx size`; `true` if the axis has folded out of @p type.
    bool is_folded_axis(const Def* type, const Def* index, const Def* size);
    const Def* extract1(const Def* d, const Def* i); ///< World::extract for a *scalar* @p i.
    const Def* extract_fused(const Def* d, Shape i); ///< World::extract for an @p i that no longer folds.
    const Def* inhabitant_(const Def* type);         ///< World::inhabitant for an aggregate or Single @p type.

    /// @name Put into Sea of Nodes
    ///@{
    /// Common tail of World::unify \& World::insert, right after World::allocate.
    void stamp(auto* def) {
        if (get_loc()) def->set(dbg_key()); // pre-interned: no Driver lookup inside this window
#ifdef MIM_ENABLE_CHECKS
        if (flags().trace_gids) std::println("{}: {} - {}", def->node_name(), def->gid(), def->flags());
#endif
    }

    template<class A>
    static constexpr bool Is_Def_Ptr = std::is_pointer_v<A> && std::is_const_v<std::remove_pointer_t<A>>
                                    && std::is_base_of_v<Def, std::remove_cv_t<std::remove_pointer_t<A>>>;

    template<class A>
    static bool is_stale_arg(const A& arg) {
        if constexpr (Is_Def_Ptr<A>)
            return arg && Sealer::is_stale(arg);
        else if constexpr (std::is_convertible_v<const A&, Defs> && !std::is_pointer_v<A>)
            return std::ranges::any_of(Defs(arg), [](const Def* def) { return def && Sealer::is_stale(def); });
        else
            return false;
    }

    template<class A>
    static decltype(auto) canon_arg(A&& arg) {
        using D = std::remove_cvref_t<A>;
        if constexpr (Is_Def_Ptr<D>) {
            if (!arg) return D(arg);
            auto res = Sealer::canon(arg);
            if constexpr (std::is_same_v<D, const Def*>)
                return res;
            else
                return res->template as<std::remove_cv_t<std::remove_pointer_t<D>>>();
        } else if constexpr (std::is_convertible_v<const D&, Defs> && !std::is_pointer_v<D>) {
            auto res = DefVec();
            for (auto def : Defs(arg))
                res.emplace_back(def ? Sealer::canon(def) : def);
            return res;
        } else {
            return std::forward<A>(arg);
        }
    }

    template<class T, class... Args>
    const T* unify(Args&&... args) {
        if (!is_frozen() && (is_stale_arg(args) || ...)) [[unlikely]]
            return unify_<T>(canon_arg(std::forward<Args>(args))...);
        return unify_<T>(std::forward<Args>(args)...);
    }

    template<class T, class... Args>
    const T* unify_(Args&&... args) {
        auto num_ops = T::Num_Ops;
        if constexpr (T::Num_Ops == std::dynamic_extent) {
            auto&& last = std::get<sizeof...(Args) - 1>(std::forward_as_tuple(std::forward<Args>(args)...));
            num_ops     = last.size();
        }

        auto state = move_.arena.defs.state();
        auto def   = allocate<T>(num_ops, std::forward<Args>(args)...);
        assert(!def->isa_mut());
        stamp(def);

#ifdef MIM_ENABLE_CHECKS
        if (flags().reeval_breakpoints && breakpoints().contains(def->gid())) fe::breakpoint();
        for (auto op : def->ops())
            assert(&op->world() == this && "op of new Def belongs to a different World");
        assert((!def->type() || &def->type()->world() == this) && "type of new Def belongs to a different World");
#endif

        if (is_frozen()) {
            auto i = move_.sea.find(def);
            deallocate<T>(state, def);
            if (i != move_.sea.end()) return static_cast<const T*>(*i);
            return nullptr;
        }

        if (auto [i, ins] = move_.sea.emplace(def); !ins) {
            deallocate<T>(state, def);
            Sealer::freshen(*i);
            return static_cast<const T*>(*i);
        }
        Sealer::freshen(def);
        // Most constructions are hash-cons hits, so only a fresh node pays for its local Vars and Muts.
        if constexpr (!std::is_same_v<T, Var>) def->collect_locals();

#ifdef MIM_ENABLE_CHECKS
        if (!flags().reeval_breakpoints && breakpoints().contains(def->gid())) fe::breakpoint();
#endif
        return def;
    }

    /// Like World::unify but yields the sole inhabitant of a singleton @p type instead, as World::var does.
    template<class T, class... Args>
    const Def* unify_elim(const Def* type, Args&&... args) {
        if (type) // nullptr in a frozen World
            if (auto inhabitant = this->inhabitant(type)) return inhabitant;
        return unify<T>(type, std::forward<Args>(args)...);
    }

    template<class T>
    void deallocate(fe::Arena::State state, const T* ptr) {
        --state_.pod.curr_gid;
        ptr->~T();
        move_.arena.defs.deallocate(state);
    }

    template<class T, class... Args>
    T* insert(Args&&... args) {
        if (is_frozen()) return nullptr;

        auto num_ops = T::Num_Ops;
        if constexpr (T::Num_Ops == std::dynamic_extent)
            num_ops = std::get<sizeof...(Args) - 1>(std::forward_as_tuple(std::forward<Args>(args)...));

        auto def = allocate<T>(num_ops, std::forward<Args>(args)...);
        if (def->mut_) def->hash_ = fe::hash_combine(0, def->gid());
        stamp(def);

#ifdef MIM_ENABLE_CHECKS
        if (breakpoints().contains(def->gid())) fe::breakpoint();
#endif
        fe::assert_emplace(move_.sea, def);
        if (def->mut_)
            move_.sealer.track(def);
        else if constexpr (!std::is_same_v<T, Var>)
            def->collect_locals();
        return def;
    }

#if !defined(_MSC_VER) && !defined(NDEBUG)
    struct Lock {
        Lock() { assert((guard_ = !guard_) && "you are not allowed to recursively invoke allocate"); }
        ~Lock() { guard_ = !guard_; }
        static inline bool guard_ = false;
    };
#else
    struct Lock {
        ~Lock() {}
    };
#endif

    template<class T, class... Args>
    T* allocate(size_t num_ops, Args&&... args) {
        static_assert(sizeof(Def) == sizeof(T),
                      "you are not allowed to introduce any additional data in subclasses of Def");
        auto lock      = Lock();
        auto num_bytes = sizeof(Def) + sizeof(uintptr_t) * num_ops;
        auto ptr       = move_.arena.defs.allocate(num_bytes, alignof(T));
        auto res       = new (ptr) T(std::forward<Args>(args)...);
        res->gid_      = next_gid(); // here, so Def's ctors need not walk the type chain to find this World
        assert(res->num_ops() == num_ops);
        return res;
    }
    ///@}

    Driver* driver_;
    State state_;
    Importer importer_;

    struct SeaHash {
        using is_avalanching = void;

        size_t operator()(const Def* def) const { return def->hash(); }
    };

    struct SeaEq {
        bool operator()(const Def* d1, const Def* d2) const { return d1->equal(d2); }
    };

    /// The slots of `[var -> arg]mut`, one per reduced Def::op, filled on demand by World::reduce.
    class Reduct : public fe::VLA<Reduct> {
    public:
        using VLA_Types = std::tuple<const Def*>;

        // clang-format off
        template<size_t N = std::dynamic_extent> auto ops() const noexcept { return vla<0, N>(); }
        template<size_t N = std::dynamic_extent> auto ops()       noexcept { return vla<0, N>(); }
        // clang-format on
    };

    /// The cache entry for `[var -> arg]`, created with empty slots if it does not exist yet.
    /// Registered *before* any slot is computed, so a reduction that re-enters for the same @p var / @p arg finds it.
    Reduct* reduct(const Var* var, const Def* arg) {
        auto [i, ins] = move_.substs.try_emplace(std::pair{var, arg}, nullptr);
        if (ins) {
            auto n    = var->binder()->num_ops() - var->binder()->reduction_offset();
            i->second = move_.arena.substs.ref<Reduct>(DefVec(n, nullptr)).get();
        }
        return i->second;
    }

    /// The @p i th slot of an *existing* `[var -> arg]` cache entry; `nullptr` if it has not been computed yet.
    /// Unlike reduct() this never allocates and hence works on a frozen World.
    const Def* cached_reduct(const Var* var, const Def* arg, size_t i);

public:
    /// The Lam and argument whose β-reduction created @p mut as the body, if any.
    /// A substitution re-derives such a @p mut as an application, so that it hits the same cached reduct.
    const std::pair<const Lam*, const Def*>* unfold_of(Def* mut) const { return fe::lookup(move_.unfolds, mut); }
    /// β-reduces the outer levels of a curried chain that @p def applies, which World::app defers until the chain is
    /// fully applied; yields the Lam of the next level or @p def itself.
    const Def* force(const Def* def);

private:
    const Def* unfold(Lam* lam, const Var* var, const Def* arg);
    /// β-reduces `callee arg`, if the filter of the curried chain's level that takes @p arg says so.
    /// @returns `nullptr` otherwise.
    const Def* beta(const Def* callee, const Def* arg);
    /// Does @p lam, an outer level of a curried chain, wait for the next argument, so that the innermost filter
    /// decides once the chain is fully applied?
    bool defers(Lam* lam);

    struct LevelEq {
        const LMax* lmax;
        const Def* level;
        Loc loc;
    };

    struct Move {
        Move(Driver* driver)
            : annexes(driver) {}

        struct {
            fe::Arena defs, substs;
        } arena;

        Externals externals;
        Annexes annexes;
        ankerl::unordered_dense::set<const Def*, SeaHash, SeaEq> sea;
        fe::Patricia<Def, DefKey> muts;
        fe::Patricia<const Var, DefKey> vars;
        ankerl::unordered_dense::map<std::pair<const Var*, const Def*>, Reduct*> substs;
        MutMap<std::pair<const Lam*, const Def*>> unfolds;
        fe::Vector<LevelEq> levels;
        Sealer sealer;

        friend void swap(Move& m1, Move& m2) noexcept {
            using std::swap;
            // clang-format off
            swap(m1.arena.defs,   m2.arena.defs);
            swap(m1.arena.substs, m2.arena.substs);
            swap(m1.sea,          m2.sea);
            swap(m1.substs,       m2.substs);
            swap(m1.unfolds,      m2.unfolds);
            swap(m1.vars,         m2.vars);
            swap(m1.muts,         m2.muts);
            swap(m1.externals,    m2.externals);
            swap(m1.annexes,      m2.annexes);
            swap(m1.levels,       m2.levels);
            swap(m1.sealer,       m2.sealer);
            // clang-format on
        }
    } move_;

    struct {
        const Level* type_level;
        const Type* type_0;
        const Type* type_1;
        const Bot* type_bot;
        const Top* type_top;
        const Def* type_bool;
        const Sigma* sigma;
        const Tuple* tuple;
        const Nat* type_nat;
        const Idx* type_idx;
        const Lit* lit_level_0;
        const Lit* lit_level_1;
        const Lit* lit_nat_max;
        const Lit* lit_idx_1_0;
        std::array<const Lit*, 2> lit_bool;
        std::array<const Lit*, Num_Lit_Nats> lit_nats = {}; ///< @see World::lit_nat
        u32 curr_run                                  = 0;
        u32 pe_depth                                  = 0;
    } data_;

    friend void swap(World& w1, World& w2) noexcept {
        using std::swap;
        // clang-format off
        swap(w1.driver_,   w2.driver_  );
        swap(w1.state_,    w2.state_   );
        swap(w1.importer_, w2.importer_);
        swap(w1.data_,     w2.data_    );
        swap(w1.move_,     w2.move_    );
        // clang-format on

        swap(w1.data_.type_level->world_, w2.data_.type_level->world_);
        assert(&w1.type_level()->world() == &w1);
        assert(&w2.type_level()->world() == &w2);
    }
};

} // namespace mim
