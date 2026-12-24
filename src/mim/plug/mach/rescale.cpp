#include "mim/plug/mach/rescale.h"

#include <mim/plug/core/core.h>

#include "mim/plug/mach/mach.h"

namespace mim::plug::mach {

/// The operands of `a + b` and whether it doesn't wrap unsigned.
static std::tuple<const Def*, const Def*, bool> isa_add(const Def* def) {
    if (auto add = Axm::isa(core::wrap::add, def)) {
        auto [a, b] = add->args<2>();
        return {a, b, core::has_flag(core::wrap_mode(add), core::Mode::nuw)};
    }
    return {nullptr, nullptr, false};
}

static const Def* zero(const Def* c) { return c->world().lit(c->type(), 0); }

/// `x * c + d`, where `x` is zero-extended to the type of `c`.
static const Def* scale(const Def* x, const Def* c, const Def* d) {
    auto& w = x->world();
    if (x->type() != c->type()) x = w.call(core::conv::u, core::Mode::none, Idx::as(c->type()), x);
    return core::op(core::wrap::add, core::op(core::wrap::mul, x, c), d);
}

bool Rescale::scales(const Def* y, const Def* x, const Def* c, const Def* d) {
    // Matches only because SEO's products and sums also get the Mode::none of core::op.
    if (y == scale(x, c, d)) return true;
    if (auto [lam, s] = scaled_of(y); s && s->c == c && s->d == d) return lam->isa_tvar(x) == s->i;
    // A zero extension only distributes over a sum that doesn't wrap.
    if (auto [y1, t, _] = isa_add(y); y1)
        if (auto [x1, s, nuw] = isa_add(x); x1 && (nuw || x->type() == c->type()))
            return scales(t, s, c, zero(c)) && scales(y1, x1, c, d);
    return false;
}

/// `j - i * c` at the first call that passes literals for both.
static const Def* offset(fe::View<const App*> calls, size_t i, size_t j, const Def* c) {
    for (auto app : calls)
        if (auto x = app->targ(i), y = app->targ(j); x->isa<Lit>() && y->isa<Lit>())
            if (auto d = core::op(core::wrap::sub, y, scale(x, c, zero(c))); d->isa<Lit>()) return d;
    return zero(c);
}

static bool widens(const Def* from, const Def* to) {
    auto f = Idx::isa_lit(from), t = Idx::isa_lit(to);
    return f && t && *f <= *t;
}

/// The literal step `s` if @p app passes `tvar k + s` for @p lam's tvar `k`.
static const Def* isa_iv_step(Lam* lam, const App* app, size_t k) {
    if (auto [x, s, _] = isa_add(app->targ(k)); x && lam->isa_tvar(x) == k && Lit::isa<u64>(s)) return s;
    return nullptr;
}

/// `t / s` if it is integral.
static std::optional<u64> ratio(const Def* t, const Def* s) {
    auto tl = Lit::as<u64>(t), sl = Lit::as<u64>(s);
    if (sl != 0 && tl % sl == 0 && tl != 0) return tl / sl;
    return {};
}

std::pair<Lam*, const Rescale::Scaled*> Rescale::scaled_of(const Def* def) const {
    if (auto [var, j] = Var::isa_tproj(def); var)
        if (auto lam = var->binder()->isa<Lam>())
            if (auto js = fe::lookup(scaled_, lam))
                if (auto s = fe::lookup(*js, size_t(*j))) return {lam, s};
    return {};
}

bool Rescale::holds(Lam* lam, size_t j, Scaled s) {
    return std::ranges::all_of(calls_[lam],
                               [&](const App* app) { return scales(app->targ(j), app->targ(s.i), s.c, s.d); });
}

bool Rescale::folds(const Def* def, const Def* d) {
    return std::ranges::all_of(uses_[def], [&](Use use) {
        auto tuple = use->isa<Tuple>();
        return tuple && std::ranges::all_of(uses_[tuple], [&](Use arg) {
                   auto app = arg->isa<App>();
                   if (!app || arg.index() != 1) return false;
                   if (Axm::isa<load>(app) || Axm::isa<store>(app) || Axm::isa<mload>(app) || Axm::isa<mstore>(app))
                       return use.index() == 1;
                   if (Axm::isa(core::wrap::add, app)) return true;
                   // `(i * c) * k` reassociates to `i * (c * k)`.
                   if (Axm::isa(core::wrap::mul, app)) return Lit::isa(d) == 0 && Lit::isa(tuple->op(1 - use.index()));
                   if (auto lam = app->callee()->isa_mut<Lam>())
                       if (auto js = fe::lookup(scaled_, lam)) return js->contains(use.index());
                   return false;
               });
    });
}

bool Rescale::analyze() {
    uses_ = UseMap(old_world());
    for (auto def : uses_.defs())
        if (auto lam = Lam::isa_rewritable(def); lam && lam->has_var()) {
            auto calls = fe::Vector<const App*>();
            for (auto use : uses_[lam]) {
                auto app = use->isa<App>();
                if (!app || use.index() != 0 || app->num_targs() != lam->num_tvars()) break;
                calls.emplace_back(app);
            }
            if (calls.size() == uses_[lam].size()) calls_[lam] = std::move(calls);
        }

    // Optimistically, j steps by c times the step of i at a back edge; holds() then checks every call.
    for (auto& [lam, calls] : calls_) {
        auto n = lam->num_tvars();
        for (auto app : calls)
            for (size_t j = 0; j < n; ++j)
                if (auto t = isa_iv_step(lam, app, j); t && !scaled_[lam].contains(j))
                    for (size_t i = 0; i < n; ++i)
                        if (auto s = isa_iv_step(lam, app, i); s && i != j && widens(s->type(), t->type()))
                            // Of parameters with the same step, the first one stays.
                            if (auto c = ratio(t, s); c && (*c == 1 ? i < j : target_.scales(*c)))
                                if (auto lit = old_world().lit(t->type(), *c); scales(t, s, lit, zero(lit))) {
                                    scaled_[lam].emplace(j, Scaled{i, lit, offset(calls, i, j, lit)});
                                    break;
                                }
    }

    for (auto& [lam, js] : scaled_)
        std::erase_if(js, [&](const auto& p) { return js.contains(p.second.i); });

    for (bool todo = true; todo;) {
        todo = false;
        for (auto& [lam, js] : scaled_)
            todo |= std::erase_if(js,
                                  [&](const auto& p) {
                                      return !holds(lam, p.first, p.second) || !folds(lam->tvar(p.first), p.second.d);
                                  })
                 != 0;
    }
    uses_ = {};
    return false;
}

const Def* Rescale::rewrite_imm_Extract(const Extract* extract) {
    if (auto [lam, s] = scaled_of(extract); s) return scale(rewrite(lam->tvar(s->i)), rewrite(s->c), rewrite(s->d));
    return RWPhase::rewrite_imm_Extract(extract);
}

} // namespace mim::plug::mach
