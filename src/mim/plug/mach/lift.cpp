#include "mim/plug/mach/lift.h"

#include <fe/worklist.h>

#include "mim/plug/mach/cont.h"

namespace mim::plug::mach {

/*
 * Analysis
 */

LamSet Lift::conts(const Def* def) const {
    auto res  = LamSet();
    auto todo = fe::BFSWorklist<DefSet>{def};
    while (!todo.empty()) {
        auto d = todo.pop();
        if (auto ks = fe::lookup(flows_, d)) res.insert(ks->begin(), ks->end());
        if (auto app = Axm::isa<cont>(d)) {
            if (auto k = app->arg()->isa_mut<Lam>(); k && !k->is_closed()) res.emplace(k);
        } else if (!d->isa_mut() && !core::has_mem_ty(d->type())) {
            todo.push(d->ops());
        }
    }
    return res;
}

void Lift::find(Lam* root) {
    auto nest = Nest(root, Nest::Place::Early);
    auto lams = fe::Vector<Lam*>();
    for (auto mut : nest.muts())
        if (auto lam = mut->isa<Lam>(); lam && lam->is_set()) lams.emplace_back(lam);

    for (bool todo = true; std::exchange(todo, false);)
        for (auto lam : lams)
            if (auto app = lam->body()->isa<App>())
                if (auto to = Lam::isa_mut_basicblock(app->callee()); to && to->is_set())
                    for (size_t i = 0, n = to->num_vars(); i != n; ++i)
                        if (auto ks = conts(app->arg(n, i)); !ks.empty()) {
                            auto& flow = flows_[to->var(n, i)];
                            auto size  = flow.size();
                            flow.insert(ks.begin(), ks.end());
                            todo |= flow.size() != size;
                        }

    auto within = [&](Lam* k, Lam* lam) {
        for (auto n = nest[k]; n; n = n->inest())
            if (n->mut() == lam) return true;
        return false;
    };
    auto carries = [&](Lam* lam) {
        for (auto x : lam->vars())
            if (auto ks = fe::lookup(flows_, x))
                if (std::ranges::any_of(*ks, [&](Lam* k) { return within(k, lam); })) return true;
        return false;
    };

    auto late = std::shared_ptr<const Nest>();
    for (auto lam : lams)
        if (!lam->is_closed() && uses_.is_known(lam) && (Pi::isa_returning(lam->type()) || carries(lam))) {
            if (!late) late = std::make_shared<const Nest>(root, Nest::Place::Late);
            free_.emplace(lam, DefVec());
            late_.emplace(lam, late);
        }
}

bool Lift::owns(Lam* lam, Lam* k) const {
    const auto& late = *fe::assert_lookup(late_, lam);
    auto node        = late[k];
    while (node && node->mut() != lam)
        node = node->inest();
    return node && !mentions(k, [&](const Def* def) {
               auto l = def->isa_mut<Lam>();
               return l && free_.contains(l);
           });
}

DefVec Lift::collect(Lam* lam) const {
    auto& vars = lam->world().vars();
    auto bound = Nest(lam, Nest::Place::Early).vars();
    auto res   = DefVec();
    auto todo  = fe::BFSWorklist<DefSet>{lam->body()};
    while (!todo.empty()) {
        auto def = todo.pop();
        if (def->is_closed()) continue;
        auto is_free = !def->has_free_vars_in(bound);

        if (auto l = def->isa_mut<Lam>()) {
            if (auto free = fe::lookup(free_, l)) {
                todo.push(*free);
                continue;
            }
            // A function that is a value and not closed is an error, which `mach.schedule` reports.
            if (is_free && !Pi::isa_returning(l->type())) {
                if (!owns(lam, l)) {
                    res.emplace_back(l);
                    continue;
                }
                bound = vars.merge(bound, Nest(l, Nest::Place::Early).vars());
            }
            todo.push(l->body());
        } else if (is_free && (is_value(def) || Pi::isa_cn(def->type()))) {
            res.emplace_back(def);
        } else if (is_free && def->isa<Var>()) {
            lam->blame("{} backend: `{}` uses `{}`, which no register passes to it", target_.name(), lam, def).bail();
        } else {
            todo.push(def->ops());
        }
    }
    return res;
}

/*
 * Rewrite
 */

void Lift::start() {
    uses_ = UseMap(old_world());
    old_world().for_each<Lam>(true, [this](Lam* lam) { find(lam); });
    if (free_.empty()) return;

    for (bool todo = true; std::exchange(todo, false);)
        for (auto& [lam, free] : free_) {
            auto size = free.size();
            free      = collect(lam);
            todo |= free.size() != size;
        }
    RWPhase::start();
}

/// A block that takes its arguments to the jump that @p f builds.
static const Def* block(const Pi* type, auto f) {
    auto lam = type->world().mut_lam(type);
    return lam->set(false, f(lam->vars(lam->num_vars())));
}

const Def* Lift::rewrite(const Def* def) {
    // Each occurrence takes a block of its own, as a branch target or return continuation has a single predecessor.
    if (auto addr = fe::lookup(exits_, def))
        return block(rewrite(def->type())->as<Pi>(), [&](DefVec args) { return throw_to(addr, std::move(args)); });
    if (auto lam = def->isa_mut<Lam>(); lam && free_.contains(lam))
        return block(rewrite(def->type())->as<Pi>(), [&](DefVec args) { return call(lam, std::move(args)); });
    return RWPhase::rewrite(def);
}

const Def* Lift::rewrite_imm_App(const App* app) {
    auto callee = app->callee();
    auto args   = [&] { return rewrite(app->args(app->num_args())); };
    if (auto addr = fe::lookup(exits_, callee)) return throw_to(addr, args());
    if (auto lam = callee->isa_mut<Lam>(); lam && free_.contains(lam)) return call(lam, args());
    if (auto dispatch = Dispatch(app)) {
        auto& w      = new_world();
        auto targets = DefVec(dispatch.num_targets(), [&](size_t i) { return rewrite(dispatch.target(i)); });
        return w.app(w.extract(w.tuple(targets), rewrite(dispatch.index())), rewrite(app->arg()));
    }
    return RWPhase::rewrite_imm_App(app);
}

const Def* Lift::rewrite_mut_Lam(Lam* old_lam) {
    if (!old_lam->is_closed() || !old_lam->is_set()) return RWPhase::rewrite_mut_Lam(old_lam);
    // What a closed Lam uses must not depend on the function that refers to it.
    auto new_lam = new_world().mut_lam(rewrite(old_lam->type())->as<Pi>());
    deferred_.emplace_back(old_lam, new_lam);
    return map(old_lam, new_lam);
}

Lam* Lift::lifted(Lam* lam) {
    if (auto res = fe::lookup(lifted_, lam)) return res;
    auto& w   = new_world();
    auto doms = rewrite(lam->type()->doms(lam->num_vars()));
    auto more = DefVec(Defs(fe::assert_lookup(free_, lam)),
                       [&](const Def* def) { return Pi::isa_cn(def->type()) ? w.type_i64() : rewrite(def->type()); });
    doms.insert(doms.begin() + pos(lam), more.begin(), more.end());
    auto res = w.mut_con(doms)->set(lam->dbg_key());
    deferred_.emplace_back(lam, res);
    return lifted_[lam] = res;
}

const Def* Lift::call(Lam* lam, DefVec args) {
    auto more = DefVec(Defs(fe::assert_lookup(free_, lam)),
                       [&](const Def* def) { return Pi::isa_cn(def->type()) ? address(def) : rewrite(def); });
    args.insert(args.begin() + pos(lam), more.begin(), more.end());
    return new_world().app(lifted(lam), args);
}

const Def* Lift::address(const Def* k) {
    if (auto addr = fe::lookup(exits_, k)) return addr;
    if (auto addr = fe::lookup(addrs_, k)) return addr;
    return addrs_[k] = cont_to(rewrite(k));
}

void Lift::finalize() {
    while (!deferred_.empty()) {
        auto [old_lam, new_lam] = deferred_.back();
        deferred_.pop_back();
        exits_.clear(), addrs_.clear();

        auto _ = scoped(old_lam->free_vars());
        if (auto var = old_lam->has_var()) bind(var, new_lam->var()->isa<Var>());
        auto free = fe::lookup(free_, old_lam);
        if (!free) {
            RWPhase::rewrite_stub(old_lam, new_lam);
            continue;
        }

        auto n  = old_lam->num_vars();
        auto m  = new_lam->num_vars();
        auto at = pos(old_lam);
        auto k  = free->size();
        map(old_lam->var(),
            new_world().tuple(DefVec(n, [&](size_t i) { return new_lam->var(m, i < at ? i : i + k); })));
        for (size_t i = 0; i != k; ++i) {
            auto def = (*free)[i];
            auto var = new_lam->var(m, at + i)->set(def->sym());
            if (Pi::isa_cn(def->type()))
                exits_[def] = var;
            else
                map(def, var);
        }
        auto __ = enter(old_lam);
        new_lam->set(false, rewrite(old_lam->body()));
    }
}

} // namespace mim::plug::mach
