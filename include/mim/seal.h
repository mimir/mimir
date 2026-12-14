#pragma once

#include <span>

#include <ankerl/unordered_dense.h>
#include <fe/vector.h>

#include "mim/def.h"

namespace mim {

/// Tracks the *unsealed* mutables of a World - created, but not yet Def::is_sealed - in groups that reference each
/// other. Once every member of a group Def::is_complete, the group seals its strongly connected components (SCCs).
/// Hole%s are never sealed.
/// A Var counts as a reference to its binder, so every SCC is closed under the binders of its free Var%s.
/// A sealed SCC isomorphic to an earlier one forwards its members to their twins via Def::find.
/// Once complete, a type former is hash-consed with the SCCs it reaches, treating Var%s of unsealed Lam%s as atoms.
class Sealer {
public:
    /// Keeps @p mut out of the hash-consing, as its identity counts.
    void keep(Def* mut) { keep_.emplace(mut); }
    /// Keeps @p copy if @p orig is an external or kept, as a copy of it may become its next version.
    static void keep_copy(Def* orig, Def* copy);
    /// Declares @p mut final although it is not set, as an `extern` declaration has no body.
    /// Afterwards, `mut->is_sealed() && !mut->is_set()` identifies it.
    void seal_extern(Def* mut);

    /// Does @p def reach neither a Hole nor a mutable that may still be forwarded?
    /// Then its representative is unique: two such Def%s are α-equivalent iff they are the same, unless a check pairs
    /// the binder of a free Var with another one.
    bool is_settled(const Def* def) const;
    /// Does @p mut reach itself through its ops, i.e., is it recursive?
    /// `std::nullopt` if it reaches a mutable that is not set yet and hence may still close a cycle.
    std::optional<bool> is_recursive(Def* mut) const;

    /// How much of its identity a mutable keeps under sealing.
    enum class Identity {
        None,  ///< Merges with an isomorphic twin or becomes immutable.
        Named, ///< An annex or external: absorbs unnamed twins, but neither merges with a named one nor becomes
               ///< immutable.
        Kept,  ///< Unset or passed to Sealer::keep: stays apart.
    };
    Identity identity(const Def* mut) const;

    friend void swap(Sealer& s1, Sealer& s2) noexcept {
        using std::swap;
        swap(s1.groups_, s2.groups_);
        swap(s1.unsealed_, s2.unsealed_);
        swap(s1.pending_, s2.pending_);
        swap(s1.defer_, s2.defer_);
        swap(s1.canon_heads_, s2.canon_heads_);
        swap(s1.canons_, s2.canons_);
        swap(s1.scc_members_, s2.scc_members_);
        swap(s1.num_sccs_, s2.num_sccs_);
        swap(s1.keep_, s2.keep_);
        swap(s1.eager_, s2.eager_);
        swap(s1.blocked_, s2.blocked_);
    }

private:
    /// Postpones sealing while alive.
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

    void track(Def* mut);  ///< Registers a freshly created @p mut.
    void update(Def* mut); ///< Re-examines @p mut after one of its deps changed.

    /// Was @p def forwarded, or does it reach a forwarded mutable or Var?
    static bool is_stale(const Def* def) {
        return def->repr_ || (!def->settled_ && def->fresh_ != epoch_ && reaches_stale(def));
    }
    /// Records that @p def is not stale, since it was just built from ops that are not.
    static void freshen(const Def* def) { def->fresh_ = epoch_; }
    static u32 epoch() { return epoch_; }
    /// Makes @p repr the representative of @p def, which makes every Def that reaches @p def stale.
    static void forward(const Def* def, const Def* repr) {
        ++epoch_;
        def->unite(repr);
    }
    /// Def::canon without refreshing the type of an unset Hole in place.
    static const Def* canon(const Def* def) {
        def = def->find();
        if (def->isa_mut() || !is_stale(def)) return def;
        return rebuild(def);
    }
    static const Def* rebuild(const Def* def);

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
    u32 unite_with(u32 group, const Def* dep); ///< Unites @p group with all unsealed mutables @p dep references.
    void undefer();
    void close(u32 group);
    void seal(fe::Vector<Def*>& scc);
    static void canon_ops(Def* mut);
    fe::Vector<Def*> succs(Def* mut, u32 group);

