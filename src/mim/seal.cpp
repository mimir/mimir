#include "mim/seal.h"

#include <algorithm>
#include <ranges>

#include "mim/check.h"
#include "mim/rewrite.h"
#include "mim/world.h"

namespace mim {
namespace {

/// Mutables that @p dep references, including the binder of each of its free Var%s.
template<class F>
void for_each_ref(const Def* dep, F f) {
    for (auto mut : dep->local_muts())
        f(mut);
    for (auto var : dep->local_vars())
        f(var->binder());
}

/// Like for_each_ref, but through the representatives of forwarded mutables and Var%s.
template<class M, class V>
void for_each_canonical_ref(const Def* dep, M& on_mut, V& on_var) {
    for (auto mut : dep->local_muts()) {
        auto repr = mut->find();
        if (auto repr_mut = repr->isa_mut())
            on_mut(repr_mut);
        else
            for_each_canonical_ref(repr, on_mut, on_var);
    }
    for (auto var : dep->local_vars())
        on_var(var->find()->as<Var>());
}

} // namespace

void Sealer::track(Def* mut) {
    if (mut->isa<Hole>()) return;

    auto group = u32(groups_.size());
    groups_.emplace_back(Group{group, 1, {mut}});
    unsealed_.emplace(mut, Member{group, false});
    update(mut);
}

void Sealer::update(Def* mut) {
    auto i = unsealed_.find(mut);
    if (i == unsealed_.end()) return;

    auto group = find(i->second.group);
    if (auto type = mut->type()) group = unite_with(group, type);
    for (auto op : mut->ops())
        if (op) group = unite_with(group, op);

    if (auto complete = i->second.is_extern || mut->is_complete(); complete != i->second.complete) {
        i->second.complete = complete;
        if (complete)
            --groups_[group].num_incomplete;
        else
            ++groups_[group].num_incomplete;
    }

    if (i->second.complete) {
        eager(mut);
        if (auto j = blocked_.find(mut); j != blocked_.end()) {
            auto waiters = std::move(j->second);
            blocked_.erase(j);
            for (auto waiter : waiters)
                eager(waiter);
        }
    }

    if (groups_[group].num_incomplete != 0) return;
    if (defer_)
        pending_.emplace_back(group);
    else
        close(group);
}

void Sealer::keep_copy(Def* orig, Def* copy) {
    if (orig->is_external() || orig->world().sealer().keep_.contains(orig)) copy->world().sealer().keep(copy);
}

void Sealer::seal_extern(Def* mut) {
    if (auto i = unsealed_.find(mut); i != unsealed_.end()) {
        i->second.is_extern = true;
        update(mut);
    }
}

u32 Sealer::unite_with(u32 group, const Def* dep) {
    for_each_ref(dep, [&](Def* other) {
        if (auto i = unsealed_.find(other); i != unsealed_.end()) group = unite(group, i->second.group);
    });
    return group;
}

u32 Sealer::find(u32 group) {
    auto root = group;
    while (groups_[root].parent != root)
        root = groups_[root].parent;

    while (groups_[group].parent != root) {
        auto next             = groups_[group].parent;
        groups_[group].parent = root;
        group                 = next;
    }

    return root;
}

u32 Sealer::unite(u32 g1, u32 g2) {
    g1 = find(g1);
    g2 = find(g2);
    if (g1 == g2) return g1;
    if (groups_[g1].members.size() < groups_[g2].members.size()) std::swap(g1, g2);

    auto& big    = groups_[g1];
    auto& small  = groups_[g2];
    small.parent = g1;
    big.num_incomplete += small.num_incomplete;
    big.members.insert(big.members.end(), small.members.begin(), small.members.end());
    small.members.clear();
    small.members.shrink_to_fit();
    return g1;
}

void Sealer::undefer() {
    if (--defer_ != 0) return;

    while (!pending_.empty()) {
        auto group = pending_.back();
        pending_.pop_back();
        close(group);
    }
}

fe::Vector<Def*> Sealer::succs(Def* mut, u32 group) {
    auto res = fe::Vector<Def*>();
    auto add = [&](const Def* dep) {
        for_each_ref(dep, [&](Def* other) {
            if (auto i = unsealed_.find(other); i != unsealed_.end() && find(i->second.group) == group)
                res.emplace_back(other);
        });
    };
    if (auto type = mut->type()) add(type);
    for (auto op : mut->ops())
        if (op) add(op);
    return res;
}

namespace {

// Tarjan's algorithm without recursion, since a group may hold a long chain of nested mutables.
template<class Succs, class OnSCC>
void for_each_scc(Defs roots, Succs succs, OnSCC on_scc) {
    struct Node {
        u32 index;
        u32 low;
        bool on_stack;
    };

    struct Frame {
        Def* mut;
        fe::Vector<Def*> succs;
        size_t next = 0;
    };

    auto nodes  = MutMap<Node>();
    auto stack  = fe::Vector<Def*>();
    auto frames = fe::Vector<Frame>();
    auto index  = u32(0);

    for (auto def : roots) {
        auto root = def->as_mut();
        if (nodes.contains(root)) continue;

        nodes.emplace(root, Node{index, index, true});
        ++index;
        stack.emplace_back(root);
        frames.emplace_back(Frame{root, succs(root)});

        while (!frames.empty()) {
            auto mut = frames.back().mut;

            if (frames.back().next != frames.back().succs.size()) {
                auto succ = frames.back().succs[frames.back().next++];
                if (auto i = nodes.find(succ); i == nodes.end()) {
                    nodes.emplace(succ, Node{index, index, true});
                    ++index;
                    stack.emplace_back(succ);
                    frames.emplace_back(Frame{succ, succs(succ)});
                } else if (i->second.on_stack) {
                    auto& node = nodes[mut];
                    node.low   = std::min(node.low, i->second.index);
                }
                continue;
            }

            frames.pop_back();
            auto low = nodes[mut].low;
            if (!frames.empty()) {
                auto& parent = nodes[frames.back().mut];
                parent.low   = std::min(parent.low, low);
            }

            if (low == nodes[mut].index) {
                auto scc = fe::Vector<Def*>();
                for (Def* member = nullptr; member != mut;) {
                    member = stack.back();
                    stack.pop_back();
                    nodes[member].on_stack = false;
                    scc.emplace_back(member);
                }
                on_scc(scc);
            }
        }
    }
}

} // namespace

void Sealer::close(u32 group) {
    group = find(group);
    if (groups_[group].num_incomplete != 0 || groups_[group].members.empty()) return;
    // dedup may create Defs, so the Tarjan state must not see their groups close.
    auto _ = defer();

    auto members = std::move(groups_[group].members);
    groups_[group].members.clear();
    std::erase_if(members, [this](Def* mut) { return !unsealed_.contains(mut); });
    for_each_scc(
        Defs(members.data(), members.size()), [&](Def* mut) { return succs(mut, group); },
        [&](fe::Vector<Def*>& scc) { seal(scc); });
}

bool Sealer::is_eager(Def* mut) const {
    if (identity(mut) != Identity::None) return false;
    auto i = unsealed_.find(mut);
    return i != unsealed_.end() && i->second.complete;
}

std::optional<bool> Sealer::is_recursive(Def* mut) const {
    auto hash_consed = [this](Def* m) { return m->is_sealed() || eager_.contains(m); };
    if (hash_consed(mut)) return bool(mut->cyclic_);

    // Neither a sealed nor a hash-consed mutable reaches back into the unsealed ones.
    auto done  = MutSet{mut};
    auto todo  = fe::Vector<Def*>{mut};
    auto known = true;
    while (!todo.empty()) {
        auto cur = todo.back();
        todo.pop_back();
        for (auto dep : cur->deps())
            for (auto m : dep->local_muts()) {
                if (m == mut) return true;
                if (Hole::isa_unset(m) || hash_consed(m) || !done.emplace(m).second) continue;
                if (!m->is_set()) known = false;
                todo.emplace_back(m);
            }
    }
    if (known) return false;
    return {};
}

// A Var of an incomplete binder or of a Lam is an atom: neither ever refers back, unlike an op of an incomplete one.
Def* Sealer::eager_succs(Def* mut, fe::Vector<Def*>& res) {
    Def* blocker = nullptr;
    auto on_mut  = [&](Def* other) {
        if (!unsealed_.contains(other)) return;
        if (!is_eager(other)) blocker = other;
        res.emplace_back(other);
    };
    auto on_var = [&](const Var* var) {
        if (auto binder = var->binder(); !binder->isa<Lam>() && is_eager(binder)) res.emplace_back(binder);
    };
    for (auto dep : mut->deps())
        for_each_canonical_ref(dep, on_mut, on_var);
    return blocker;
}

// Hash-conses the SCCs among the complete type formers that mut reaches, without waiting for the rest of its group.
void Sealer::eager(Def* mut) {
    if (!is_eager(mut)) return;
    auto reached = MutSet{mut};
    auto todo    = fe::Vector<Def*>{mut};
    auto succs   = MutMap<fe::Vector<Def*>>();
    while (!todo.empty()) {
        auto cur = todo.back();
        todo.pop_back();
        auto& res = succs[cur];
        // Retry once the blocker completes, since nothing else revisits mut.
        if (auto blocker = eager_succs(cur, res)) {
            blocked_[blocker].emplace_back(mut);
            return;
        }
        for (auto succ : res)
            if (reached.emplace(succ).second) todo.emplace_back(succ);
    }

    auto _    = defer();
    auto root = fe::Vector<Def*>{mut};
    for_each_scc(
        Defs(root.data(), root.size()), [&](Def* cur) { return succs[cur]; },
        [&](fe::Vector<Def*>& scc) {
            if (std::ranges::any_of(scc, [this](Def* m) { return !unsealed_.contains(m); })) return;
            // A canon that found no twin stays unsealed for a binder whose Var it uses, but needs no second look.
            if (std::ranges::all_of(scc, [this](Def* m) { return eager_.contains(m); })) return;
            for (auto m : hash_cons(scc)) {
                unsealed_.erase(m);
                m->sealed_ = true;
            }
        });
}

// A member on no cycle of ops is only part of the SCC since Var%s refer back to it: it may still become immutable.
fe::Vector<Def*> Sealer::hash_cons(const fe::Vector<Def*>& scc) {
    auto members = MutSet(scc.begin(), scc.end());
    auto succs   = [&](Def* mut, bool vars) {
        auto res    = fe::Vector<Def*>();
        auto on_mut = [&](Def* other) {
            if (members.contains(other)) res.emplace_back(other);
        };
        auto on_var = [&](const Var* var) {
            if (vars && members.contains(var->binder())) res.emplace_back(var->binder());
        };
        for (auto dep : mut->deps())
            for_each_canonical_ref(dep, on_mut, on_var);
        return res;
    };

    auto res = fe::Vector<Def*>();
    for_each_scc(
        Defs(scc.data(), scc.size()), [&](Def* mut) { return succs(mut, false); },
        [&](fe::Vector<Def*>& ops_scc) {
            auto mut = ops_scc.front();
            if (ops_scc.size() == 1 && !std::ranges::contains(succs(mut, false), mut)) {
                if (immutabilize(mut)) {
                    members.erase(mut);
                    res.emplace_back(mut);
                }
            } else {
                for (auto m : ops_scc)
                    m->cyclic_ = true;
            }
        });

    if (res.empty()) {
        if (dedup(scc)) res = scc;
        return res;
    }

    auto rest = fe::Vector<Def*>(members.begin(), members.end());
    for_each_scc(
        Defs(rest.data(), rest.size()), [&](Def* mut) { return succs(mut, true); },
        [&](fe::Vector<Def*>& sub) {
            for (auto mut : hash_cons(sub))
                res.emplace_back(mut);
        });
    return res;
}

void Sealer::seal(fe::Vector<Def*>& scc) {
    for (auto mut : scc) {
        assert((mut->is_complete() || unsealed_[mut].is_extern) && "only a complete mutable may be sealed");
        unsealed_.erase(mut);
    }
    hash_cons(scc);
    for (auto mut : scc)
        if (!mut->repr_) canon_ops(mut);
    // Only now, since Sealer::is_stale settles a Def that reaches sealed mutables only.
    for (auto mut : scc)
        mut->sealed_ = true;
}

// A survivor may still reach a twin that its group forwarded, and its ops are final once sealed.
void Sealer::canon_ops(Def* mut) {
    auto changed = false;
    auto update  = [&changed](const Def*& def) {
        if (def && is_stale(def)) def = canon(def), changed = true;
    };
    update(mut->type_);
    for (size_t i = 0, e = mut->num_ops(); i != e; ++i)
        update(mut->ops_ptr()[i]);
    if (changed) mut->invalidate();
}

/*
 * dedup
 */

namespace {

// Keeps a small container's capacity, but drops a large one, since clearing costs its capacity.
template<class C>
void reset(C& c) {
    if (c.size() > 1024)
        c = {};
    else
        c.clear();
}

} // namespace

bool Sealer::is_settled(const Def* def) const {
    if (auto mut = def->isa_mut()) return mut->is_sealed() || eager_.contains(mut);
    if (def->has_hole()) return false;
    return std::ranges::all_of(def->local_muts(), [this](Def* mut) { return is_settled(mut); })
        && std::ranges::all_of(def->local_vars(), [this](const Var* var) { return is_settled(var->binder()); });
}

bool Sealer::is_final(const Def* def) {
    return std::ranges::all_of(def->local_muts(), [](Def* mut) { return mut->is_sealed(); })
        && std::ranges::all_of(def->local_vars(), [](const Var* var) { return var->binder()->is_sealed(); });
}

bool Sealer::reaches_stale(const Def* def) {
    // Only its own forward makes one of these stale; an Axm's flags identify it.
    if (def->isa_mut() || def->isa<Var>() || def->isa<Axm>()) {
        def->settled_ = true;
        return false;
    }
    auto settled = true;
    for (auto mut : def->local_muts()) {
        if (mut->find() != mut) return true;
        settled &= mut->is_sealed();
    }
    for (auto var : def->local_vars()) {
        if (var->find() != var) return true;
        settled &= var->binder()->is_sealed();
    }
    def->settled_ = settled; // only a sealed SCC forwards, so it never forwards later
    def->fresh_   = epoch_;
    return false;
}

/// Rebuilds an immutable over the representatives of its forwarded mutables and Var%s.
class Sealer::Canonicalizer : public Rewriter {
public:
    using Rewriter::Rewriter;

