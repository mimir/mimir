#include "mim/plug/mach/schedule.h"

namespace mim::plug::mach {

void Schedule::place(Lam* curr, const Def* def) {
    if (def->isa_mut()) return;
    if (auto addr = Axm::isa<code>(def)) {
        auto lam = addr->arg()->isa_mut<Lam>();
        if (!lam || !lam->is_closed())
            addr->arg()
                ->blame("{} backend: `{}` is used as a value but is no closed function", target_.name(), addr->arg())
                .n("the plugin `clos` converts such a function into a closure")
                .bail();
    }
    if (auto k = isa_landing(def)) {
        auto lam = scheduler_->nest()[k]->inest()->mut()->as<Lam>();
        if (placed_.emplace(def).second) insns_[lam].emplace_back(def);
        return;
    }
    if (auto fl = Target::isa_flagged(def))
        if (auto plain = fuse(curr, fl)) {
            fused_[plain] = fl;
            return place(curr, plain);
        }

    auto insn  = is_insn(def);
    auto remat = is_remat(def);
    auto local = sets_flags(def);
    if (!remat && !home(curr, def).emplace(def).second) return;
    if (remat && !target_.is_cond(def->as<App>()) && recent(curr, def)) return;
    if (target_.is_mem(def)) mems_[scheduler_->early(def)->mut()->as<Lam>()].emplace_back(def);
    if (auto node = insn && !remat && !local ? scheduler_->smart(curr, def) : nullptr) curr = node->mut()->as<Lam>();

    auto app  = def->isa<App>();
    auto ops  = app && def == curr->body() ? terminator_ops(curr, app) : DefVec(def->ops().begin(), def->ops().end());
    auto last = [&](const Def* op) {
        auto ex = op->isa<Extract>();
        return is_remat(op) || sets_flags(op) || (ex && Target::isa_flagged(ex->tuple()));
    };
    for (auto op : ops)
        if (!last(op)) place(curr, op);
    // Last, so that nothing separates a rematerialized operand or the flags from their user.
    for (auto op : ops)
        if (last(op)) place(curr, op);
    if (insn) insns_[curr].emplace_back(def);
}

const App* Schedule::fuse(Lam* curr, const App* flagged) {
    auto f = flagged->decurry()->arg();
    if (!target_.flags_setter(f, true)) return nullptr;
    for (auto use : scheduler_->uses(flagged->arg()))
        if (auto app = use->isa<App>(); app && app->callee() == f && app->arg() == flagged->arg())
            if (auto node = scheduler_->smart(curr, app); node && node->mut() == curr) return app;
    return nullptr;
}

DefVec Schedule::terminator_ops(Lam* curr, const App* app) {
    auto arg   = app->arg();
    auto args  = arg->isa<Tuple>() ? DefVec(arg->ops().begin(), arg->ops().end()) : DefVec{arg};
    auto n     = args.size();
    auto memo  = DefMap<size_t>();
    auto needs = fe::Vector<size_t>(n, [&](size_t j) { return need(curr, args[j], memo); });

    // `before[j]` lists the arguments that have to go before the `j`th.
    auto before = fe::Vector<fe::Vector<size_t>>(n);
    if (auto callee = app->callee()->isa_mut<Lam>(); callee && n > 1 && callee->num_vars() == n) {
        auto vars = DefMap<size_t>();
        for (size_t j = 0; j != n; ++j)
            if (auto var = callee->var(n, j); !target_.is_mem(var)) vars.emplace(var, j);
        auto seen = DefMap<fe::Bitset>();
        auto rs   = fe::Vector<fe::Bitset>(n, [&](size_t k) { return reads(curr, args[k], vars, seen); });
        for (size_t j = 0; j != n; ++j)
            if (rs[j][j])
                for (size_t k = 0; k != n; ++k)
                    if (k != j && rs[k][j]) before[j].emplace_back(k);
    }

    auto ops  = DefVec();
    auto done = fe::Bitset();
    auto free = [&](size_t j) { return std::ranges::all_of(before[j], [&](size_t k) { return done[k]; }); };
    // The first free argument of the highest need, or of all if a cycle leaves none free.
    auto pick = [&](bool all) {
        auto best = n;
        for (size_t j = 0; j != n; ++j)
            if (!done[j] && (all || free(j)) && (best == n || needs[j] > needs[best])) best = j;
        return best;
    };
    while (ops.size() != n) {
        auto j = pick(false);
        if (j == n) j = pick(true);
        done[j] = true;
        ops.emplace_back(args[j]);
    }

    // A terminator branches on its condition last.
    if (auto cond = target_.isa_cond(app->callee())) {
        ops.emplace_back(app->callee()->as<Extract>()->tuple());
        ops.emplace_back(cond->arg());
    } else {
        ops.emplace_back(app->callee());
    }
    return ops;
}

size_t Schedule::need(Lam* curr, const Def* def, DefMap<size_t>& memo) {
    if (def->isa_mut() || placed(curr, def)) return 0;
    if (auto n = fe::lookup(memo, def)) return *n;
    auto needs = fe::Vector<size_t>(def->num_ops(), [&](size_t i) { return need(curr, def->op(i), memo); });
    std::ranges::sort(needs, std::greater{});
    auto insn = is_insn(def);
    auto res  = size_t(insn ? 1 : 0);
    for (size_t i = 0; i != needs.size(); ++i)
        res = std::max(res, needs[i] + (insn ? i : 0));
    return memo[def] = res;
}

fe::Bitset Schedule::reads(Lam* curr, const Def* def, const DefMap<size_t>& vars, DefMap<fe::Bitset>& memo) {
    auto res = fe::Bitset();
    if (auto i = fe::lookup(vars, def)) {
        res[*i] = true;
        return res;
    }
    if (def->isa_mut() || placed(curr, def)) return res;
    if (auto rs = fe::lookup(memo, def)) return *rs;
    for (auto op : def->ops())
        res |= reads(curr, op, vars, memo);
    return memo[def] = res;
}

void Schedule::start() {
    old_world().for_each<Lam>(true, [&](Lam* lam) { plan(Nest(lam, Nest::Place::Late)); });
    RWPhase::start();
}

void Schedule::plan(const Nest& nest) {
    auto scheduler = Scheduler(nest);
    scheduler_     = &scheduler;
    placed_.clear(), visited_.clear(), last_use_.clear();

    for (auto mut : nest.muts())
        if (auto lam = mut->isa<Lam>(); lam && lam->is_set() && mem_.emplace(lam, mem_index(lam)).second)
            place(lam, lam->body());
    hold(nest);
    scheduler_ = nullptr;
}

const Def* Schedule::held_lit(const Def* def) const {
    auto app = def->isa<App>();
    if (!app || !is_insn(app) || target_.is_cond(app)) return nullptr;
    if (is_remat(app)) return target_.loads_held(app->callee(), app->arg()) ? app->arg() : nullptr;
    if (!target_.pools(app)) return nullptr;
    auto lit = Target::strip(target_.operands(app).back());
    return target_.holds(lit) ? lit : nullptr;
}

void Schedule::hold(const Nest& nest) {
    auto uses   = DefMap<fe::Vector<Lam*>>();
    auto lits   = DefVec();
    auto lit_of = Def2Def();
    for (auto mut : nest.muts())
        if (auto lam = mut->isa<Lam>(); lam && insns_.contains(lam))
            for (auto def : insns_[lam])
                if (auto lit = held_lit(def)) {
                    auto& us = uses[lit];
                    if (us.empty()) lits.emplace_back(lit);
                    us.emplace_back(lam);
                    lit_of[def] = lit;
                }

    auto chained = [&](const Nest::Node* n) {
        auto lam = n->mut()->isa<Lam>();
        auto i   = lam ? fe::lookup(mem_, lam) : nullptr;
        return i && *i != lam->num_vars();
    };
    for (auto lit : lits) {
        const auto& us = uses[lit];
        auto node      = nest[us.front()];
        for (auto lam : us)
            node = Nest::lca(node, nest[lam]);
        const Nest::Node* home = nullptr;
        for (auto n = node; n; n = n->inest())
            if (chained(n) && (!home || n->loop_depth() < home->loop_depth())) home = n;
        if (!home) continue;
        auto loop = std::ranges::any_of(us, [&](Lam* lam) { return nest[lam]->loop_depth() > home->loop_depth(); });
        // Outside of loops, two pool operands take one instruction less than a load and two register operands.
        if (us.size() < 3 && !loop) continue;

        auto load = target_.load_lit(lit);
        auto& at  = insns_[home->mut()->as<Lam>()];
        auto first
            = size_t(std::ranges::find_if(at, [&](const Def* d) { return fe::lookup(lit_of, d) == lit; }) - at.begin());
        // A block's uses are consecutive in `us`.
        for (Lam* prev = nullptr; auto lam : us) {
            if (std::exchange(prev, lam) == lam) continue;
            auto& order = insns_[lam];
            for (auto def : order)
                if (def != load && fe::lookup(lit_of, def) == lit) held_[def] = load;
            std::erase(order, load);
        }
        at.insert(at.begin() + std::min(first, at.size()), load);
    }
}

size_t Schedule::mem_index(Lam* lam) {
    auto n = lam->num_vars();
    auto i = n;
    for (size_t j = 0; j != n && i == n; ++j)
        if (target_.is_mem(lam->var(n, j))) i = j;

    // Direct style has no chain, so an instruction in there runs into rewrite_imm_App.
    if (i == n && Lam::isa_cn(lam))
        lam->blame("{} backend: continuation `{}` has no `mem.M` to schedule on", target_.name(), lam).bail();
    if (i != n && !Lam::isa_cn(lam))
        lam->blame("{} backend: direct-style function `{}` takes a `mem.M`, which only a continuation can schedule on",
                   target_.name(), lam)
            .bail();
    if (i != n && !lam->body()->isa<App>())
        lam->blame("{} backend: the body of continuation `{}` is no jump: `{}`", target_.name(), lam, lam->body())
            .bail();
    return i;
}

const Def* Schedule::rewrite_imm_App(const App* app) {
    // chain() maps every instruction it places, so this one escaped all schedules.
    if (is_insn(app))
        app->blame("{} backend: instruction `{}` is not on the `mem.M` chain of a continuation", target_.name(), app)
            .bail();
    return RWPhase::rewrite_imm_App(app);
}

const Def* Schedule::rewrite_mut_Lam(Lam* old_lam) {
    if (!old_lam->is_closed() || !old_lam->is_set()) return RWPhase::rewrite_mut_Lam(old_lam);

    // A closed Lam must not see the scopes of the Lam that references it, so it is rewritten from the root scope.
    auto new_lam = new_world().mut_lam(rewrite(old_lam->type())->as<Pi>());
    deferred_.emplace_back(old_lam, new_lam);
    return map(old_lam, new_lam);
}

void Schedule::finalize() {
    while (!deferred_.empty()) {
        auto [old_lam, new_lam] = deferred_.back();
        deferred_.pop_back();
        RWPhase::rewrite_stub(old_lam, new_lam);
    }
}

std::array<const Def*, 2> Schedule::rewrite_filter_body(Lam* old_lam, Lam* new_lam) {
    auto i = fe::lookup(mem_, old_lam);
    if (!i || *i == old_lam->num_vars()) return RWPhase::rewrite_filter_body(old_lam, new_lam);

    auto _ = scoped(Vars(old_lam->var()->as<Var>()), Vars(new_lam->var()->as<Var>()));
    chain(old_lam, new_lam, *i);
    return {rewrite(old_lam->filter()), rewrite_term(old_lam->body())};
}

const Def* Schedule::rewrite_cont(const Def* def) {
    auto new_def = rewrite(def);
    auto lam     = def->isa_mut<Lam>();
    if (!lam || lam->is_set()) return new_def;
    auto& w  = new_world();
    auto eta = w.mut_lam(new_def->type()->as<Pi>())->set(def->dbg());
    return eta->set(false, w.app<false>(new_def, eta->var()));
}

const Def* Schedule::rewrite_term(const Def* term) {
    auto& w  = new_world();
    auto app = term->isa<App>();
    if (auto dispatch = Dispatch(term)) {
        auto cond    = target_.isa_cond(app->callee());
        auto index   = cond ? w.app(rewrite(cond->callee()), rewrite(cond->arg())) : rewrite(dispatch.index());
        auto targets = DefVec(dispatch.num_targets(), [&](size_t i) { return rewrite_cont(dispatch.target(i)); });
        return w.app(w.extract(w.tuple(targets), index), rewrite(app->arg()));
    }
    if (app && Pi::isa_returning(app->callee()->type())) {
        auto callee = rewrite(app->callee());
        auto n      = app->num_args();
        auto args
            = DefVec(n, [&](size_t i) { return i + 1 == n ? rewrite_cont(app->arg(n, i)) : rewrite(app->arg(n, i)); });
        return w.app(callee, args);
    }
    return rewrite(term);
}

void Schedule::chain(Lam* old_lam, Lam* new_lam, size_t i) {
    auto& w    = new_world();
    auto n     = old_lam->num_vars();
    auto m     = new_lam->var(n, i)->set(old_lam->var(n, i)->dbg_key());
    auto order = std::move(insns_[old_lam]);
    auto mems  = std::move(mems_[old_lam]);
    auto lands = fe::Vector<std::pair<Lam*, Lam*>>();

    // The flags of the branch go after the instructions hoisted into lam, so the CPU fuses them with the branch.
    if (auto cond = target_.isa_cond(old_lam->body()->as<App>()->callee())) {
        auto fl  = cond->arg();
        auto ex  = fl->isa<Extract>();
        auto set = ex && Target::isa_flagged(ex->tuple()) ? ex->tuple() : fl;
        if (sets_flags(set) && std::ranges::contains(order, set) && order.back() != set) {
            auto reads
                = [&](const Def* d) { return d != set && std::ranges::contains(target_.operands(d->as<App>()), fl); };
            if (!std::ranges::any_of(order, reads)) std::erase(order, set);
            order.emplace_back(set);
        }
    }

    for (auto old_def : order) {
        auto app = old_def->as<App>();
        if (auto old_k = isa_landing(app)) {
            auto k   = land(old_k);
            auto res = w.call<mach::sched>(w.app(w.app(w.annex<cont>(), w.lit_nat_0()), k->type()), m, k);
            m        = res->proj(2, 0);
            map(old_def, res->proj(2, 1));
            lands.emplace_back(old_k, k);
        } else if (Axm::isa<mach::sched>(app)) {
            auto f       = rewrite(Target::sched_insn(app));
            auto flagged = Target::is_flagged(app);
            auto wrap    = flagged || clobbers(app, Target::sched_res(app));
            if (wrap) f = w.call<mach::flagged>(f);
            auto res = w.call<mach::sched>(f, m, args(app))->as<App>();
            m        = res->proj(2, 0);
            map(old_def, flagged == wrap ? res : w.tuple({res->proj(2, 0), Target::sched_res(res)}));
        } else if (target_.prev_mem(app)) {
            auto old_arg = app->arg();
            auto k       = old_arg->num_projs();
            auto args    = DefVec(k, [&](size_t j) {
                auto a = old_arg->proj(k, j);
                return target_.is_mem(a) ? m : rewrite(a);
            });
            auto new_app = w.app(rewrite(app->callee()), args);
            m            = Target::next_mem(new_app);
            if (m != new_app) map(old_def, new_app);
        } else if (auto fl = Target::isa_flagged(app)) {
            auto setter = target_.flags_setter(rewrite(fl->decurry()->arg()), false);
            if (!setter) app->blame("{} backend: no instruction sets the flags of `{}`", target_.name(), app).bail();
            auto res = w.call<mach::sched>(setter, m, args(app));
            m        = res->proj(2, 0);
            map(app->proj(2, 1), res->proj(2, 1));
        } else {
            auto f = rewrite(app->callee());
            if (clobbers(app, app)) f = w.call<mach::flagged>(f);
            auto res = w.call<mach::sched>(f, m, args(app))->as<App>();
            m        = res->proj(2, 0);
            map(old_def, Target::sched_res(res));
            if (auto fl = fe::lookup(fused_, old_def); fl && Target::is_flagged(res))
                map(fl->proj(2, 1), Target::sched_flags(res));
        }
    }

    // Their bodies may mention each other's addresses and whatever the chain computes.
    for (auto [old_k, k] : lands)
        rewrite_stub(old_k, k);
    for (auto old_mem : mems)
        map(old_mem, m);
    // The whole Var may be passed on, so it must carry the end of the chain as well.
    if (n > 1)
        map(old_lam->var(), w.tuple(DefVec(n, [&](size_t j) { return j == i ? m : rewrite(old_lam->var(n, j)); })));
}

Lam* Schedule::land(Lam* old_k) {
    auto& w   = new_world();
    auto n    = old_k->num_vars();
    auto env  = first_value(old_k->doms());
    auto doms = rewrite(old_k->type())->as<Pi>()->doms(n);
    doms[env] = w.annex<Env>();
    auto k    = w.mut_con(doms)->set(old_k->dbg_key());
    map(old_k, k);
    map(old_k->var(n, env), w.call<view>(w.type_i64(), k->var(n, env)));
    return k;
}

const Def* Schedule::args(const App* app) {
    auto load = fe::lookup(held_, app);
    if (!load) return rewrite(app->arg());
    auto& w    = new_world();
    auto ops   = target_.operands(app);
    auto res   = DefVec(ops.size(), [&](size_t i) { return rewrite(ops[i]); });
    auto last  = ops.back();
    auto reg   = rewrite(load);
    res.back() = Target::is_view(last) ? w.app(rewrite(last->as<App>()->callee()), reg) : reg;
    return w.tuple(res);
}

} // namespace mim::plug::mach
