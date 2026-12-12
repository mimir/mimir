#include "mim/seal.h"

#include <algorithm>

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

} // namespace

void Sealer::open(Def* mut) {
    if (mut->isa<Hole>()) return;

    auto group = u32(groups_.size());
    groups_.emplace_back(Group{group, 1, {mut}});
    open_.emplace(mut, Member{group, false});
    update(mut);
}

void Sealer::update(Def* mut) {
    auto i = open_.find(mut);
    if (i == open_.end()) return;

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

    if (groups_[group].num_incomplete != 0) return;
    if (defer_)
        pending_.emplace_back(group);
    else
        close(group);
}

void Sealer::keep_copy(Def* orig, Def* copy) {
    if (orig->is_external() || orig->world().sealer().is_kept(orig)) copy->world().sealer().keep(copy);
}

void Sealer::seal_extern(Def* mut) {
    if (auto i = open_.find(mut); i != open_.end()) {
        i->second.is_extern = true;
        update(mut);
    }
}

u32 Sealer::unite_with(u32 group, const Def* dep) {
    for_each_ref(dep, [&](Def* other) {
        if (auto i = open_.find(other); i != open_.end()) group = unite(group, i->second.group);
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
            if (auto i = open_.find(other); i != open_.end() && find(i->second.group) == group) res.emplace_back(other);
        });
    };
    if (auto type = mut->type()) add(type);
    for (auto op : mut->ops())
        if (op) add(op);
    return res;
}

// Tarjan's algorithm without recursion, since a group may hold a long chain of nested mutables.
void Sealer::close(u32 group) {
    group = find(group);
    if (groups_[group].num_incomplete != 0 || groups_[group].members.empty()) return;
    // dedup may create Defs, so the Tarjan state must not see their groups close.
    auto _ = defer();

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

    auto members = std::move(groups_[group].members);
    groups_[group].members.clear();

    auto nodes  = MutMap<Node>();
    auto stack  = fe::Vector<Def*>();
    auto frames = fe::Vector<Frame>();
    auto index  = u32(0);

    for (auto root : members) {
        if (nodes.contains(root)) continue;

        nodes.emplace(root, Node{index, index, true});
        ++index;
        stack.emplace_back(root);
        frames.emplace_back(Frame{root, succs(root, group)});

        while (!frames.empty()) {
            auto mut = frames.back().mut;

            if (frames.back().next != frames.back().succs.size()) {
                auto succ = frames.back().succs[frames.back().next++];
                if (auto i = nodes.find(succ); i == nodes.end()) {
                    nodes.emplace(succ, Node{index, index, true});
                    ++index;
                    stack.emplace_back(succ);
                    frames.emplace_back(Frame{succ, succs(succ, group)});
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
                seal(scc);
            }
        }
    }
}

void Sealer::seal(fe::Vector<Def*>& scc) {
    for (auto mut : scc) {
        assert((mut->is_complete() || open_[mut].is_extern) && "only a complete mutable may be sealed");
        open_.erase(mut);
    }
    dedup(scc);
    // Only now, since Sealer::is_stale settles a Def that reaches sealed mutables only.
    for (auto mut : scc)
        mut->sealed_ = true;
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
        if (Def::canonical(mut) != mut) return true;
        settled &= mut->is_sealed();
    }
    for (auto var : def->local_vars()) {
        if (Def::canonical(var) != var) return true;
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
        def = Def::canonical(def);
        if (def->isa_mut() || !Sealer::is_stale(def)) return def;
        auto repr = Rewriter::rewrite(def);
        if (repr != def)
            def->unite(repr);
        else // what stays stale is out of reach, e.g., the type of an Axm
            def->settled_ = Sealer::is_final(def);
        return repr;
    }

    // The App is normalized already, and renormalizing a large regex, e.g., takes forever.
    const Def* rewrite_imm_App(const App* app) final {
        return world().raw_app(rewrite(app->type()), rewrite(app->callee()), rewrite(app->arg()));
    }
};

const Def* Sealer::canon(const Def* def) { return Canonicalizer(def->world()).rewrite(def); }

bool Sealer::involves(const Def* def) const {
    return def->local_muts().has_intersection(scc_muts_) || def->local_vars().has_intersection(scc_vars_);
}

bool Sealer::is_member(const Def* mut) const {
    return scc_.size() == 1 ? scc_.front() == mut : scc_set_.contains(const_cast<Def*>(mut));
}

// Isomorphic SCCs hash alike: a member hashes without its own identity, and the SCC hash is the sum of its members'.
size_t Sealer::hash(const Def* def) {
    if (def->is_ground()) return def->hash();
    if (auto mut = def->isa_mut()) return is_member(mut) ? 1 : fe::hash_combine(2, mut->find()->gid());
    if (auto var = def->isa<Var>()) return is_member(var->binder()) ? 3 : Def::canonical(var)->hash();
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

void Sealer::dedup(const fe::Vector<Def*>& scc) {
    for (auto mut : scc)
        if (mut->is_external() || mut->is_annex() || !mut->is_set() || keep_.contains(mut)) return;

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
    hashes_.clear();

    auto h = fe::hash_combine(0, scc.size());
    for (auto mut : scc)
        h += hashes_.emplace_back(hash_body(mut));

    auto [i, _] = canon_heads_.emplace(h, None);
    for (auto c = i->second; c != None; c = canons_[c].next) {
        if (canons_[c].hash != hashes_.front() || !iso_scc(scc.front(), canons_[c])) continue;
        // A twin may have become an external or annex after it was sealed, and those keep their identity.
        if (std::ranges::any_of(iso_map_, [](auto p) { return p.second->is_external() || p.second->is_annex(); }))
            continue;
        ++epoch_;
        for (auto [n, o] : iso_map_) {
            n->unite(o);
            if (auto var = n->has_var()) var->unite(o->var());
        }
        return;
    }

    auto id = scc.size() == 1 ? None : num_sccs_++;
    for (size_t j = 0, e = scc.size(); j != e; ++j) {
        canons_.emplace_back(Canon{hashes_[j], scc[j], id, i->second});
        i->second = u32(canons_.size() - 1);
        if (id != None) scc_ids_[scc[j]] = id;
    }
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
    auto i = scc_ids_.find(o);
    return i != scc_ids_.end() && i->second == old_.scc;
}

bool Sealer::iso_body(Def* n, Def* o) {
    if (n->node() != o->node() || n->flags() != o->flags() || n->num_ops() != o->num_ops()) return false;
    if (auto t = n->type(); t && !iso(t, o->type())) return false;
    for (size_t i = 0, e = n->num_ops(); i != e; ++i)
        if (!iso(n->op(i), o->op(i))) return false;
    return true;
}

bool Sealer::iso(const Def* n, const Def* o) {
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
        if (!is_member(var->binder())) return Def::canonical(n) == Def::canonical(o);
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
