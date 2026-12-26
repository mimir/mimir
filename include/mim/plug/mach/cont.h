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

} // namespace mim::plug::mach
