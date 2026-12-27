#pragma once

#include "mim/plug/mach/target.h"

namespace mim::plug::mach {

/// Jumps to the continuation at the address @p addr with @p args, of which the first is the memory.
/// The address is that of a record that starts with the address of the code, which takes it as its first argument.
inline const Def* throw_to(const Def* addr, DefVec args) {
    auto& w        = addr->world();
    auto [m, code] = w.call<load>(w.type_i64(), Defs{args.front(), addr})->projs<2>();
    args.front()   = m;
    args.insert(args.begin() + 1, addr);
    auto doms = DefVec(args.size(), [&](size_t i) { return args[i]->type(); });
    return w.app(w.call<view>(w.cn(doms), code), args);
}

/// The address of the record of the continuation that @p app jumps to if it is a throw_to().
inline const Def* isa_throw(const App* app) {
    if (auto v = Axm::isa<view>(app->callee()); v && !Pi::isa_returning(v->type()) && app->num_args() > 1)
        if (auto code = v->arg()->isa<Extract>())
            if (auto ld = Axm::isa<load>(code->tuple())) {
                auto [_, addr] = ld->args<2>();
                if (app->arg(app->num_args(), 1) == addr) return addr;
            }
    return nullptr;
}

/// The `k` of `cont k` if it is open.
inline Lam* isa_open_cont(const Def* def) {
    auto app = Axm::isa<cont>(def);
    auto k   = app ? app->arg()->isa_mut<Lam>() : nullptr;
    return k && !k->is_closed() ? k : nullptr;
}

/// The address of a continuation that passes its arguments on to @p k, which never returns.
inline const Def* cont_to(const Def* k) {
    auto& w   = k->world();
    auto doms = k->type()->as<Pi>()->doms();
    doms.insert(doms.begin() + 1, w.type_i64());
    auto n    = doms.size();
    auto wrap = w.mut_con(doms)->set(k->dbg_key());
    auto args = DefVec(n - 1, [&](size_t i) { return wrap->var(n, i == 0 ? 0 : i + 1); });
    return w.call<cont>(0, wrap->set(false, w.app(k, args)));
}

/// The return continuation `k` if @p wrap is that of cont_to(`k`).
inline const Def* isa_cont_to(Lam* wrap) {
    auto term = wrap->is_set() ? wrap->body()->isa<App>() : nullptr;
    auto n    = wrap->num_vars();
    if (!term || !Var::isa_tproj(term->callee()).first || term->num_args() != n - 1) return nullptr;
    for (size_t i = 0; i != n - 1; ++i)
        if (term->arg(n - 1, i) != wrap->var(n, i == 0 ? 0 : i + 1)) return nullptr;
    return term->callee();
}

} // namespace mim::plug::mach
