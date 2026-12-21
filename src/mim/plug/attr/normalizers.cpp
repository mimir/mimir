#include <format>
#include <fstream>

#include <mim/driver.h>
#include <mim/plugin.h>
#include <mim/rewrite.h>
#include <mim/world.h>

#include <mim/plug/core/core.h>

#include "mim/plug/attr/attr.h"

namespace mim::plug::attr {

namespace {

const Def* isa_fact(const Def* a) {
    if (auto f = Axm::isa<fact>(a)) return f->arg();
    return nullptr;
}

/// Replaces one Def within immutables.
/// A mutable or a Var stays as it is: the plain Rewriter would copy the binder of every Var it meets.
class Replace : public Rewriter {
public:
    Replace(const Def* from, const Def* to)
        : Rewriter(to->world()) {
        map(from, to);
    }

    const Def* rewrite(const Def* def) final {
        if (def->isa_mut() || def->isa<Var>()) return def;
        return Rewriter::rewrite(def);
    }
};

} // namespace

const Def* normalize_fact(const Def* type, const Def*, const Def* cond) {
    if (auto lit = Lit::isa<bool>(cond); lit && *lit) return type->world().annex<none>();
    return nullptr;
}

const Def* normalize_all(const Def* type, const Def* callee, const Def* arg) {
    auto& w     = type->world();
    auto [a, b] = arg->projs<2>();
    auto nil    = w.annex<none>();
    if (a == nil) return b;
    if (b == nil || a == b) return a;
    if (auto fa = isa_fact(a), fb = isa_fact(b); fa && fb)
        return w.call<fact>(w.call(core::bit2::and_, core::Mode::none, Defs{fa, fb}));
    if (Def::commute(a, b)) return w.app(callee, w.tuple({b, a}));
    return nullptr;
}

const Def* normalize_on(const Def* type, const Def* callee, const Def* x) {
    auto& w = type->world();
    auto a  = callee->as<App>()->decurry()->arg();
    if (a == w.annex<none>()) return x;
    if (auto c = isa_fact(a))
        if (auto lit = Lit::isa<bool>(c); lit && !*lit) return w.bot(type);
    if (x->isa<Lit>() || x->isa<Bot>()) return x;
    if (auto inner = Axm::isa<on>(x)) {
        // A fact about the refined copy is one about the value below it.
        auto b  = inner->decurry()->decurry()->arg();
        auto rw = Replace(x, inner->arg());
        return w.call<on>(w.call<all>(Defs{rw.rewrite(a), b}), inner->arg());
    }
    if (auto tuple = x->isa<Tuple>())
        return w.tuple(DefVec(tuple->num_ops(), [&](size_t i) { return w.call<on>(a, tuple->op(i)); }));
    return nullptr;
}

const Def* normalize_knob(const Def* type, const Def* callee, const Def* alts) {
    auto app      = callee->as<App>();
    auto id       = Lit::isa<u64>(app->decurry()->arg());
    auto n        = Lit::isa<u64>(app->arg(2, 0));
    auto& driver  = type->driver();
    const auto& x = driver.args("attr");
    if (!id || !n) return nullptr;
    if (auto file = arg_value(x, "knobs")) std::ofstream(std::string(*file), std::ios::app) << *id << ' ' << *n << '\n';
    auto pick = u64(0);
    if (auto arg = driver.arg_nat("attr", std::format("k{}", *id))) pick = u64(*arg);
    if (pick >= *n) {
        driver.log().w("ignoring `-X attr:k{}={}`: the knob has {} alternatives", *id, pick, *n);
        pick = 0;
    }
    return alts->proj(nat_t(*n), nat_t(pick));
}

MIM_attr_NORMALIZER_IMPL

} // namespace mim::plug::attr
