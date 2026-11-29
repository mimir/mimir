#include "mim/nest.h"

#include <algorithm>
#include <queue>

#include "mim/world.h"

namespace mim {

Nest::Nest(Def* r, Place place)
    : world_(r->world())
    , place_(place)
    , root_(make_node(r)) {
    analyze(populate(false, nullptr));
}

Nest::Nest(World& world, fe::View<Def*> muts, bool transitive, Place place)
    : world_(world)
    , place_(place)
    , root_(make_node(nullptr)) {
    for (auto mut : muts)
        make_node(mut, root_);
    analyze(populate(transitive, nullptr));
}

Nest::Nest(const Units& units, Def* unit)
    : world_(unit->world())
    , place_(Place::Late)
    , root_(make_node(nullptr)) {
    make_node(unit, root_);
    analyze(populate(true, &units));
}

Nest::Nest(World& world, Place place)
    : Nest(world, world.externals().mutate(), true, place) {}

Nest::Users Nest::populate(bool transitive, const Units* units) {
    std::queue<Node*> queue;
    auto entries = fe::Vector<Node*>();

    if (root()->mut())
        entries.emplace_back(root_);
    else
        for (auto child : root_->children_.mut_nodes())
            entries.emplace_back(child);

    for (auto entry : entries)
        queue.push(entry);

    while (!queue.empty()) {
        auto curr_node = fe::pop(queue);
        for (auto op : curr_node->mut()->deps()) {
            for (auto local_mut : op->local_muts()) {
                if (node(local_mut)) continue;
                if (!contains(local_mut)) {
                    if (transitive && local_mut->is_closed() && !(units && units->contains(local_mut)))
                        queue.push(make_node(local_mut, root_));
                    continue;
                }

                queue.push(make_node(local_mut, innermost(local_mut)));
            }
        }
    }

    return place_ == Place::Late ? sink(entries) : Users();
}

/// Moves every Node below the least common ancestor of its users, which are visited in reverse post-order.
/// A user that comes later closes a cycle; it can only lift a Node, so this iterates until nothing moves.
Nest::Users Nest::sink(fe::View<Node*> entries) {
    auto users = Users();
    auto done  = GIDSet<Node*>();
    auto post  = fe::Vector<Node*>();
    for (auto entry : entries) {
        if (entry != root_) users[entry].emplace_back(root_);
        post_order(entry, done, post, users);
    }
    if (!root_->mut()) post.emplace_back(root_);

    auto num = GIDMap<Node*, size_t>();
    for (size_t i = 0, e = post.size(); i != e; ++i)
        num[post[i]] = i;

#ifndef NDEBUG
    auto early = GIDMap<Node*, Node*>();
#endif
    for (auto node : post) {
#ifndef NDEBUG
        early[node] = node->inest_;
#endif
        if (node != root_) node->inest_ = nullptr;
    }

    auto lca = [&](Node* n, Node* m) {
        while (n != m) {
            while (num[n] < num[m])
                n = n->inest_;
            while (num[m] < num[n])
                m = m->inest_;
        }
        return n;
    };

    for (bool todo = true; todo;) {
        todo = false;
        for (auto node : post | std::views::reverse) {
            if (node == root_) continue;
            Node* inest = nullptr;
            for (auto user : users[node])
                if (user == root_ || user->inest_) inest = inest ? lca(inest, user) : user;
            if (node->inest_ != inest) node->inest_ = inest, todo = true;
        }
    }

    for (auto node : post)
        node->children_.mut2node_.clear();
    for (auto node : post | std::views::reverse) {
        if (node == root_) continue;
        node->level_ = node->inest_->level_ + 1;
        node->inest_->children_.mut2node_.emplace(node->mut(), node);
        assert(lca(node->inest_, early[node]) == early[node] && "a Node never sinks out of its binders");
    }

    return users;
}

void Nest::post_order(Node* node, GIDSet<Node*>& done, fe::Vector<Node*>& post, Users& users) {
    if (!done.emplace(node).second) return;
    for (auto op : node->mut()->deps())
        for (auto local_mut : op->local_muts())
            if (auto succ = this->node(local_mut); succ && succ != root_) {
                users[succ].emplace_back(node);
                post_order(succ, done, post, users);
            }
    post.emplace_back(node);
}

Nest::Node* Nest::innermost(Node* res, Vars vars) const {
    for (auto fv : vars)
        if (auto n = node(fv->binder()); n && n->level() > res->level()) res = n;
    return res;
}

Nest::Node* Nest::innermost(const Def* def) const {
    if (auto mut = def->isa_mut()) return innermost(root_, mut->free_vars());
    auto res = innermost(root_, def->local_vars());
    for (auto mut : def->local_muts())
        res = innermost(res, mut->free_vars());
    return res;
}

Nest::Node* Nest::make_node(Def* mut, Node* inest) {
    auto node = std::unique_ptr<Node>(new Node(*this, mut, inest)); // can't use make_unique - c'tor is private
    auto res  = node.get();
    mut2node_.emplace(mut, std::move(node));
    if (mut) {
        if (auto var = mut->has_var()) vars_ = world().vars().insert(vars_, var);
    }
    return res;
}

void Nest::analyze(const Users& users) {
    auto path = fe::Vector<Node*>();
    calc_sibl_deps(root_, path);
    calc_SCCs(root_);
    if (place_ == Place::Late) calc_loops(users);
}

/// @p path holds the Node%s from the root() down to @p curr.
void Nest::calc_sibl_deps(Node* curr, fe::Vector<Node*>& path) {
    path.emplace_back(curr);
    if (curr->mut()) {
        for (auto op : curr->mut()->deps()) {
            for (auto local_mut : op->local_muts()) {
                if (auto local_node = node(local_mut)) {
                    if (local_node->is_root()) local_node->recursive_ = true;
                    if (local_node == curr) {
                        local_node->link(local_node);
                    } else if (auto inest = local_node->inest_) {
                        // Only the child of inest that leads to curr depends on local_node.
                        if (auto l = inest->level() + 1; l < path.size() && path[l - 1] == inest) {
                            assert(inest->children().contains(path[l]->mut()));
                            path[l]->link(local_node);
                        }
                    }
                }
            }
        }
    }

    for (auto child : curr->children_.mut_nodes())
        calc_sibl_deps(child, path);
    path.pop_back();
}

void Nest::calc_SCCs(Node* curr) {
    Node::Stack stack;
    for (uint32_t i = 0; auto child : curr->children_.mut_nodes())
        if (child->idx_ == Node::Unvisited) i = child->tarjan(i, stack);

    for (auto child : curr->children_.mut_nodes()) {
        if (place_ == Place::Early) child->loop_depth_ = curr->loop_depth() + child->is_recursive();
        calc_SCCs(child);
    }
}

uint32_t Nest::Node::tarjan(uint32_t i, Stack& stack) {
    this->idx_ = this->low_ = i++;
    this->on_stack_         = true;
    stack.emplace(this);

    for (auto dep : this->sibl_deps_.nodes_) {
        if (dep->idx_ == Unvisited) i = dep->tarjan(i, stack);
        if (dep->on_stack_) this->low_ = std::min(this->low_, dep->low_);
    }

    if (this->idx_ == this->low_) {
        inest_->topo_.emplace_front(std::make_unique<SCC>());
        SCC* scc = inest_->topo_.front().get();
        Node* node;
        int num = 0;
        do {
            node             = fe::pop(stack);
            node->on_stack_  = false;
            node->recursive_ = true;
            node->low_       = this->idx_;
            ++num;

            scc->emplace(node);
            node->scc_ = scc;
        } while (node != this);

        if (num == 1 && !this->sibl_deps_.contains(this)) this->recursive_ = false;
    }

    return i;
}

/// A loop comprises its headers and all Node%s below them that reach a header.
/// The headers are a recursive Node or a whole SCC of siblings, which an irreducible loop enters at several places.
void Nest::calc_loops(const Users& users) {
    auto done = ankerl::unordered_dense::set<const Node::SCC*>();
    for (auto& [_, header] : mut2node_) {
        if (header.get() == root_ || !header->is_recursive() || !done.emplace(&header->scc()).second) continue;

        auto& heads = header->scc();
        auto level  = header->level();
        auto inside = [&](Node* n) {
            if (n->level() < level) return false;
            while (n->level() > level)
                n = n->inest_;
            return heads.contains(n);
        };

        auto loop = GIDSet<Node*>();
        auto todo = fe::Vector<Node*>();
        for (auto head : heads)
            if (loop.emplace(const_cast<Node*>(head)).second) todo.emplace_back(const_cast<Node*>(head));
        while (!todo.empty()) {
            auto n = todo.back();
            todo.pop_back();
            if (auto i = users.find(n); i != users.end())
                for (auto user : i->second)
                    if (user != root_ && inside(user) && loop.emplace(user).second) todo.emplace_back(user);
        }

        for (auto n : loop) {
            ++n->loop_depth_;
            if (!n->loop_ || n->loop_->level() < level) n->loop_ = header.get();
        }
    }
}

bool Nest::Node::in_loop(const Node* header) const {
    for (auto h = loop_; h; h = h->inest_->loop_)
        if (h == header || h->scc().contains(header)) return true;
    return false;
}

const Nest::Node* Nest::lca(const Node* n, const Node* m) {
    while (n->level() > m->level())
        n = n->inest();
    while (m->level() > n->level())
        m = m->inest();
    while (n != m)
        n = n->inest(), m = m->inest();
    return n;
}

Units::Units(World& world) {
    auto funs = fe::Vector<Def*>();
    world.for_each<Lam>(true, [&](Lam* lam) {
        if (Lam::isa_mut_returning(lam)) funs.emplace_back(lam);
    });
    nest_ = std::make_unique<Nest>(world, funs, true, Nest::Place::Late);
    for (const auto& scc : nest_->root()->topo() | std::views::reverse) {
        auto lams = fe::Vector<Lam*>();
        for (auto node : *scc)
            if (auto lam = Lam::isa_mut_cn(node->mut()); lam && lam->is_set()) lams.emplace_back(lam);
        std::ranges::sort(lams, {}, &Def::gid);
        order_.insert(order_.end(), lams.begin(), lams.end());
    }
    entries_ = MutSet(order_.begin(), order_.end());
}

} // namespace mim
