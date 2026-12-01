#include "mim/plug/mach/schedule.h"

namespace mim::plug::mach {

void Schedule::place(Lam* curr, const Def* def) {
    if (def->isa_mut()) return;

    auto insn  = is_insn(def);
    auto remat = is_remat(def);
    auto local = sets_flags(def);
    if (!remat && !(insn && !local ? placed_ : visited_[curr]).emplace(def).second) return;
    if (target_.is_mem(def)) mems_[scheduler_->early(def)->mut()->as<Lam>()].emplace_back(def);
    if (auto node = insn && !remat && !local ? scheduler_->smart(curr, def) : nullptr) curr = node->mut()->as<Lam>();

    auto ops = DefVec(def->ops().begin(), def->ops().end());
    // A terminator branches on its condition last.
    if (auto app = def->isa<App>(); app && def == curr->body()) {
        ops = {app->arg(), app->callee()};
        if (auto cond = target_.isa_cond(app->callee()))
            ops = {app->arg(), app->callee()->as<Extract>()->tuple(), cond->arg()};
    }
    auto last = [&](const Def* op) { return is_remat(op) || sets_flags(op); };
    for (auto op : ops)
        if (!last(op)) place(curr, op);
    // Last, so that nothing separates a rematerialized operand or the flags from their user.
    for (auto op : ops)
        if (last(op)) place(curr, op);
    if (insn) insns_[curr].emplace_back(def);
}

void Schedule::visit(const Nest& nest) {
    auto scheduler = Scheduler(nest);
    scheduler_     = &scheduler;
    reset();
    placed_.clear(), threaded_.clear(), visited_.clear(), insns_.clear(), mems_.clear();

    for (auto mut : nest.muts())
        if (auto lam = mut->isa<Lam>(); lam && lam->is_set()) place(lam, lam->body());
    rewrite(root());
}

const Def* Schedule::rewrite(const Def* old_def) {
    if (auto mut = old_def->isa_mut()) {
        if (auto lam = mut->isa<Lam>(); lam && lam->is_set() && nest()[lam] && threaded_.emplace(lam).second)
            thread(lam);
        return mut;
    }
    return Rewriter::rewrite(old_def);
}

const Def* Schedule::rewrite_imm_App(const App* app) {
    // thread() maps every instruction it places, so this one escaped all schedules.
    if (is_insn(app))
        app->blame("{} backend: instruction `{}` is not on the `mem.M` chain of a continuation", target_.name(), app)
            .bail();
    return Rewriter::rewrite_imm_App(app);
}

void Schedule::thread(Lam* lam) {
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

    auto _ = scoped(Vars(lam->has_var()), Vars(lam->has_var()));
    if (i != n) chain(lam, i);
    auto filter = rewrite(lam->filter());
    auto body   = i != n ? rewrite_term(lam->body()) : rewrite(lam->body());
    lam->unset()->set(filter, body);
}

const Def* Schedule::rewrite_term(const Def* term) {
    auto app  = term->isa<App>();
    auto cond = app ? target_.isa_cond(app->callee()) : nullptr;
    if (!cond) return rewrite(term);
    auto& w    = world();
    auto ex    = app->callee()->as<Extract>();
    auto index = w.app(rewrite(cond->callee()), rewrite(cond->arg()));
    return w.app(w.extract(rewrite(ex->tuple()), index), rewrite(app->arg()));
}

void Schedule::chain(Lam* lam, size_t i) {
    auto& w    = world();
    auto n     = lam->num_vars();
    auto m     = lam->var(n, i);
    auto order = std::move(insns_[lam]);
    auto mems  = std::move(mems_[lam]);

    // The flags of the branch go after the instructions hoisted into lam, so the CPU fuses them with the branch.
    if (auto cond = target_.isa_cond(lam->body()->as<App>()->callee())) {
        auto fl = cond->arg();
        if (sets_flags(fl) && !order.empty() && order.back() != fl) {
            auto reads = [&](const Def* d) { return std::ranges::contains(Target::operands(d->as<App>()), fl); };
            if (!std::ranges::any_of(order, reads)) std::erase(order, fl);
            order.emplace_back(fl);
        }
    }

    for (auto old_def : order) {
        auto app = old_def->as<App>();
        if (Axm::isa<mach::sched>(app)) {
            auto res = w.call<mach::sched>(rewrite(Target::sched_insn(app)), m, rewrite(app->arg()));
            m        = res->proj(2, 0);
            map(old_def, res);
        } else if (target_.prev_mem(app)) {
            auto old_arg = app->arg();
            auto k       = old_arg->num_projs();
            auto args    = DefVec(k, [&](size_t j) {
                auto a = old_arg->proj(k, j);
                return target_.is_mem(a) ? m : rewrite(a);
            });
            auto new_app = w.app(rewrite(app->callee()), args);
            if (target_.is_mem(new_app)) {
                m = new_app;
            } else {
                m = new_app->proj(2, 0);
                map(old_def, new_app);
            }
        } else {
            auto res = w.call<mach::sched>(rewrite(app->callee()), m, rewrite(app->arg()));
            m        = res->proj(2, 0);
            map(old_def, res->proj(2, 1));
        }
    }

    for (auto old_mem : mems)
        map(old_mem, m);
    // The whole Var may be passed on, so it must carry the end of the chain as well.
    if (n > 1) map(lam->var(), w.tuple(DefVec(n, [&](size_t j) { return j == i ? m : lam->var(n, j); })));
}

} // namespace mim::plug::mach
