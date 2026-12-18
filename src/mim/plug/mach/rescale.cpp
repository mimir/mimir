#include "mim/plug/mach/rescale.h"

#include <mim/plug/core/core.h>

#include "mim/plug/mach/mach.h"

namespace mim::plug::mach {

/// The operands of `a + b` and whether it doesn't wrap unsigned.
static std::tuple<const Def*, const Def*, bool> isa_add(const Def* def) {
    if (auto add = Axm::isa(core::wrap::add, def)) {
        auto [a, b] = add->args<2>();
        auto mode   = Lit::isa<core::Mode>(add->decurry()->decurry()->arg());
        return {a, b, mode && (*mode & core::Mode::nuw) == core::Mode::nuw};
    }
    return {nullptr, nullptr, false};
}

static std::optional<size_t> isa_tvar(Lam* lam, const Def* def) {
    if (auto [var, i] = Var::isa_tproj(def); var && var == lam->has_var()) return size_t(*i);
    return {};
}

static const Def* zero(const Def* c) { return c->world().lit(c->type(), 0); }

/// `x * c + d`, where `x` is zero-extended to the type of `c`.
static const Def* scale(const Def* x, const Def* c, const Def* d) {
    auto& w = x->world();
    if (x->type() != c->type()) x = w.call(core::conv::u, core::Mode::none, c->type()->as<App>()->arg(), x);
    return core::op(core::wrap::add, core::op(core::wrap::mul, x, c), d);
}

bool Rescale::scales(const Def* y, const Def* x, const Def* c, const Def* d) {
    if (y == scale(x, c, d)) return true;
    if (auto [var, j] = Var::isa_tproj(y); var)
        if (auto lam = var->binder()->isa<Lam>())
            if (auto js = fe::lookup(scaled_, lam))
                if (auto s = fe::lookup(*js, size_t(*j)); s && s->c == c && s->d == d) return isa_tvar(lam, x) == s->i;
    // A zero extension only distributes over a sum that doesn't wrap.
    if (auto [y1, t, _] = isa_add(y); y1)
        if (auto [x1, s, nuw] = isa_add(x); x1 && (nuw || x->type() == c->type()))
            return scales(t, s, c, zero(c)) && scales(y1, x1, c, d);
    return false;
}

/// `j - i * c` at the first call that passes literals for both.
static const Def* offset(const std::vector<const App*>& calls, size_t i, size_t j, const Def* c) {
    for (auto app : calls)
        if (auto x = app->targ(i), y = app->targ(j); x->isa<Lit>() && y->isa<Lit>())
            if (auto d = core::op(core::wrap::sub, y, scale(x, c, zero(c))); d->isa<Lit>()) return d;
    return zero(c);
}

static bool widens(const Def* from, const Def* to) {
    auto size = [](nat_t n) { return n == 0 ? 1_n << 64 : n; };
    auto f = Idx::isa_lit(from), t = Idx::isa_lit(to);
    return f && t && size(*f) <= size(*t);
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
                   if (Axm::isa<load>(app) || Axm::isa<store>(app)) return use.index() == 1;
                   if (Axm::isa(core::wrap::add, app)) return true;
                   // `(i * c) * k` reassociates to `i * (c * k)`.
                   if (Axm::isa(core::wrap::mul, app)) return d == zero(d) && Lit::isa(tuple->op(1 - use.index()));
                   if (auto lam = app->callee()->isa_mut<Lam>())
                       if (auto js = fe::lookup(scaled_, lam)) return js->contains(use.index());
                   return false;
               });
    });
}

bool Rescale::analyze() {
    uses_      = UseMap(old_world());
    auto& uses = uses_;
    for (auto def : uses.defs())
        if (auto lam = Lam::isa_rewritable(def); lam && lam->has_var()) {
            auto& calls = calls_[lam];
            for (auto use : uses[lam]) {
                auto app = use->isa<App>();
                if (!app || use.index() != 0 || app->num_targs() != lam->num_tvars()) {
                    calls_.erase(lam);
                    break;
                }
                calls.emplace_back(app);
            }
        }

    // Optimistically, j steps by c times the step of i at a back edge; holds() then checks every call.
    for (auto& [lam, calls] : calls_) {
        auto n = lam->num_tvars();
        for (auto app : calls)
            for (size_t j = 0; j < n; ++j)
                if (auto [y, t, _] = isa_add(app->targ(j)); y && isa_tvar(lam, y) == j && !scaled_[lam].contains(j))
                    for (size_t i = 0; i < n; ++i)
                        if (auto [x, s, _] = isa_add(app->targ(i));
                            i != j && x && isa_tvar(lam, x) == i && widens(x->type(), y->type()))
                            if (auto sl = Lit::isa<u64>(s), tl = Lit::isa<u64>(t);
                                sl && tl && *sl != 0 && *tl % *sl == 0)
                                if (auto c = *tl / *sl; c > 1 && target_.scales(c))
                                    if (auto lit = old_world().lit(y->type(), c); scales(t, s, lit, zero(lit))) {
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
    if (auto [var, j] = Var::isa_tproj(extract); var)
        if (auto lam = var->binder()->isa<Lam>())
            if (auto js = fe::lookup(scaled_, lam))
                if (auto s = fe::lookup(*js, size_t(*j)))
                    return scale(rewrite(lam->tvar(s->i)), rewrite(s->c), rewrite(s->d));
    return RWPhase::rewrite_imm_Extract(extract);
}

} // namespace mim::plug::mach
