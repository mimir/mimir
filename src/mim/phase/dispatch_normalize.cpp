#include "mim/phase/dispatch_normalize.h"

#include "mim/lam.h"

namespace mim {

namespace {

/// The return continuation that @p body passes to a call, if it is a Lam.
const App* call(const Def* body) {
    if (auto app = body->isa<App>(); app && Pi::isa_returning(app->callee_type()))
        if (auto n = app->num_args(); app->arg(n, n - 1)->isa<Lam>()) return app;
    return nullptr;
}

const Def* ret_cont(const App* call) {
    auto n = call->num_args();
    return call->arg(n, n - 1);
}

} // namespace

bool DispatchNormalize::analyze() {
    auto queue = fe::BFSWorklist<DefSet>();
    for (auto mut : old_world().externals().muts())
        queue.push(mut);
    while (!queue.empty()) {
        auto def = queue.pop();
        if (auto lam = def->isa_mut<Lam>(); lam && lam->is_set()) count(lam->body());
        for (auto dep : def->deps())
            queue.push(dep);
    }
    for (auto [lam, n] : preds_)
        if (n != 1) nested_.erase(lam);
    return false;
}

void DispatchNormalize::count(const Def* body) {
    auto nest = [this](const Def* def) {
        if (auto lam = def->isa_mut<Lam>()) {
            ++preds_[lam];
            nested_.emplace(lam);
        }
    };
    if (auto dispatch = Dispatch(body)) {
        auto todo = fe::Vector<Switch>{dispatch};
        while (!todo.empty()) {
            auto sw = todo.back();
            todo.pop_back();
            for (size_t i = 0, n = sw.num_targets(); i != n; ++i)
                if (auto nested = Switch(sw.target(i)))
                    todo.emplace_back(nested);
                else
                    nest(sw.target(i));
        }
    } else if (auto app = body->isa<App>()) {
        if (auto lam = app->callee()->isa_mut<Lam>()) ++preds_[lam];
        if (auto c = call(app)) nest(ret_cont(c));
    }
}

std::array<const Def*, 2> DispatchNormalize::rewrite_filter_body(Lam* old_lam, Lam* new_lam) {
    auto& w = new_world();
    // Neither merged with a twin nor made immutable, it stays a block of its own.
    if (nested_.contains(old_lam)) w.sealer().keep(new_lam);
    if (auto dispatch = Dispatch(old_lam->body()))
        return {rewrite(old_lam->filter()), w.app(normalize(dispatch), rewrite(dispatch.arg()))};
    if (auto c = call(old_lam->body())) {
        auto n    = c->num_args();
        auto args = DefVec(n, [&](size_t i) { return i + 1 == n ? target(c->arg(n, i)) : rewrite(c->arg(n, i)); });
        return {rewrite(old_lam->filter()), w.app(rewrite(c->callee()), args)};
    }
    return RWPhase::rewrite_filter_body(old_lam, new_lam);
}

const Def* DispatchNormalize::normalize(Switch sw) {
    auto& w      = new_world();
    auto targets = DefVec(sw.num_targets(), [&](size_t i) { return target(sw.target(i)); });
    auto callee  = w.extract(w.tuple(targets), rewrite(sw.index()));
    if (callee != rewrite(sw.extract())) log().d("dispatch-normalize: {} → {}", sw.extract(), callee);
    return callee;
}

const Def* DispatchNormalize::target(const Def* old_target) {
    if (auto sw = Switch(old_target)) return wrap(normalize(sw));
    if (auto lam = old_target->isa_mut<Lam>(); lam && nested_.contains(lam)) return rewrite(lam);
    return wrap(rewrite(old_target));
}

const Def* DispatchNormalize::wrap(const Def* f) {
    auto& w     = new_world();
    auto target = w.mut_lam(f->type()->as<Pi>());
    w.sealer().keep(target);
    if (auto lam = f->isa_imm<Lam>()) return target->set(lam->filter(), lam->body());
    target->set(f->dbg_key())->debug_prefix(std::string("eta_"));
    return target->app(true, f, target->var());
}

} // namespace mim