    // Uniting each rebuilt Def with its twin memoizes across the nested Canonicalizers that World::unify starts.
    const Def* rewrite(const Def* def) final {
        def = def->find();
        if (def->isa_mut() || !Sealer::is_stale(def)) return def;
        auto repr = Rewriter::rewrite(def);
        if (repr != def)
            def->unite(repr);
        else // what stays stale is out of reach, e.g., the type of an Axm
            def->settled_ = Sealer::is_final(def);
        return repr;
    }

    // A forwarded mutable never enables a normalizer, and renormalizing a large regex, e.g., takes forever.
    const Def* rewrite_imm_App(const App* app) final {
        if (app->has_solved_hole()) return Rewriter::rewrite_imm_App(app);
        return world().raw_app(rewrite(app->type()), rewrite(app->callee()), rewrite(app->arg()));
    }
};

const Def* Sealer::canon(const Def* def) {
    def = def->find();
    if (def->isa_mut() || !is_stale(def)) return def;
    return Canonicalizer(def->world()).rewrite(def);
}

bool Sealer::involves(const Def* def) const {
    return def->local_muts().has_intersection(scc_muts_) || def->local_vars().has_intersection(scc_vars_);
}

bool Sealer::is_member(const Def* mut) const {
    return scc_.size() == 1 ? scc_.front() == mut : scc_set_.contains(const_cast<Def*>(mut));
}

// Isomorphic SCCs hash alike: a member hashes without its own identity, and the SCC hash is the sum of its members'.
size_t Sealer::hash(const Def* def) {
    def = def->find();
    if (def->is_ground()) return def->hash();
    if (auto mut = def->isa_mut()) return is_member(mut) ? 1 : fe::hash_combine(2, mut->find()->gid());
    if (auto var = def->isa<Var>()) return is_member(var->binder()) ? 3 : var->find()->hash();
    if (auto i = hash_memo_.find(def); i != hash_memo_.end()) return i->second;
    if (!involves(def)) return hash_memo_[def] = canon(def)->hash();

    auto h = fe::hash_combine(fe::hash_combine(size_t(def->node()), def->flags()), def->num_ops());
    if (auto type = def->type()) h = fe::hash_combine(h, hash(type));
    for (auto op : def->ops())
        h = fe::hash_combine(h, hash(op));
    return hash_memo_[def] = h;
}

size_t Sealer::hash_body(Def* mut) {
    auto h = fe::hash_combine(fe::hash_combine(size_t(mut->node()), mut->flags()), mut->num_ops());
    if (auto type = mut->type()) h = fe::hash_combine(h, hash(type));
    for (auto op : mut->ops())
        h = fe::hash_combine(h, hash(op));
    return h;
}

Sealer::Identity Sealer::identity(const Def* mut) const {
    if (!mut->is_set() || keep_.contains(const_cast<Def*>(mut))) return Identity::Kept;
    if (mut->is_annex() || mut->is_external()) return Identity::Named;
    return Identity::None;
}

bool Sealer::immutabilize(Def* mut) {
    // A mutable 1-Sigma is a genuine 1-tuple, whereas an immutable one collapses to its field.
    if (identity(mut) != Identity::None || (mut->isa<Sigma>() && mut->num_ops() == 1)) return false;
    if (auto imm = mut->immutabilize()) {
        ++epoch_;
        mut->unite(imm);
        return true;
    }
    return false;
}

bool Sealer::dedup(const fe::Vector<Def*>& scc) {
    auto is = [this](Identity id) { return [this, id](Def* mut) { return identity(mut) == id; }; };
    if (std::ranges::any_of(scc, is(Identity::Kept))) return false;
    auto named = std::ranges::any_of(scc, is(Identity::Named));
    // Already a canon since it completed; its SCC would only find itself.
    if (scc.size() == 1 && eager_.contains(scc.front())) return false;

    enter(scc);
    hashes_.clear();

    auto h = fe::hash_combine(0, scc.size());
    for (auto mut : scc)
        h += hashes_.emplace_back(hash_body(mut));

    // A chain per SCC hash and member hash, since only a member that hashes like scc.front() can be its twin.
    auto [i, _] = canon_heads_.emplace(fe::hash_combine(h, hashes_.front()), None);
    for (auto c = i->second; c != None; c = canons_[c].next) {
        if (is_member(canons_[c].mut)) continue;
        if (canons_[c].hash != hashes_.front() || !iso_scc(scc.front(), canons_[c])) continue;
        // A twin may have become an external or annex after it was sealed; only `extern let` aliases two names.
        auto olds      = iso_map_ | std::views::values;
        auto old_named = std::ranges::any_of(olds, is(Identity::Named));
        if (std::ranges::any_of(olds, is(Identity::Kept)) || (named && old_named)) continue;
        ++epoch_;
        if (named && !old_named) {
            for (auto [n, o] : iso_map_) {
                o->unite(n);
                if (auto var = o->has_var()) var->unite(n->var());
            }
            break;
        }
        for (auto [n, o] : iso_map_) {
            n->unite(o);
            if (auto var = n->has_var()) var->unite(o->var());
        }
        return true;
    }

    for (auto mut : scc)
        if (unsealed_.contains(mut)) eager_.emplace(mut);

    if (scc.size() == 1) {
        add_canon(h, hashes_.front(), scc.front(), None);
        return false;
    }

    auto id = num_sccs_++;
    for (size_t j = 0, e = scc.size(); j != e; ++j) {
        add_canon(h, hashes_[j], scc[j], id);
        scc_members_.emplace(scc_member(scc[j], id));
    }
    // A lone mutable that reaches the other members from outside is a twin of one member alone.
    for (auto& mut : scc) {
        enter({&mut, 1});
        auto hash = hash_body(mut);
        add_canon(fe::hash_combine(0, 1) + hash, hash, mut, None);
    }
    return false;
}

void Sealer::enter(std::span<Def* const> scc) {
    scc_ = scc;
    reset(scc_set_);
    scc_muts_   = {};
    scc_vars_   = {};
    auto& world = scc.front()->world();
    for (auto mut : scc) {
        if (scc.size() != 1) scc_set_.emplace(mut);
        scc_muts_ = world.muts().insert(scc_muts_, mut);
        if (auto var = mut->has_var()) scc_vars_ = world.vars().insert(scc_vars_, var);
    }
    reset(hash_memo_);
}

void Sealer::add_canon(size_t scc_hash, size_t hash, Def* mut, u32 scc) {
    auto& next = canon_heads_.emplace(fe::hash_combine(scc_hash, hash), None).first->second;
    canons_.emplace_back(Canon{hash, mut, scc, next});
    next = u32(canons_.size() - 1);
}

bool Sealer::iso_scc(Def* n, const Canon& old) {
    old_ = old;
    reset(iso_map_);
    reset(iso_image_);
    reset(iso_memo_);
    iso_todo_.clear();

    if (!iso(n, old.mut)) return false;
    while (!iso_todo_.empty()) {
        auto [n, o] = iso_todo_.back();
        iso_todo_.pop_back();
        if (!iso_body(n, o)) return false;
    }
    return true;
}

bool Sealer::is_old(Def* o) const {
    if (old_.scc == None) return o == old_.mut;
    return scc_members_.contains(scc_member(o, old_.scc));
}

bool Sealer::iso_body(Def* n, Def* o) {
    if (n->node() != o->node() || n->flags() != o->flags() || n->num_ops() != o->num_ops()) return false;
    if (auto t = n->type(); t && !iso(t, o->type())) return false;
    for (size_t i = 0, e = n->num_ops(); i != e; ++i)
        if (!iso(n->op(i), o->op(i))) return false;
    return true;
}

bool Sealer::iso(const Def* n, const Def* o) {
    n = n->find();
    o = o->find();
    if (n == o) return true;
    if (n->is_ground() || o->is_ground()) return false;

    if (auto mut = n->isa_mut()) {
        if (!is_member(mut)) return o->isa_mut() && mut->find() == o->find();
        auto other = o->isa_mut();
        if (!other) return false;
        if (auto i = iso_map_.find(mut); i != iso_map_.end()) return i->second == other;
        if (!is_old(other) || !iso_image_.emplace(other).second) return false;
        iso_map_[mut] = other;
        iso_todo_.emplace_back(mut, other);
        return true;
    }

    if (auto var = n->isa<Var>()) {
        auto other = o->isa<Var>();
        if (!is_member(var->binder())) return n->find() == o->find();
        return other && iso(var->binder(), other->binder());
    }

    if (o->isa_mut() || o->isa<Var>()) return false;
    if (auto i = iso_memo_.find(n); i != iso_memo_.end()) return i->second == o;
    if (!involves(n)) return canon(n) == canon(o);
    if (n->node() != o->node() || n->flags() != o->flags() || n->num_ops() != o->num_ops()) return false;
    if (auto t = n->type(); t && !iso(t, o->type())) return false;
    for (size_t i = 0, e = n->num_ops(); i != e; ++i)
        if (!iso(n->op(i), o->op(i))) return false;
    iso_memo_[n] = o;
    return true;
}

} // namespace mim
