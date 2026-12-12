#pragma once

#include <span>

#include <ankerl/unordered_dense.h>
#include <fe/vector.h>

#include "mim/def.h"

namespace mim {

/// Tracks the *open* mutables of a World - created, but not yet Def::is_sealed - in groups that reference each other.
/// Once every member of a group Def::is_complete, the group seals its strongly connected components (SCCs).
/// Hole%s are never sealed.
/// A Var counts as a reference to its binder, so every SCC is closed under the binders of its free Var%s.
/// A sealed SCC isomorphic to an earlier one forwards its members to their twins via Def::find.
class Sealer {
public:
    /// Postpones sealing while alive; the frontend still swaps a Lam's mutable type for its immutabilized twin.
    class Defer {
    public:
        explicit Defer(Sealer& sealer)
            : sealer_(sealer) {
            ++sealer_.defer_;
        }
        ~Defer() { sealer_.undefer(); }
        Defer(const Defer&)            = delete;
        Defer& operator=(const Defer&) = delete;

    private:
        Sealer& sealer_;
    };

    [[nodiscard]] Defer defer() { return Defer(*this); }

    void open(Def* mut);   ///< Registers a freshly created @p mut.
    void update(Def* mut); ///< Re-examines @p mut after one of its deps changed.
    /// Declares @p mut final although it is not set, as an `extern` declaration has no body.
    /// Afterwards, `mut->is_sealed() && !mut->is_set()` identifies it.
    void seal_extern(Def* mut);
    /// Keeps @p mut out of the hash-consing, as it is about to become an external, whose identity counts.
    void keep(Def* mut) { keep_.emplace(mut); }
    bool is_kept(Def* mut) const { return keep_.contains(mut); }
    /// Keeps @p copy if @p orig is an external or kept, as a copy of it may become its next version.
    static void keep_copy(Def* orig, Def* copy);

    /// Was @p def forwarded, or does it reach a forwarded mutable or Var?
    static bool is_stale(const Def* def) {
        return (def->repr_ && def->node_ != Node::Hole)
            || (!def->settled_ && def->fresh_ != epoch_ && reaches_stale(def));
    }
    /// Records that @p def is not stale, since it was just built from ops that are not.
    static void freshen(const Def* def) { def->fresh_ = epoch_; }
    /// @p def over the representatives of the mutables and Var%s it reaches.
    static const Def* canon(const Def* def);

    friend void swap(Sealer& s1, Sealer& s2) noexcept {
        using std::swap;
        swap(s1.groups_, s2.groups_);
        swap(s1.open_, s2.open_);
        swap(s1.pending_, s2.pending_);
        swap(s1.defer_, s2.defer_);
        swap(s1.canon_heads_, s2.canon_heads_);
        swap(s1.canons_, s2.canons_);
        swap(s1.scc_ids_, s2.scc_ids_);
        swap(s1.num_sccs_, s2.num_sccs_);
        swap(s1.keep_, s2.keep_);
    }

private:
    class Canonicalizer;

    /// Has every mutable that @p def reaches been sealed, so that none forwards anymore?
    static bool is_final(const Def* def);
    static bool reaches_stale(const Def* def);

    struct Group {
        u32 parent;
        u32 num_incomplete;
        fe::Vector<Def*> members;
    };

    struct Member {
        u32 group;
        bool complete;
        bool is_extern = false;
    };

    u32 find(u32 group);
    u32 unite(u32 g1, u32 g2);
    u32 unite_with(u32 group, const Def* dep); ///< Unites @p group with all open mutables @p dep references.
    void undefer();
    void close(u32 group);
    void seal(fe::Vector<Def*>& scc);
    fe::Vector<Def*> succs(Def* mut, u32 group);

    static constexpr u32 None = u32(-1);

    struct Canon {
        size_t hash; ///< Hash of the member alone.
        Def* mut;
        u32 scc;  ///< None for a singleton SCC, else the key into scc_ids_.
        u32 next; ///< Next Canon with the same SCC hash, or None.
    };

    void dedup(const fe::Vector<Def*>& scc);
    bool involves(const Def* def) const; ///< Does @p def reference a member of the current SCC or its Var?
    bool is_member(const Def* mut) const;
    size_t hash(const Def* def);
    size_t hash_body(Def* mut);
    bool iso_scc(Def* n, const Canon& old);
    bool iso(const Def* n, const Def* o);
    bool iso_body(Def* n, Def* o);
    bool is_old(Def* o) const;

    fe::Vector<Group> groups_;
    MutMap<Member> open_;
    fe::Vector<u32> pending_; ///< Complete groups whose sealing is deferred.
    u32 defer_ = 0;
    ankerl::unordered_dense::map<size_t, u32> canon_heads_; ///< SCC hash to the first of its canons_.
    fe::Vector<Canon> canons_;
    MutMap<u32> scc_ids_; ///< SCC of each member of a non-singleton SCC in canons_.
    MutSet keep_;
    u32 num_sccs_            = 0;
    static inline u32 epoch_ = 0; ///< Counts the forwards of all World%s; only a forward makes a Def stale.

    // Scratch space of dedup; most SCCs are singletons and need no set of members.
    std::span<Def* const> scc_;
    MutSet scc_set_;
    Muts scc_muts_;
    Vars scc_vars_;
    DefMap<size_t> hash_memo_;
    fe::Vector<size_t> hashes_;
    Canon old_;
    MutMap<Def*> iso_map_;
    MutSet iso_image_;
    fe::Vector<std::pair<Def*, Def*>> iso_todo_;
    DefMap<const Def*> iso_memo_;
};

} // namespace mim
