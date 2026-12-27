#include "mim/plug/mach/escape.h"

#include <fe/worklist.h>

#include <mim/world.h>

#include "mim/plug/mach/cont.h"

namespace mim::plug::mach {

namespace {

/// Calls @p f on each open Def that @p def reaches without entering a mutable, as long as it yields `true`.
void for_each_imm(const Def* def, auto f) {
    auto todo = fe::DFSWorklist<DefSet>{def};
    while (!todo.empty())
        if (auto d = todo.pop(); !d->is_closed() && f(d) && !d->isa_mut()) todo.push(d->ops());
}

} // namespace

/*
 * Helpers
 */

Lam* Escape::isa_cont(const Def* def) {
    auto app = Axm::isa<cont>(def);
    auto k   = app ? app->arg()->isa_mut<Lam>() : nullptr;
    return k && !k->is_closed() ? k : nullptr;
}

const Def* Escape::isa_ret(Lam* k) {
    auto term = k->is_set() ? k->body()->isa<App>() : nullptr;
    auto n    = k->num_vars();
    if (!term || !Var::isa_tproj(term->callee()).first || term->num_args() != n - 1) return nullptr;
    for (size_t i = 0; i != n - 1; ++i)
        if (term->arg(n - 1, i) != k->var(n, i == 0 ? 0 : i + 1)) return nullptr;
    return term->callee();
}

Lam* Escape::maker(Lam* k) const {
    auto n = node(k)->inest();
    while (!n->mut()->isa<Lam>())
        n = n->inest();
    return n->mut()->as<Lam>();
}

Lam* Escape::maker(const App* app) {
    for (const Def* m = app->arg();;) {
        if (auto var = Var::isa_tproj(m).first) return var->binder()->as_mut<Lam>();
        auto ex = m->isa<Extract>();
        m       = core::op_mem((ex ? ex->tuple() : m)->as<App>());
    }
}

bool Escape::is_below(const Nest::Node* node, Lam* lam) {
    for (; node; node = node->inest())
        if (node->mut() == lam) return true;
    return false;
}

Lam* Escape::owner(Lam* lam) const {
    auto n = node(lam);
    while (!n->is_root() && !(n->mut()->isa<Lam>() && free_.contains(n->mut()->as<Lam>())))
        n = n->inest();
    return n->mut()->as<Lam>();
}

Lam* Escape::function(Lam* lam) const {
    for (auto n = node(lam); n; n = n->inest())
        if (auto l = n->mut()->isa<Lam>()) {
            if (returns(l)) return l;
            if (free_.contains(l)) return nullptr;
        }
    return nullptr;
}

Vars Escape::scope(Lam* lam) const {
    if (auto vars = fe::lookup(scopes_, lam)) return *vars;
    auto res  = Vars();
    auto todo = fe::Vector<const Nest::Node*>{node(lam)};
    while (!todo.empty()) {
        auto n = todo.back();
        todo.pop_back();
        if (auto var = n->mut()->has_var()) res = lam->world().vars().insert(res, var);
        for (auto child : n->children())
            todo.emplace_back(child);
    }
    return scopes_[lam] = res;
}

/*
 * Analysis
 */

Escape::Escape(World& world)
    : uses_(world) {
    for (auto def : uses_.defs())
        if (auto k = isa_cont(def)) conts_.emplace(k);
    if (conts_.empty()) return;

    world.for_each<Lam>(true, [this](Lam* root) {
        const auto& nest = *nests_.emplace_back(std::make_unique<const Nest>(root, Nest::Place::Late));
        for (auto mut : nest.muts())
            if (auto lam = mut->isa<Lam>()) nodes_.emplace(lam, nest[lam]), lams_.emplace_back(lam);
    });
    std::erase_if(lams_, [](Lam* lam) { return !lam->is_set() || !lam->body()->isa<App>(); });
    for (auto lam : lams_)
        refs(lam);

    do {
        todo_ = false;
        for (auto lam : lams_)
            if (Lam::isa_returning(lam) && !leaves_.contains(lam) && !only_returns(lam, lam)) add(leaves_, lam);
    } while (todo_);

    do {
        todo_ = false;
        for (auto lam : lams_)
            visit(lam);
        for (auto k : conts_)
            if (!heap_.contains(k) && needs_heap(k)) free_.emplace(k, DefVec()), add(heap_, k);
        for (auto lam : lams_)
            share(lam);
        for (auto& [lam, free] : free_) {
            auto size = free.size();
            free      = collect(lam);
            todo_ |= free.size() != size;
            if (!heap_.contains(lam)) continue;
            for (auto def : free) {
                if (marked_[Escapes].contains(lam)) mark(def, Escapes);
                mark(def, Loops);
                if (auto ex = def->isa<Extract>(); ex && Axm::isa<slot>(ex->tuple())) add(slots_, ex->tuple());
            }
        }
    } while (todo_);
}

void Escape::refs(Lam* lam) {
    auto& res = refs_[lam];
    for_each_imm(lam->body(), [&](const Def* def) {
        if (auto k = isa_cont(def)) return res.conts.emplace(k), false;
        if (auto l = def->isa_mut<Lam>()) res.lams.emplace(l);
        if (auto st = Axm::isa<store>(def)) res.stored.emplace_back(st->arg(3, 2));
        return true;
    });
}

void Escape::mark(const Def* def, Why why) {
    for_each_imm(def, [&](const Def* d) {
        if (auto lam = d->isa_mut<Lam>()) return add(marked_[why], lam), false;
        if (auto k = isa_cont(d)) {
            auto ret = isa_ret(k);
            if (ret)
                mark(ret, why);
            else
                add(marked_[why], k);
            return false;
        }
        if (auto [var, _] = Var::isa_tproj(d); var) {
            if (!Pi::isa_cn(d->type()))
                add(marked_[why], d);
            else if (auto fun = var->binder()->as_mut<Lam>(); why == Escapes && can_reify(fun))
                add(reified_, fun);
            return false;
        }
        // What a load yields escaped when it was stored.
        auto ex = d->isa<Extract>();
        return !core::has_mem_ty((ex ? ex->tuple() : d)->type());
    });
}

void Escape::visit(Lam* lam) {
    for (auto def : fe::assert_lookup(refs_, lam).stored)
        mark(def, Escapes);

    auto term = lam->body()->as<App>();
    auto n    = term->num_args();
    auto self = isa_throw(term);
    auto pass = [&](const Def* callee) {
        auto to = callee->isa_mut<Lam>();
        if (to && !to->is_set()) to = nullptr;
        for (size_t i = 0; i != n; ++i) {
            auto arg = term->arg(n, i);
            // Whom we throw to gets the address that we have thrown to, which it knows anyway.
            if (core::isa_mem(arg) || (self && i == 1)) continue;
            if (Pi::isa_cn(arg->type())) {
                if (!to || !reified_.contains(to)) continue;
                if (auto k = arg->isa_mut<Lam>(); k && !k->is_closed()) add(conts_, k);
                mark(arg, Escapes);
                continue;
            }
            auto x = to ? to->var(n, i) : nullptr;
            if (!to || marked_[Escapes].contains(x)) mark(arg, Escapes);
            // A function that returns runs in a frame of its own.
            if (to && !returns(to) && (marked_[Loops].contains(x) || is_header(to))) mark(arg, Loops);
        }
    };

    if (auto dispatch = Dispatch(term))
        for (size_t i = 0, e = dispatch.num_targets(); i != e; ++i)
            pass(dispatch.target(i));
    else
        pass(term->callee());
}

bool Escape::only_returns(Lam* lam, Lam* fun) const {
    auto res  = false;
    auto todo = fe::BFSWorklist<LamSet>{lam};
    // Yields whether control stays in fun or returns.
    auto follow = [&](const Def* to) {
        if (to == fun->ret_var()) return res = true;
        auto l = to->isa_mut<Lam>();
        return l && l->is_set() && !l->is_closed() && (todo.push(l), true);
    };
    while (!todo.empty()) {
        auto l    = todo.pop();
        auto term = l->body()->isa<App>();
        if (!term) return false;
        // Whoever gets a `cont` may throw to it.
        todo.push(fe::assert_lookup(refs_, l).conts);

        if (auto dispatch = Dispatch(term)) {
            for (size_t i = 0, n = dispatch.num_targets(); i != n; ++i)
                if (!follow(dispatch.target(i))) return false;
        } else if (auto callee = term->callee(); Pi::isa_returning(callee->type())) {
            if (auto to = callee->isa_mut<Lam>(); to && leaves_.contains(to)) return false;
            if (auto n = term->num_args(); !follow(term->arg(n, n - 1))) return false;
        } else if (!follow(callee)) {
            return false;
        }
    }
    return res;
}

bool Escape::needs_heap(Lam* k) const {
    if (isa_ret(k)) return false;
    auto lam = maker(k);
    auto fun = function(lam);
    if (!fun) return true;

    auto loops = false;
    for (auto n = node(lam); n->mut() != fun; n = n->inest())
        loops |= node(lam)->in_loop(n);
    auto escapes = marked_[Escapes].contains(k);
    if (loops) return escapes || marked_[Loops].contains(k);
    return escapes && (can_reify(fun) || !only_returns(k, fun));
}

void Escape::share(Lam* lam) {
    if (heap_.empty()) return;
    for (auto l : fe::assert_lookup(refs_, lam).lams)
        if (l->is_set() && !l->is_closed() && !free_.contains(l) && owner(l) != owner(lam))
            free_.emplace(l, DefVec()), todo_ = true;
}

DefVec Escape::collect(Lam* lam) const {
    auto bound = scope(lam);
    auto res   = DefVec();
    // The record of an open continuation among the uses of @p def that is made below lam.
    auto sinks = [&](const Def* def) {
        auto res = false;
        for_each_imm(def, [&](const Def* d) {
            auto k = isa_cont(d);
            res |= k && k != lam && is_below(node(maker(k)), lam);
            return !k;
        });
        return res;
    };

    auto todo = fe::BFSWorklist<DefSet>{lam->body()};
    while (!todo.empty()) {
        auto def = todo.pop();
        if (def->is_closed()) continue;
        if (auto l = def->isa_mut<Lam>()) {
            if (auto free = fe::lookup(free_, l))
                todo.push(*free);
            else
                todo.push(l->body());
        } else if (auto k = isa_cont(def)) {
            if (k == lam) continue; // the address that lam gets anyway
            if (auto ret = isa_ret(k))
                todo.push(ret);
            else if (is_below(node(maker(k)), lam))
                todo.push(k);
            else
                res.emplace_back(def);
        } else if (def->has_free_vars_in(bound) || sinks(def)) {
            todo.push(def->ops());
        } else if (Pi::isa_cn(def->type()) || is_reg(def)) {
            res.emplace_back(def);
        } else {
            todo.push(def->ops());
        }
    }
    return res;
}

} // namespace mim::plug::mach
