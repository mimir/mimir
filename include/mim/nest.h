#pragma once

#include <map>
#include <memory>
#include <ranges>
#include <stack>

#include "mim/def.h"

namespace mim {

namespace detail {
/// Like GIDLt, but the *nesting virtual root* is represented as a `nullptr` Def%, which must sort first.
struct NullSafeDefGIDLt {
    constexpr bool operator()(const Def* a, const Def* b) const noexcept {
        return (a ? a->gid() : 0) < (b ? b->gid() : 0);
    }
};
} // namespace detail

class Lam;
class Units;

/// Builds a nesting tree for all mutables/binders.
/// Nest::Place::Early puts each mutable directly below the innermost binder of its free variables.
/// Nest::Place::Late puts it at the least common ancestor of its users, so a mutable sinks into its only user.
/// The constructor also computes sibling dependencies, SCCs, and loop depths.
/// A Nest is immutable afterwards.
class Nest {
public:
    enum class Place : bool { Early, Late };

    class Node {
    public:
        /// @name Getters
        ///@{
        std::string name() const { return mut() ? mut()->unique_name() : std::string("virtual"); }
        const Nest& nest() const { return nest_; }
        const Node* inest() const { return inest_; } ///< Immediate nester/parent of this Node.
        bool is_root() const { return inest_ == nullptr; }
        /// The *mutable* capsulated in this Node or `nullptr`, if it's a *virtual root* comprising several Node%s.
        Def* mut() const {
            assert(mut_ || is_root());
            return mut_;
        }
        uint32_t level() const { return level_; }
        uint32_t loop_depth() const { return loop_depth_; }
        /// Is this Node inside the loop that @p header heads? Nest::Place::Late only.
        bool in_loop(const Node* header) const;
        /// Stable id for deterministic hashing/ordering: the underlying mut's gid, or `0` for the (unique) virtual
        /// root.
        uint32_t gid() const { return mut_ ? mut_->gid() : 0; }
        ///@}

        /// @name Children
        ///@{
        struct Children {
            ///@name Get children as muts and/or nodes.
            ///@{
            // clang-format off
            auto muts()     const { return mut2node_ | std::views::keys; }
            auto nodes()    const { return mut2node_ | std::views::transform([](auto p) { return const_cast<const Node*>(p.second); }); }
            // clang-format on
            size_t num() const { return mut2node_.size(); } ///< Number of children.
            ///@}

            /// @name Lookup
            ///@{
            const Node* operator[](Def* mut) const { return fe::lookup(mut2node_, mut); }
            bool contains(Def* mut) const { return mut2node_.contains(mut); } ///< is @p mut a child?
            ///@}

            /// @name Iterators
            ///@{
            auto begin() const { return mut2node_.cbegin(); }
            auto end() const { return mut2node_.cend(); }
            ///@}

        private:
            auto mut_nodes() { return mut2node_ | std::views::values; }

            MutMap<Node*> mut2node_;

            friend class Nest;
        };

        const Children& children() const { return children_; }
        ///@}

        struct SiblDeps {
            /// @name Get sibling dependencies
            ///@{
            auto nodes() const {
                return nodes_ | std::views::transform([](Node* n) { return const_cast<const Node*>(n); });
            }
            ///@}

            /// @name Getters
            ///@{
            size_t num() const { return nodes_.size(); }
            bool contains(const Node* n) const { return nodes_.contains(const_cast<Node*>(n)); }
            ///@}

            /// @name Iterators
            ///@{
            auto begin() const { return nodes_.cbegin(); }
            auto end() const { return nodes_.cend(); }
            ///@}

        private:
            GIDSet<Node*> nodes_;

            friend class Nest;
        };

        /// @name Sibling Dependencies
        /// These are the dependencies across children():
        /// A child `n` depends() on `m`, if a subtree of `n` uses `m`.
        ///@{
        template<bool Forward = true>
        const SiblDeps& sibl_deps() const {
            if constexpr (Forward)
                return sibl_deps_;
            else
                return sibl_rev_deps_;
        }
        ///@}

        /// Strongly Connected Component.
        using SCC = GIDSet<const Node*>;
        /// @name SCCs
        /// [SCCs](https://en.wikipedia.org/wiki/Strongly_connected_component) for all children dependencies.
        /// @note The Nest::root() cannot be is_mutually_recursive() by definition.
        /// If you have a set of mutually recursive Def%s as "root", include them all by using a *virtual root*.
        ///@{
        bool is_recursive() const { return recursive_; }
        bool is_mutually_recursive() const { return is_recursive() && !is_root() && scc().size() > 1; }
        bool is_directly_recursive() const { return is_recursive() && (is_root() || scc().size() == 1); }
        /// The SCC among its siblings this Node belongs to; the Nest::root() has none.
        const SCC& scc() const {
            assert(!is_root());
            return *scc_;
        }
        /// The SCCs of the children() in topological order: an SCC comes before the ones it depends on.
        const auto& topo() const { return topo_; }
        ///@}

