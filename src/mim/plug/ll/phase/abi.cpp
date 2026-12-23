#include "mim/plug/ll/phase/abi.h"

#include <bit>

#include <mim/plug/core/core.h>

namespace mim::plug::ll::phase {

namespace {

using Leaves = fe::Vector<std::pair<u64, const Def*>>;

/// The machine `mim` was built for.
constexpr Abi::Kind native(Emitter::Os os) {
#if defined(__aarch64__) || defined(_M_ARM64)
    return (void)os, Abi::Kind::aapcs64;
#elif defined(__x86_64__) || defined(_M_X64)
    return os == Emitter::Os::windows ? Abi::Kind::win64 : Abi::Kind::sysv;
#else
    return (void)os, Abi::Kind::none;
#endif
}

Abi::Kind parse(fe::View<std::string> args) {
    auto abi = arg_value(args, "abi");
    if (!abi || abi == "native") return native(arg_os("ll", args));
    if (abi == "sysv") return Abi::Kind::sysv;
    if (abi == "aapcs64") return Abi::Kind::aapcs64;
    if (abi == "win64") return Abi::Kind::win64;
    if (abi == "none") return Abi::Kind::none;
    fe::throwf("ll: unknown abi `{}`; `-X ll:abi=` takes sysv, aapcs64, win64, none, native", *abi);
}

bool is_mem(const Def* type) { return Axm::isa<mem::M>(type); }

/// The number of parameters in the component @p type of a domain.
size_t group_size(const Def* type) {
    auto sigma = type->isa<Sigma>();
    return sigma && std::ranges::any_of(sigma->ops(), is_mem) ? sigma->num_ops() : 1;
}

bool is_aggregate(const Def* type) {
    auto n = Lit::isa(type->arity());
    if (!n || *n < 2 || !(type->isa<Sigma>() || type->isa<Arr>())) return false;
    return std::ranges::all_of(
        type->projs(), [](const Def* t) { return t->isa<Nat>() || Idx::isa(t) || math::isa_f(t) || is_aggregate(t); });
}

/// Appends each scalar of @p type and its offset from @p off to @p res.
void leaves(const Def* type, u64 off, Leaves& res) {
    if (!is_aggregate(type)) return (void)res.emplace_back(off, type);
    auto projs = type->projs();
    auto l     = core::layout(projs);
    if (!l) type->blame(MIM_LL_BE "a C function takes or returns `{}`, which has no static size", type).bail();
    for (size_t i = 0; i != projs.size(); ++i)
        leaves(projs[i], off + l->offsets[i], res);
}

const Def* bitcast(const Def* type, const Def* val) { return type->world().call<core::bitcast>(type, val); }

} // namespace

Abi::Abi(World& world, flags_t annex)
    : RWPhase(world, annex)
    , kind_(parse(args())) {}

void Abi::start() {
    if (kind_ != Kind::none) RWPhase::start();
}

/*
 * Signature
 */

/// Follows how clang coerces a struct on each ABI.
DefVec Abi::pass(const Def* type, Regs& regs, bool ret) {
    if (!is_aggregate(type)) {
        if (auto& n = math::isa_f(type) ? regs.vec : regs.gpr; n != 0 && !is_mem(type)) --n;
        return {type};
    }

    auto& w    = new_world();
    auto size  = Lit::expect<u64>(core::op(core::trait::size, type), "a statically-sized aggregate");
    auto words = fe::pad(size, 8) / 8;
    auto array = [&](u64 n, const Def* t) { return n == 1 ? t : w.call<Array>(Defs{w.lit_nat(n), t}); };
    auto parts = Leaves();
    leaves(type, 0, parts);

    switch (kind_) {
        case Kind::none: std::unreachable();
        case Kind::win64:
            if (size <= 8 && std::has_single_bit(size)) return {w.type_int(8 * size)};
            break;
        case Kind::aapcs64: {
            auto t = parts.front().second;
            if (parts.size() <= 4 && math::isa_f(t)
                && std::ranges::all_of(parts, [t](const auto& p) { return p.second == t; }))
                return {array(parts.size(), t)};
            if (words <= 2) return {array(words, w.type_i64())};
            break;
        }
        case Kind::sysv: {
            if (words > 2) break;
            auto need = Regs{0, 0};
            auto res  = DefVec(size_t(words), [&](size_t i) -> const Def* {
                bool vec = std::ranges::all_of(
                    parts, [i](const auto& p) { return p.first / 8 != i || math::isa_f(p.second).has_value(); });
                ++(vec ? need.vec : need.gpr);
                return vec ? w.annex<math::F64>() : w.type_i64();
            });
            if (ret) return {res.front() == res.back() ? array(words, res.front()) : w.sigma(res)};
            if (need.gpr > regs.gpr || need.vec > regs.vec) break;
            regs.gpr -= need.gpr;
            regs.vec -= need.vec;
            return res;
        }
    }
    if (kind_ == Kind::sysv && !ret) return {w.call<ByVal>(type)};
    return {w.call<ByRef>(type)};
}

const Abi::Sig* Abi::sig(Lam* lam) {
    if (kind_ == Kind::none || (lam->is_set() && !lam->is_external()) || !Pi::isa_cn(lam->type())) return nullptr;
    if (auto i = sigs_.find(lam); i != sigs_.end()) return i->second.get();

    auto& w  = new_world();
    auto dom = rewrite(lam->type()->dom());
    auto n   = lam->type()->num_doms();
    auto res = std::make_unique<Sig>();

    // Only a pointer's pointee may depend on another parameter, which does not matter to C.
    auto tops = DefVec();
    for (size_t i = 0; i != n; ++i) {
        auto type  = w.component(dom, tops, n, i);
        auto k     = res->groups.emplace_back(group_size(type));
        auto parts = DefVec();
        for (size_t j = 0; j != k; ++j) {
            res->types.emplace_back(k == 1 ? type : w.component(type, parts, k, j));
            parts.emplace_back(w.top(res->types.back()));
        }
        tops.emplace_back(k == 1 ? parts.front() : w.tuple(type, parts));
    }
    n = res->types.size();

    if (std::ranges::any_of(res->types, is_mem)) {
        bool any  = false;
        auto regs = Regs{6, 8};
        if (lam->type()->ret_pi()) {
            auto old  = res->types.back()->as<Pi>();
            auto doms = old->doms();
            res->ret  = old;
            if (std::ranges::count_if(doms, [](const Def* t) { return !is_mem(t); }) == 1)
                for (auto& t : doms)
                    if (is_aggregate(t)) {
                        auto ret_regs = Regs{2, 2};
                        t             = pass(t, ret_regs, true).front();
                        any           = true;
                        if (Axm::isa<ByRef>(t)) --regs.gpr;
                    }
            if (any) res->ret = w.cn(doms);
        }

        for (size_t i = 0; i != n; ++i) {
            auto t = res->types[i];
            any |= is_aggregate(t);
            res->params.emplace_back(res->ret && i == n - 1 ? DefVec{res->ret} : pass(t, regs, false));
        }
        if (!any) res = nullptr;
    } else {
        res = nullptr;
    }
    // Rewriting the type may ask for other signatures and rehash sigs_.
    return sigs_.emplace(lam, std::move(res)).first->second.get();
}

/*
 * Rewrite
 */

const Def* Abi::jump(const Def* ret, Defs args) {
    auto& w    = new_world();
    auto types = ret->type()->as<Pi>()->doms();
    return w.app(ret, w.tuple(DefVec(args.size(), [&](size_t i) { return bitcast(types[i], args[i]); })));
}

Lam* Abi::c_fun(Lam* old) {
    if (auto fun = fe::lookup(funs_, old)) return fun;

    auto& w   = new_world();
    auto s    = sig(old);
    auto doms = DefVec();
    for (const auto& types : s->params)
        doms.insert(doms.end(), types.begin(), types.end());
    auto fun = w.mut_con(doms)->set(old->dbg_key());
    funs_.emplace(old, fun);
    if (!old->is_set()) return fun;

    auto _    = enter(old);
    auto dom  = rewrite(old->type()->dom());
    auto vars = fun->vars(doms.size());
    auto vals = DefVec();
    // The old value, of @p type, of the parameter @p p, whose new values start at `v`.
    auto value = [&, v = size_t(0)](size_t p, const Def* type) mutable -> const Def* {
        auto k   = s->params[p].size();
        auto val = w.tuple(Defs(vars).subspan(v, k));
        v += k;
        if (!s->ret || p != s->params.size() - 1) return bitcast(type, val);
        // A call of the return continuation converts its value in place; any other use goes through a wrapper.
        rets_[old->ret_var()] = val;
        if (val->type() == type) return val;
        auto wrap = w.mut_con(type->as<Pi>()->dom());
        return wrap->set(false, jump(val, wrap->vars()));
    };
    for (size_t i = 0, p = 0, n = s->groups.size(); i != n; ++i) {
        auto type = w.component(dom, vals, n, i);
        if (auto k = s->groups[i]; k == 1) {
            vals.emplace_back(value(p++, type));
        } else {
            auto parts = DefVec();
            for (size_t j = 0; j != k; ++j)
                parts.emplace_back(value(p++, w.component(type, parts, k, j)));
            vals.emplace_back(w.tuple(type, parts));
        }
    }
    map(old->var(), w.tuple(vals));
    fun->set(rewrite_filter_body(old, fun));
    return fun;
}

const Def* Abi::call(Lam* lam, Defs groups) {
    auto& w   = new_world();
    auto s    = sig(lam);
    auto fun  = c_fun(lam);
    auto args = DefVec();
    for (size_t i = 0; i != groups.size(); ++i)
        for (size_t j = 0, k = s->groups[i]; j != k; ++j)
            args.emplace_back(k == 1 ? groups[i] : groups[i]->proj(k, j));
    auto res = DefVec();
    for (size_t i = 0, n = args.size(); i != n; ++i) {
        const auto& types = s->params[i];
        if (s->ret && i == n - 1) {
            if (auto k = args[i]; k->isa<Bot>()) {
                res.emplace_back(w.bot(s->ret));
            } else if (k->type() == s->ret) {
                res.emplace_back(k);
            } else {
                auto wrap = w.mut_con(s->ret->as<Pi>()->dom());
                res.emplace_back(wrap->set(false, jump(k, wrap->vars())));
            }
        } else if (types.size() == 1) {
            res.emplace_back(bitcast(types.front(), args[i]));
        } else {
            auto val = bitcast(w.sigma(types), args[i]);
            for (size_t j = 0; j != types.size(); ++j)
                res.emplace_back(val->proj(types.size(), j));
        }
    }
    return w.app(fun, w.tuple(res));
}

void Abi::rewrite_external(Def* old) {
    if (auto lam = old->isa_mut<Lam>(); lam && sig(lam))
        c_fun(lam)->externalize();
    else
        RWPhase::rewrite_external(old);
}

const Def* Abi::rewrite_mut_Lam(Lam* old) {
    if (!sig(old)) return RWPhase::rewrite_mut_Lam(old);
    auto wrap = new_world().mut_lam(rewrite(old->type())->as<Pi>())->set(old->dbg_key());
    map(old, wrap);
    return wrap->set(false, call(old, wrap->vars()));
}

const Def* Abi::rewrite_imm_App(const App* app) {
    if (auto lam = app->callee()->isa_mut<Lam>(); lam && sig(lam))
        return call(lam, rewrite(app->args(lam->num_doms())));
    if (rets_.contains(app->callee())) return jump(rets_[app->callee()], rewrite(app->args()));
    return RWPhase::rewrite_imm_App(app);
}

} // namespace mim::plug::ll::phase
