#include "mim/plug/mach/lift.h"

#include <fe/worklist.h>

#include "mim/plug/mach/cont.h"

namespace mim::plug::mach {

/*
 * Lift
 */

void Lift::find(Lam* root) {
    auto late = std::shared_ptr<const Nest>();
    for (auto mut : Nest(root, Nest::Place::Early).muts())
        if (auto lam = Lam::isa_mut_returning(mut); lam && lam->is_set() && !lam->is_closed() && uses_.is_known(lam)) {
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
        } else if (is_free && (is_reg(def) || Pi::isa_cn(def->type()))) {
            res.emplace_back(def);
        } else if (is_free && def->isa<Var>()) {
            lam->blame("{} backend: `{}` uses `{}`, which no register passes to it", target_.name(), lam, def).bail();
        } else {
            todo.push(def->ops());
        }
    }
    return res;
}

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

/*
 * Lifter
 */

/// A block that takes its arguments to the jump that @p f builds.
static const Def* block(const Pi* type, auto f) {
    auto lam = type->world().mut_lam(type);
    return lam->set(false, f(lam->vars(lam->num_vars())));
}

const Def* Lifter::rewrite(const Def* def) {
    // Each occurrence takes a block of its own, as a branch target or return continuation has a single predecessor.
    if (auto addr = fe::lookup(exits_, def))
        return block(rewrite(def->type())->as<Pi>(), [&](DefVec args) { return throw_to(addr, std::move(args)); });
    if (auto lam = def->isa_mut<Lam>(); lam && free_.contains(lam))
        return block(rewrite(def->type())->as<Pi>(), [&](DefVec args) { return call(lam, std::move(args)); });
    return RWPhase::rewrite(def);
}

const Def* Lifter::rewrite_imm_App(const App* app) {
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

const Def* Lifter::rewrite_mut_Lam(Lam* old_lam) {
    if (!old_lam->is_closed() || !old_lam->is_set()) return RWPhase::rewrite_mut_Lam(old_lam);
    return defer(old_lam, new_world().mut_lam(rewrite(old_lam->type())->as<Pi>()));
}

const Pi* Lifter::lifted_type(Lam* lam) {
    auto& w   = new_world();
    auto doms = rewrite(lam->type()->doms(lam->num_vars()));
    auto more = DefVec(Defs(fe::assert_lookup(free_, lam)),
                       [&](const Def* def) { return Pi::isa_cn(def->type()) ? w.type_i64() : rewrite(def->type()); });
    doms.insert(doms.begin() + pos(lam), more.begin(), more.end());
    return w.cn(doms);
}

Lam* Lifter::lifted(Lam* lam) {
    if (auto res = fe::lookup(lifted_, lam)) return res;
    auto res = new_world().mut_lam(lifted_type(lam))->set(lam->dbg_key());
    deferred_.emplace_back(lam, res);
    return lifted_[lam] = res;
}

const Def* Lifter::call(Lam* lam, DefVec args) {
    auto more = DefVec(Defs(fe::assert_lookup(free_, lam)), [&](const Def* def) { return pass(def); });
    args.insert(args.begin() + pos(lam), more.begin(), more.end());
    return new_world().app(lifted(lam), args);
}

const Def* Lifter::address(const Def* k) {
    if (auto addr = fe::lookup(exits_, k)) return addr;
    if (auto addr = fe::lookup(addrs_, k)) return addr;
    return addrs_[k] = cont_to(rewrite(k));
}

void Lifter::take(Lam* old_lam, Lam* new_lam) {
    const auto& free = fe::assert_lookup(free_, old_lam);
    auto n           = old_lam->num_vars();
    auto m           = new_lam->num_vars();
    auto at          = pos(old_lam);
    auto k           = free.size();
    map(old_lam->var(), new_world().tuple(DefVec(n, [&](size_t i) { return new_lam->var(m, i < at ? i : i + k); })));
    for (size_t i = 0; i != k; ++i) {
        auto var = new_lam->var(m, at + i)->set(free[i]->sym());
        if (Pi::isa_cn(free[i]->type()))
            exits_[free[i]] = var;
        else
            map(free[i], var);
    }
}

void Lifter::finalize() {
    while (!deferred_.empty()) {
        auto [old_lam, new_lam] = deferred_.back();
        deferred_.pop_back();
        exits_.clear(), addrs_.clear();

        auto _ = scoped(old_lam->free_vars());
        if (auto var = old_lam->has_var()) bind(var, new_lam->var()->isa<Var>());
        if (!free_.contains(old_lam)) {
            RWPhase::rewrite_stub(old_lam, new_lam);
            continue;
        }
        auto __ = enter(old_lam);
        take(old_lam, new_lam);
        new_lam->set(false, rewrite_filter_body(old_lam, new_lam)[1]);
    }
}

} // namespace mim::plug::mach