    private:
        Node(const Nest& nest, Def* mut, Node* inest)
            : nest_(nest)
            , mut_(mut)
            , inest_(inest)
            , level_(inest ? inest->level() + 1 : 0) {
            if (inest) inest->children_.mut2node_.emplace(mut, this);
        }

        void link(Node* other) { this->sibl_deps_.nodes_.emplace(other), other->sibl_rev_deps_.nodes_.emplace(this); }
        void dot(fe::Tab, std::ostream&) const;

        using Stack = std::stack<Node*>;
        uint32_t tarjan(uint32_t, Stack&);

        const Nest& nest_;
        Def* mut_;
        Node* inest_;
        uint32_t level_;
        uint32_t loop_depth_ : 31 = 0;
        bool recursive_      : 1  = false;
        SiblDeps sibl_deps_;
        SiblDeps sibl_rev_deps_;
        Children children_;
        std::deque<std::unique_ptr<SCC>> topo_;
        const SCC* scc_   = nullptr;
        const Node* loop_ = nullptr; ///< Header of the innermost loop; one of an irreducible loop's sibling headers.

        // Tarjan's bookkeeping.
        static constexpr uint32_t Unvisited = uint32_t(-1);
        uint32_t idx_                       = Unvisited;
        uint32_t low_  : 31                 = 0;
        bool on_stack_ : 1                  = false;

        friend class Nest;
    };

    /// @name Constructors
    ///@{
    Nest(Def* root, Place);
    /// *Virtual root* with @p muts as children; @p transitive also adds the closed mutables they reach.
    Nest(World&, fe::View<Def*> muts, bool transitive, Place);
    /// *Virtual root* with the unit @p unit of @p units as its child, in Nest::Place::Late as it is now.
    Nest(const Units& units, Def* unit);
    Nest(World&, Place); ///< *Virtual root* with all World::externals as children.
    Nest(const Nest&)     = delete;
    Nest(Nest&&)          = delete;
    Nest& operator=(Nest) = delete;
    ///@}

    /// @name Getters
    ///@{
    World& world() const { return world_; }
    Place place() const { return place_; }
    const Node* root() const { return root_; }
    Vars vars() const { return vars_; } ///< All Var%s occurring in this Nest.
    bool contains(const Def* def) const { return def->has_free_vars_in(vars()); }
    bool is_recursive() const { return root_->is_recursive(); }
    ///@}

    /// @name Nodes
    ///@{
    // clang-format off
    auto muts()  const { return mut2node_ | std::views::keys; }
    auto nodes() const { return mut2node_ | std::views::transform([](const auto& p) { return (const Node*)p.second.get(); }); }
    // clang-format on

    const Node* operator[](Def* mut) const { return node(mut); }
    /// The innermost Node binding a free Var of @p def, or the root() if there is none.
    /// For a mutable in this Nest, that is its Node::inest.
    const Node* inest(const Def* def) const { return innermost(def); }
    ///@}

    /// @name Iterators
    ///@{
    auto begin() const { return mut2node_.cbegin(); }
    auto end() const { return mut2node_.cend(); }
    ///@}

    static const Node* lca(const Node* n, const Node* m); ///< Least common ancestor of @p n and @p m.

    /// @name dot
    /// GraphViz output.
    ///@{
    void dot(std::ostream& os, DotConfig cfg = {}) const;
    void dot(const char* file = nullptr, DotConfig cfg = {}) const;
    void dot(std::string s, DotConfig cfg = {}) const { dot(s.c_str(), cfg); }
    ///@}

private:
    Node* node(Def* mut) const {
        if (auto i = mut2node_.find(mut); i != mut2node_.end()) return i->second.get();
        return nullptr;
    }

    Node* innermost(const Def*) const;
    Node* innermost(Node*, Vars) const;
    using Users = GIDMap<Node*, fe::Vector<Node*>>;

    void analyze(const Users&);
    Users populate(bool transitive, const Units* units);
    Users sink(fe::View<Node*> entries);
    void post_order(Node*, GIDSet<Node*>& done, fe::Vector<Node*>& post, Users&);
    Node* make_node(Def*, Node* inest = nullptr);
    void calc_sibl_deps(Node*, fe::Vector<Node*>& path);
    void calc_SCCs(Node*);
    void calc_loops(const Users&);

    World& world_;
    Place place_;
    std::map<Def*, std::unique_ptr<Node>, detail::NullSafeDefGIDLt> mut2node_;
    Vars vars_;
    Node* root_;
};

/// The units of a World: each closed function with the closed continuations only it reaches.
/// They are the root children of the Nest::Place::Late Nest of all closed functions.
/// So a closed continuation that several units jump to is a unit of its own.
/// The partition stays valid as long as each unit only changes within itself.
class Units {
public:
    explicit Units(World&);

    /// The Nest::Place::Late Nest of the whole World as it was at construction.
    const Nest& nest() const { return *nest_; }
    /// The entries of all units, each before the units that call or jump to it.
    fe::View<Lam*> order() const { return order_; }
    bool contains(Def* mut) const { return entries_.contains(mut); }

private:
    std::unique_ptr<Nest> nest_;
    fe::Vector<Lam*> order_;
    MutSet entries_;
};

} // namespace mim