    static constexpr u32 None = u32(-1);

    struct Canon {
        size_t hash; ///< Hash of the member alone.
        Def* mut;
        u32 scc;  ///< None for a singleton SCC, else its id in scc_members_.
        u32 next; ///< Next Canon with the same SCC hash, or None.
    };

    bool immutabilize(Def* mut);   ///< Forwards @p mut to its Def::immutabilize%d twin.
    bool is_eager(Def* mut) const; ///< Is @p mut an unsealed, complete type former that may be hash-consed early?
    Def* eager_succs(Def* mut, fe::Vector<Def*>& res); ///< @returns an unsealed mutable that blocks @p mut, if any.
    void eager(Def* mut);
    bool dedup(const fe::Vector<Def*>& scc); ///< Forwards @p scc to an isomorphic twin, or makes it one.
    void enter(std::span<Def* const> scc);   ///< Makes @p scc the current SCC of dedup.
    void add_canon(size_t scc_hash, size_t hash, Def* mut, u32 scc);
    fe::Vector<Def*> hash_cons(const fe::Vector<Def*>& scc); ///< @returns the members of @p scc it forwarded.
    bool involves(const Def* def) const; ///< Does @p def reference a member of the current SCC or its Var?
    bool is_member(const Def* mut) const;
    size_t hash(const Def* def);
    size_t hash_body(Def* mut);
    bool iso_scc(Def* n, const Canon& old);
    bool iso(const Def* n, const Def* o);
    bool iso_body(Def* n, Def* o);
    bool is_old(Def* o) const;

    fe::Vector<Group> groups_;
    MutMap<Member> unsealed_;
    fe::Vector<u32> pending_; ///< Complete groups whose sealing is deferred.
    u32 defer_ = 0;
    ankerl::unordered_dense::map<size_t, u32> canon_heads_; ///< SCC and member hash to the first of its canons_.
    fe::Vector<Canon> canons_;
    /// Pairs of a mutable and the id of a non-singleton SCC in canons_ that it belongs to.
    /// A mutable may belong to several: one hash-consed when it completed, and the one it was sealed with.
    ankerl::unordered_dense::set<u64> scc_members_;
    static u64 scc_member(Def* mut, u32 scc) { return u64(mut->gid()) << 32 | scc; }
    MutSet keep_;
    MutSet eager_;                     ///< Open mutables that dedup made canons before they were sealed.
    MutMap<fe::Vector<Def*>> blocked_; ///< Mutables whose eager hash-consing waits for the key to complete.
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

    friend class Check;
    friend class Def;
    friend class Hole;
    friend class World;
    template<class, class>
    friend class CanonMap;
};

/// Keeps the value of the representative when a forwarded key meets it in a CanonMap.
struct KeepFirst {
    template<class V>
    void operator()(V&, V&&) const {}
};

/// A map whose keys may be forwarded via Def::find after their insertion, as sealing a mutable may do.
/// Keys and queries go through Def::find; @p Merge folds the value of a forwarded key into its representative's.
template<class V, class Merge = KeepFirst>
class CanonMap {
public:
    explicit CanonMap(Merge merge = {})
        : merge_(std::move(merge)) {}

    V* find(const Def* key) {
        rekey();
        auto i = map_.find(key->find());
        return i != map_.end() ? &i->second : nullptr;
    }
    V& operator[](const Def* key) {
        rekey();
        return map_[key->find()];
    }

private:
    void rekey() {
        if (epoch_ == Sealer::epoch()) return;
        auto stale = DefVec();
        for (const auto& [key, _] : map_)
            if (key->find() != key) stale.emplace_back(key);
        for (auto key : stale) {
            auto val = std::move(map_[key]);
            map_.erase(key);
            auto [i, ins] = map_.try_emplace(key->find(), std::move(val));
            if (!ins) merge_(i->second, std::move(val));
        }
        epoch_ = Sealer::epoch();
    }

    DefMap<V> map_;
    Merge merge_;
    u32 epoch_ = Sealer::epoch(); ///< No key has been forwarded since the last rekey.
};

} // namespace mim
