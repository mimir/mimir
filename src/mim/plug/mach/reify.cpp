#include "mim/plug/mach/reify.h"

#include "mim/plug/mach/cont.h"

namespace mim::plug::mach {

void Reify::start() {
    escape_.emplace(old_world());
    if (!escape_->reified().empty()) RWPhase::start();
    escape_.reset();
}

const Def* Reify::rewrite_imm_App(const App* app) {
    if (auto lam = app->callee()->isa_mut<Lam>(); lam && is_reified(lam)) {
        auto n    = app->num_args();
        auto args = DefVec(n, [&](size_t i) { return pass(app->arg(n, i)); });
        return new_world().app(rewrite(lam), args);
    }
    if (auto k = Escape::isa_cont(app))
        if (auto ret = Escape::isa_ret(k))
            if (auto addr = fe::lookup(exits_, ret)) return addr;
    return Lifter::rewrite_imm_App(app);
}

const Def* Reify::rewrite_mut_Lam(Lam* old_lam) {
    if (!is_reified(old_lam)) return Lifter::rewrite_mut_Lam(old_lam);
    auto n       = old_lam->num_vars();
    auto& w      = new_world();
    auto doms    = DefVec(n, [&](size_t i) { return i == n - 1 ? w.type_i64() : rewrite(old_lam->type()->dom(n, i)); });
    auto new_lam = w.mut_con(doms)->set(old_lam->dbg_key());
    if (old_lam->is_closed()) return defer(old_lam, new_lam);
    bind(old_lam->var()->as<Var>(), new_lam->var()->as<Var>());
    return RWPhase::rewrite_stub(old_lam, new_lam);
}

std::array<const Def*, 2> Reify::rewrite_filter_body(Lam* old_lam, Lam* new_lam) {
    if (is_reified(old_lam)) {
        auto n    = old_lam->num_vars();
        auto ret  = old_lam->ret_var();
        auto vars = new_lam->vars(n);
        exits_.emplace(ret, vars.back());
        // The whole Var may be passed on.
        vars.back() = rewrite(ret);
        map(old_lam->var(), vars);
    }
    return Lifter::rewrite_filter_body(old_lam, new_lam);
}

} // namespace mim::plug::mach
