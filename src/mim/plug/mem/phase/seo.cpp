#include "mim/plug/mem/phase/seo.h"

#include <utility>

#include <mim/lam.h>

#include "mim/plug/mem/mem.h"

namespace mim::plug::mem::phase {

/*
 * Helpers
 */

// All of them track their Vars: liveness and ⊥-site visibility depend on them.
enum {
    Proxy_SCCP_Top, // proxy(var)                        <- var reached ⊤ for propagation but still awaits GVN bundling
    Proxy_Bundle,   // proxy(lam, var1, var2, ..., varn) <- GVN congruence class
    Proxy_Sloxy,    // proxy(lam, ptr)                   <- slot invoked at lam where ptr is the slot cons's ptr var
    Proxy_Phi,      // proxy(lam_var, sloxy)             <- phi we need at lam for sloxy
    Proxy_Mulxy,    // proxy(sloxy, c, i1, ..., in)      <- virtual slot that holds sloxy's element at path i times c
};

// vars are the tvars followed by the phis.
static size_t idx_of(Defs vars, const Def* p) {
    if (auto [_, i] = Var::isa_tproj(p); i) {
        assert(vars[size_t(*i)] == p);
        return size_t(*i);
    }
    auto i = std::ranges::find(vars, p);
    assert(i != vars.end());
    return i - vars.begin();
}

static const Proxy* isa_bundle(const Def* def, Lam* lam);

void SEO::Analysis::reset() {
    Super::reset();
    if (std::exchange(restart_, false)) {
        log().d("restart: new mulxies");
        profile_count("seo.osr.restarts");
        slots_.clear();
        var2slot_.clear();
        slot2stored_.clear();
        slot2resolved_.clear();
        lam2live_.clear();
        lam2callers_.clear();
        restart();
    }
    lam2sloxy2val_.clear();
    first_.clear();
    non_mem_fvs_.clear();
    app2steps_.clear();
    wraps_.clear();
    lam2muls_.clear();
    used_mulxies_.clear();
}

/*
 * Main Analysis
 */

// SCCP

const Proxy* SEO::Analysis::mk_sccp_top(const Def* var) { return proxy(var->type(), {var}, Proxy_SCCP_Top); }

const Def* SEO::Analysis::sccp_join(Lam* lam, const Def* var, const Def* def) {
    log().d("sccp join: {} ⊔ {}", var, def);
    auto cur = lattice(var);
    if (cur == var) return var; // ⊤ is final

    // cur ⊔ ⊥ = cur, but a ⊥-site must see what var propagates.
    // As ⊥ never restarts the join, cur is at worst last round's value; a quiet round thus checks the final one.
    if (def->isa<Bot>()) {
        if (!cur) return lattice(var, def), def;
        if (auto caller = curr_mut(); caller && !Proxy::isa<Proxy_Sloxy>(cur) && !cur->in_scope(caller)) {
            log().d("cannot propagate {} → {}: invisible at ⊥-site {}", var, cur, caller);
            return pin(var), var;
        }
        return cur;
    }

    // Pin mem.M-typed vars to top: mem must stay threaded through every lam,
    // as later stages (clos conversion, ll backend) rely on each lam having its own mem var.
    if (Axm::isa<mem::M>(var->type())) return pin(var), var;

    // A site passing `var` itself (a backedge threading a loop-invariant argument through) contributes
    // nothing: the other call sites alone determine the value.
    if (def == var) return cur ? cur : var;

    // `⊥ ⊔ x` is `x`, but unusable if lam nests it.
    // A closed def can never be nested, and Def::nests allocates a fresh MutSet per call - so skip it.
    if (!def->isa<Proxy>() && !def->is_closed() && lam->nests(def)) {
        log().d("cannot propagate {} → {}: out of scope", var, def);
        return pin(var), var;
    }

    // Frozen: a ⊤ / this-lam's bundle wins and is kept across rounds (needs cur to exist).
    if (cur && Proxy::isa<Proxy_SCCP_Top>(cur)) return cur;
    if (cur && isa_bundle(cur, lam)) return cur;

    // First touch of `var` this round: restart the join here.
    // Discarding what earlier sites contributed requires a round that revisits *every* `lam` call site;
    // apply_known() taints all of lam2callers_ whenever the abstract vars change, so the next round does.
    if (auto [_, ins] = first_.emplace(var); ins) {
        log().d("first contribution; restart: {} → {}", var, def);
        lattice_force(var, def); // may descend from an earlier round's ⊤ - hence force, not lattice()
        return def;
    }

    // Every first_ insertion also writes the lattice, so past the first touch `cur` exists;
    // and it cannot be ⊤, as the `cur == var` check bailed out on entry.
    assert(cur && cur != var);
    if (cur == def) return cur;                         // def ⊔ def = def
    if (cur->isa<Bot>()) return lattice(var, def), def; // ⊥ ⊔ def = def

    log().d("cannot propagate {} → {}; cur = {}; try GVN", var, def, cur);
    auto top = mk_sccp_top(var);
    return lattice(var, top), top;
}

// GVN

static const Proxy* isa_bundle(const Def* def, Lam* lam) {
    if (auto bundle = Proxy::isa<Proxy_Bundle>(def); bundle && bundle->op(0) == lam) return bundle;
    return nullptr;
}

const Proxy* SEO::Analysis::mk_bundle(Lam* lam, const Def* var, Defs bundle_vars) {
    return proxy(var->type(), Def::cat(lam, bundle_vars), Proxy_Bundle)->set(var->dbg_key());
}

void SEO::Analysis::gvn_bundle(Lam* lam, Defs vars, Defs abstr_args, fe::Span<const Def*> abstr_vars) {
    auto n    = vars.size();
    auto idxs = fe::Vector<size_t>();

    for (size_t i = 0; i != n; ++i) {
        if (!Proxy::isa<Proxy_SCCP_Top>(abstr_vars[i])) continue;

        idxs.clear();
        idxs.emplace_back(i);
        for (size_t j = i + 1; j != n; ++j)
            if (Proxy::isa<Proxy_SCCP_Top>(abstr_vars[j]) && abstr_args[j] == abstr_args[i]) idxs.emplace_back(j);

        if (idxs.size() == 1) {
            pin(vars[i]);
            abstr_vars[i] = vars[i];
        } else {
            auto bundle = mk_bundle(lam, vars[i], DefVec(idxs, [&](size_t j) { return vars[j]; }));
            for (auto j : idxs)
                lattice(vars[j], abstr_vars[j] = bundle);
            log().d("bundle: {}", bundle);
        }
    }
}

void SEO::Analysis::gvn_split(Lam* lam, Defs vars, fe::Span<const Def*> abstr_args, fe::Span<const Def*> abstr_vars) {
    // E.g.: Say we started with `{a, b, c, d, e}` as a single bundle for all tvars of `lam`.
    // Now, we see `lam (x, y, x, y, z)`. Then we have to build:
    // a -> {a, c}
    // b -> {b, d}
    // c -> {a, c}
    // d -> {b, d}
    // e -> e      (top)
    auto split = DefVec();

    for (size_t i = 0, n = vars.size(); i != n; ++i) {
        if (auto bundle = isa_bundle(abstr_vars[i], lam)) {
            auto members = bundle->ops().subspan(1);
            assert(members.size() > 1 && "a bundle is only ever built for a congruence class");

            split.clear();
            for (auto p : members)
                if (abstr_args[idx_of(vars, p)] == abstr_args[i]) split.emplace_back(p);

            if (split.size() != members.size()) {
                // vars[i] is a member of its own bundle and trivially agrees with itself, so it is in split.
                if (split.size() == 1) {
                    pin(vars[i]);
                    abstr_vars[i] = vars[i];
                    log().d("GVN single: {}", vars[i]);
                } else {
                    auto new_bundle = mk_bundle(lam, vars[i], split);
                    log().d("GVN split: {}", new_bundle);
                    for (auto p : split) {
                        auto j = idx_of(vars, p);
                        lattice(vars[j], abstr_vars[j] = new_bundle);
                    }
                }
            }
        }
    }
}

// SSA

// lam's Var makes the phi only visible where lam's future param is.
static const Def* mk_phi(World& w, Lam* lam, const Def* sloxy) {
    return w.proxy(pointee(sloxy), {lam->var(), sloxy}, Proxy_Phi, true)->set(sloxy->dbg_key());
}

const Def* SEO::Analysis::lam2sloxy2val(Lam* lam, const Def* sloxy) {
    if (auto sloxy2val = fe::lookup(lam2sloxy2val_, lam))
        if (auto val = fe::lookup(*sloxy2val, sloxy)) return val;

    auto phi = mk_phi(world(), lam, sloxy);
    log().d("no value for sloxy {}; use phi {}", sloxy, phi);
    if (auto val = lattice(phi); val && !Proxy::isa<Proxy_SCCP_Top>(val)) return val;
    return nullptr;
}

bool SEO::Analysis::can_supply(Lam* lam, const Def* sloxy) {
    if (auto i = lam2callers_.find(lam); i != lam2callers_.end())
        for (auto caller : i->second)
            if (auto c = caller->isa_mut<Lam>(); c && !lam2sloxy2val(c, sloxy)) return false;
    return true;
}

static const Var* slot_var(const Def* ptr) { return ptr->as<Extract>()->tuple()->as<Var>(); }

/// The sloxy @p abstr_ptr points into, and the literal mem.lea indices on the way, outermost first.
static std::pair<const Proxy*, DefVec> sloxy_path(const Def* abstr_ptr) {
    auto path = DefVec();
    for (auto ptr = abstr_ptr;;) {
        if (auto sloxy = Proxy::isa<Proxy_Sloxy>(ptr)) {
            std::ranges::reverse(path);
            return {sloxy, path};
        } else if (auto lea = Axm::isa<mem::lea>(ptr)) {
            auto [base, index] = lea->args<2>();
            auto agg           = pointee(base);
            auto n             = Lit::isa(agg->arity());
            if (!index->isa<Lit>() || !n || agg->num_tprojs() != *n) return {};
            path.emplace_back(index);
            ptr = base;
        } else
            return {};
    }
}

Vars SEO::Analysis::reachable_slots(VarWorklist& todo) {
    if (var2slot_.empty()) return {};

    auto& vars = world().vars();
    auto res   = Vars();
    while (!todo.empty()) {
        auto var = todo.pop();
        if (var2slot_.contains(var)) res = vars.insert(res, var);
        if (auto abstr = lattice(var); abstr && abstr != var) todo.push(non_mem_free_vars(abstr));
        if (auto stored = fe::lookup(slot2stored_, var)) todo.push(*stored);
    }
    return res;
}

void SEO::Analysis::live(Lam* lam, Defs abstr_args) {
    auto todo = VarWorklist();
    todo.push(lam->free_vars());
    if (auto var = lam->has_var()) todo.push(var);
    for (auto arg : abstr_args)
        todo.push(arg->free_vars());

    auto& live = lam2live_[lam];
    auto grown = world().vars().merge(live, reachable_slots(todo));
    if (grown != live) live = grown, touch();
}

Vars SEO::Analysis::non_mem_free_vars(const Def* def) {
    if (def->is_closed() || isa_mem(def)) return {};
    if (auto var = def->isa<Var>()) return Vars{var};
    if (def->isa_mut()) return def->free_vars();
    if (auto res = fe::lookup(non_mem_fvs_, def)) return *res;

    auto res = Vars();
    for (auto d : def->deps())
        res = world().vars().merge(res, non_mem_free_vars(d));
    return non_mem_fvs_[def] = res;
}

void SEO::Analysis::pin_reachable_slots(const Def* abstr_callee, const Def* abstr_arg) {
    if (var2slot_.empty()) return;

    auto fvsc = non_mem_free_vars(abstr_callee);
    auto fvsa = non_mem_free_vars(abstr_arg);
    auto todo = VarWorklist();
    todo.push(world().vars().merge(fvsc, fvsa));
    for (auto var : reachable_slots(todo))
        if (auto slot = var2slot_[var]; !is_top(slot)) {
            log().d("slot var {} reaches a direct-style call", var);
            pin_slot(slot);
        }
}

/// Does a value of @p type hold a continuation or function?
static bool holds_cn(const Def* type) {
    if (auto sigma = type->isa<Sigma>()) return sigma->isa_mut() || std::ranges::any_of(sigma->ops(), holds_cn);
    if (auto arr = type->isa<Arr>()) return holds_cn(arr->body());
    return Pi::isa_cn(type);
}

void SEO::Analysis::pin_captured(const Def* abstr, bool loads) {
    auto pinned = [this](const Var* var) { return is_top(var2slot_[var]); };
    if (!holds_cn(abstr->type()) || std::ranges::all_of(var2slot_ | std::views::keys, pinned)) return;

    auto bound  = Vars();
    auto before = DefVec(); // what ran before the Lams, unless it turns out to be in one of them
    auto todo   = fe::DFSWorklist<DefSet>{abstr};
    while (!todo.empty()) {
        while (!todo.empty()) {
            auto def = todo.pop();
            if (def->is_closed()) continue;
            if (auto sloxy = Proxy::isa<Proxy_Sloxy>(def)) {
                if (auto var = slot_var(sloxy->op(1)); !bound.contains(var) && !pinned(var)) {
                    log().d("slot var {} is captured by the escaping {}", var, abstr);
                    pin_slot(var2slot_[var]);
                }
            } else if (auto val = lattice(def); val && val != def) {
                todo.push(val);
            } else if (auto mut = def->isa_mut()) {
                if (auto var = mut->has_var()) bound = world().vars().insert(bound, var);
                todo.push(mut->ops());
            } else if (auto [var, i] = Var::isa_tproj(def); var) {
                auto lam = var->binder()->isa_mut<Lam>();
                if (loads && lam && lam->ret_pi() && (!i || *i == lam->num_tvars() - 1) && !bound.contains(var))
                    if (retains_.emplace(lam).second)
                        for (auto caller : lam2callers_[lam])
                            taint(caller), touch();
            } else if (auto app = def->isa<App>(); app && op_mem(app) && !app->has_free_vars_in(bound)) {
                before.emplace_back(app);
            } else if (auto load = Axm::isa<mem::load>(def); load && !loads && sloxy_path(rewrite(load->arg())).first) {
                todo.push(op_mem(load));
            } else {
                todo.push(def->ops());
            }
        }
        std::erase_if(before, [&](const Def* def) {
            auto inside = def->has_free_vars_in(bound);
            if (inside) todo.push(def->ops());
            return inside;
        });
    }
}

void SEO::Analysis::pin_slot(const App* slot) {
    auto [_, ret_lam, __, ptr] = split_slot(slot);
    pin(slot);
    pin(ptr);
    // Once slot is ⊤, known_edge no longer refreshes the whole var, whose stale sloxy would resurface via ptr.
    pin(ret_lam->var());
    if (auto i = slot2resolved_.find(ret_lam->has_var()); i != slot2resolved_.end())
        for (auto concr : i->second)
            lattice_erase(concr);
}

void SEO::Analysis::resolve(const Def* sloxy, const Def* concr, const Def* abstr) {
    lattice(concr, abstr);
    slot2resolved_[slot_var(sloxy->op(1))].emplace(concr);
}

void SEO::Analysis::propagate_phis(Lam* lam, DefVec& phis, DefVec& abstr_args) {
    auto propagate = [&](const Def* sloxy) {
        if (auto value = sloxy2val(sloxy)) {
            auto phi = mk_phi(world(), lam, sloxy);
            phis.emplace_back(phi);
            abstr_args.emplace_back(value);
            log().d("propagate phi {} for sloxy {} with value {}", phi, sloxy, value);
        } else {
            log().d("no value for sloxy {}", sloxy);
        }
    };

    const auto& live = lam2live_[lam];
    for (auto ptr : slots()) {
        if (!live.contains(slot_var(ptr))) {
            profile_count("seo.phis.dead");
        } else if (auto sloxy = Proxy::isa<Proxy_Sloxy>(rewrite(ptr))) {
            propagate(sloxy);
            if (auto mulxies = fe::lookup(sloxy2mulxies_, sloxy))
                for (auto mulxy : *mulxies)
                    propagate(mulxy);
        }
    }
}

// OSR

// Indexed by SEO::Op.
static constexpr std::array nat_ops{core::nat::add, core::nat::sub, core::nat::mul};
static constexpr std::array wrap_ops{core::wrap::add, core::wrap::sub, core::wrap::mul};

/// Matches `x op y` for core.nat and core.wrap; yields null operands if @p def is neither.
static std::tuple<SEO::Op, const Def*, const Def*> isa_op(const Def* def) {
    auto match = [](auto op, const auto& ids) -> std::tuple<SEO::Op, const Def*, const Def*> {
        if (op)
            if (auto i = std::ranges::find(ids, op.id()); i != ids.end()) {
                auto [a, b] = op->template args<2>();
                return {SEO::Op(i - ids.begin()), a, b};
            }
        return {SEO::Op::add, nullptr, nullptr};
    };
    if (auto wrap = Axm::isa<core::wrap>(def)) return match(wrap, wrap_ops);
    return match(Axm::isa<core::nat>(def), nat_ops);
}

/// The operand of a `core.conv` between literal sizes, its kind, and whether it commutes with its arithmetic.
/// It does iff the destination size divides the source size, as a `core.conv` reduces modulo the destination size.
static std::tuple<const Def*, core::conv, bool> isa_conv(const Def* def) {
    if (auto conv = Axm::isa<core::conv>(def))
        if (auto d = Idx::isa_lit(def->type()), s = Idx::isa_lit(conv->arg()->type()); d && s)
            return {conv->arg(), conv.id(), *d != 0 && *s % *d == 0};
    return {nullptr, core::conv::u, false};
}

/// The steps a widening @p id needs, as only these don't wrap in the source size.
static core::Mode no_wrap(core::conv id) { return id == core::conv::u ? core::Mode::nuw : core::Mode::nsw; }

static const Def* mk_conv(core::conv id, const Def* type, const Def* t) {
    return t->world().call(id, core::Mode::none, Idx::as(type), t);
}

static const Def* mk_op(SEO::Op o, const Def* a, const Def* b) {
    auto i = std::to_underlying(o);
    return a->type()->isa<Nat>() ? core::op(nat_ops[i], a, b) : core::op(wrap_ops[i], a, b);
}

static bool depends(Lam* lam, const Def* def) {
    auto var = lam->has_var();
    return (var && def->has_free_var(var)) || lam->nests(def);
}

/// The innermost rewritable Lam whose var @p x mentions.
static Lam* innermost(const Def* x) {
    Lam* res = nullptr;
    for (auto var : x->free_vars())
        if (auto lam = Lam::isa_rewritable(var->binder()); lam && !lam->is_dependent())
            if (!res || res->nests(lam)) res = lam;
    return res;
}

/// Is @p x affine in @p lam's tvars, each of which satisfies `ok(i, mode)`?
/// `mode` asks for steps that don't wrap, as a widening conversion of the tvar doesn't wrap along.
static bool is_affine(Lam* lam, const Def* x, auto ok) {
    if (auto i = lam->isa_tvar(x)) return ok(*i, core::Mode::none);
    if (!depends(lam, x)) return true;
    if (auto [x1, id, hom] = isa_conv(x); x1) {
        if (hom) return is_affine(lam, x1, ok);
        auto i = lam->isa_tvar(x1);
        return i && ok(*i, no_wrap(id));
    }
    if (auto [op, a, b] = isa_op(x); a) {
        if (op == SEO::Op::mul)
            return (!depends(lam, a) && is_affine(lam, b, ok)) || (!depends(lam, b) && is_affine(lam, a, ok));
        if (op == SEO::Op::sub && x->type()->isa<Nat>()) return false; // saturates
        return is_affine(lam, a, ok) && is_affine(lam, b, ok);
    }
    return false;
}

static bool has_proxy(const Def* def) {
    return RWPhase::mentions(def, [](const Def* d) { return d->isa<Proxy>(); });
}

/// Can every site in @p lam's scope use @p t, and does it stay the same while @p lam loops?
static bool is_invariant(Lam* lam, const Def* t) { return t->in_scope(lam) && !depends(lam, t) && !has_proxy(t); }

static std::optional<SEO::Step> isa_step(Lam* lam, const Def* var, const Def* abstr) {
    if (abstr == var) return SEO::Step{SEO::Op::add, nullptr, core::Mode::nsuw};
    if (auto [op, x, y] = isa_op(abstr); x && op != SEO::Op::mul) {
        auto mode = core::Mode::none;
        if (Axm::isa<core::wrap>(abstr))
            if (auto m = Lit::isa<core::Mode>(core::wrap_mode(abstr))) mode = *m & core::Mode::nsuw;
        if (x == var && is_invariant(lam, y)) return SEO::Step{op, y, mode};
        if (op == SEO::Op::add && y == var && is_invariant(lam, x)) return SEO::Step{op, x, mode};
    }
    return {};
}

void SEO::Analysis::record_mul(const Def* x, const Def* c) {
    if (auto lam = innermost(x);
        lam && !depends(lam, c) && is_affine(lam, x, [](size_t, core::Mode) { return true; })) {
        auto& muls = lam2muls_[lam];
        if (auto mul = Mul{x, c}; std::ranges::find(muls, mul) == muls.end()) muls.emplace_back(mul);
    }
}

static const Def* elem(const Def* agg, Defs path) {
    auto& w = agg->world();
    return path.empty() ? agg : w.extract(agg, w.tuple(path));
}

const Def* SEO::Analysis::mul_of(const Proxy* mulxy, const Def* x) {
    auto sloxy = mulxy->op(0), c = mulxy->op(1);
    auto path = mulxy->ops().subspan(2);
    if (x->is_closed()) return mk_op(Op::mul, x, c);

    auto agg = x;
    while (auto extract = agg->isa<Extract>())
        agg = extract->tuple();
    auto phi = Proxy::isa<Proxy_Phi>(agg);
    if (auto bundle = Proxy::isa<Proxy_Bundle>(agg))
        for (auto member : bundle->ops().subspan(1))
            if (auto p = Proxy::isa<Proxy_Phi>(member); p && p->op(1) == sloxy) phi = p;
    if (phi && phi->op(1) == sloxy) {
        if (elem(agg, path) != x) return nullptr;
        auto mul_phi = world().proxy(pointee(mulxy), {phi->op(0), mulxy}, Proxy_Phi, true);
        if (auto val = lattice(mul_phi); val && !Proxy::isa<Proxy_SCCP_Top>(val)) return val;
        return nullptr;
    }

    // `(y op t) * c = y * c op t * c` - also for a saturating core.nat.sub, as c is no negative Nat.
    if (auto [op, y, t] = isa_op(x); y) {
        if (op == Op::mul) return nullptr;
        if (op == Op::add && y->is_closed()) std::swap(y, t);
        auto y_mul = mul_of(mulxy, y);
        if (!y_mul && op == Op::add) std::swap(y, t), y_mul = mul_of(mulxy, y);
        if (y_mul) return mk_op(op, y_mul, mk_op(Op::mul, t, c));
    }
    return nullptr;
}

const Def* SEO::Analysis::load_mul(const App* mul, const Def* x, const Def* c) {
    if (auto extract = x->isa<Extract>())
        if (auto load = Axm::isa<mem::load>(extract->tuple()); load && load->projs<2>()[1] == x)
            if (auto [sloxy, path] = sloxy_path(rewrite(load->arg())); sloxy) {
                // c must stay the same while the slot lives.
                auto abstr_c = rewrite(c);
                if (has_proxy(abstr_c) || !abstr_c->in_scope(sloxy->op(0)->isa_mut())) return nullptr;

                auto ptr_type = load->arg()->type();
                auto mulxy    = world().proxy(ptr_type, Def::cat({sloxy, abstr_c}, path), Proxy_Mulxy, true);
                if (dead_mulxies_.contains(mulxy)) return nullptr;
                mulxy->set(mul->dbg_key());
                used_mulxies_.emplace(mulxy);
                auto& mulxies = sloxy2mulxies_[sloxy];
                if (std::ranges::find(mulxies, mulxy) == mulxies.end()) {
                    log().d("new mulxy {}", mulxy);
                    mulxies.emplace_back(mulxy);
                    restart_ = true;
                    touch();
                }
                if (auto prod = mul_of(mulxy, rewrite(x))) {
                    log().d("load mul: {} → {}", mul, prod);
                    resolve(sloxy, mul, prod);
                    return prod;
                }
            }
    return nullptr;
}

const Def* SEO::Analysis::apply_known(const App* site, Lam* known, DefVec abstr_targs) {
    assert(abstr_targs.size() == known->num_tvars());
    log().d("known edge: {} → {}", curr_mut(), known);
    if (auto mut = curr_mut()) lam2callers_[known].emplace(mut);
    rewrite(known); // enqueue so its body is drained this round; a no-op if already scheduled

    auto v   = version();
    auto res = known_edge(site, known, std::move(abstr_targs));

    // Something about known's abstract vars/phis changed: the next round must re-join them from *all* call
    // sites - sccp_join's first_-restart discards any unvisited site's contribution, so re-visiting only the
    // writer would be unsound in a sparse round (e.g. it would constant-fold a loop's backedge forever).
    if (version() != v)
        for (auto caller : lam2callers_[known])
            taint(caller);

    return res;
}

DefVec SEO::Analysis::join_args(const App* site, Lam* known, DefVec& abstr_targs) {
    auto n = abstr_targs.size();
    // Strips EtaConv's per-occurrence wrappers so that call sites passing the same continuation still agree.
    for (auto& arg : abstr_targs)
        if (auto f = Lam::eta_reduce(arg)) profile_count("seo.eta.canonicalized"), arg = f;

    // The phis follow the tvars in all_vars and their values the args in abstr_targs until the resize below.
    auto all_vars = known->tvars();
    live(known, abstr_targs);
    propagate_phis(known, all_vars, abstr_targs);

    auto all_abstr_vars = DefVec(all_vars.size());
    for (size_t i = 0, e = all_vars.size(); i != e; ++i)
        all_abstr_vars[i] = sccp_join(known, all_vars[i], abstr_targs[i]);

    gvn_bundle(known, all_vars, abstr_targs, all_abstr_vars);
    gvn_split(known, all_vars, abstr_targs, all_abstr_vars);

    for (size_t i = 0; i != n; ++i)
        if (all_abstr_vars[i] == all_vars[i])
            if (auto step = isa_step(known, all_vars[i], abstr_targs[i])) {
                auto& steps = app2steps_[site];
                steps.resize(n);
                steps[i] = step;
                if (step->t) wraps_[all_vars[i]] |= ~step->mode & core::Mode::nsuw;
            }

    for (size_t i = n, e = all_vars.size(); i != e; ++i) {
        lattice(all_vars[i], all_abstr_vars[i]);
        if (all_abstr_vars[i] != abstr_targs[i]) pin_captured(abstr_targs[i], true);
    }

    abstr_targs.resize(n);
    all_abstr_vars.resize(n);
    return all_abstr_vars;
}

const Def* SEO::Analysis::rewrite_imm_App(const App* app) {
    if (auto slot = Axm::isa<mem::slot>(app)) {
        if (!is_top(slot)) {
            if (auto [mem, ret_lam, _, ptr] = split_slot(slot); ret_lam) {
                auto abstr_mem = rewrite(mem);
                auto sloxy     = proxy(ptr->type(), {curr_mut(), ptr}, Proxy_Sloxy)->set(slot->dbg_key());
                slots_.emplace(ptr);
                var2slot_[ret_lam->has_var()] = slot;
                log().d("slot {} → sloxy {}", ptr, sloxy);
                // The slot is ptr's *defining* site: mark first_ so the ⊥ joined below cannot restart it away.
                fe::assert_emplace(first_, ptr);
                lattice(ptr, sloxy);
                sloxy2val(sloxy, world().bot(pointee(sloxy))); // a load before any store yields undef
                if (auto mulxies = fe::lookup(sloxy2mulxies_, sloxy))
                    for (auto mulxy : *mulxies)
                        sloxy2val(mulxy, world().bot(pointee(mulxy)));
                // Treat the slot jump like an app of `ret_lam` so mem and existing phis flow across the edge.
                // The ptr var is defined *by* the slot, so pass ⊥ (not the sloxy) as its abstract argument:
                // this keeps the sloxy out of the abstract body, so it only survives if an unresolved
                // load/store actually references it - `lattice(ptr, sloxy)` above still drives that resolution.
                return apply_known(app, ret_lam, {abstr_mem, world().bot(ptr->type())});
            }
        }
    } else if (auto store = Axm::isa<mem::store>(app)) {
        auto [ptr, val] = store->args<2>();
        auto abstr_mem  = rewrite(op_mem(store));
        auto abstr_ptr  = rewrite(ptr);
        auto abstr_val  = rewrite(val);

        if (auto [sloxy, path] = sloxy_path(abstr_ptr); sloxy) {
            if (auto agg = path.empty() ? abstr_val : sloxy2val(sloxy)) {
                auto& stored = slot2stored_[slot_var(sloxy->op(1))];
                if (auto grown = world().vars().merge(stored, non_mem_free_vars(abstr_val)); grown != stored)
                    stored = grown, touch();
                if (!path.empty()) resolve(sloxy, ptr, abstr_ptr); // lets the rewrite recognize a promoted lea
                auto old_agg = sloxy2val(sloxy);
                auto new_agg = path.empty() ? abstr_val : world().insert(agg, world().tuple(path), abstr_val);
                if (auto mulxies = fe::lookup(sloxy2mulxies_, sloxy))
                    for (auto mulxy : *mulxies) {
                        auto mulxy_path = mulxy->ops().subspan(2);
                        auto new_elem   = elem(new_agg, mulxy_path);
                        if (old_agg && elem(old_agg, mulxy_path) == new_elem) continue;
                        auto prod = mul_of(mulxy->as<Proxy>(), new_elem);
                        sloxy2val(mulxy, prod ? prod : mk_op(Op::mul, new_elem, mulxy->op(1)));
                    }
                sloxy2val(sloxy, new_agg);
                log().d("store: {} ← {}", abstr_ptr, abstr_val);
                return abstr_mem;
            }
        }
        log().d("unresolved store: {} ← {}", abstr_ptr, abstr_val);
        pin_captured(abstr_val, true);
    } else if (auto load = Axm::isa<mem::load>(app)) {
        auto ptr       = load->arg();
        auto [_, val]  = load->projs<2>();
        auto abstr_mem = rewrite(op_mem(load));
        auto abstr_ptr = rewrite(ptr);

        if (auto [sloxy, path] = sloxy_path(abstr_ptr); sloxy) {
            if (auto agg = sloxy2val(sloxy)) {
                auto abstr_val = elem(agg, path);
                log().d("load: {} → {}", abstr_ptr, abstr_val);
                if (!path.empty()) resolve(sloxy, ptr, abstr_ptr);
                resolve(sloxy, val, abstr_val);
                return world().tuple({abstr_mem, abstr_val});
            }
            log().d("load of unknown value: {}", sloxy);
        } else {
            log().d("load from unknown ptr: {}", abstr_ptr);
        }
    } else {
        if (auto [op, a, b] = isa_op(app); a && op == Op::mul) {
            if (auto prod = load_mul(app, a, b)) return prod;
            if (auto prod = load_mul(app, b, a)) return prod;
            record_mul(a, b), record_mul(b, a);
        }
        auto abstr_callee = rewrite(app->callee());
        auto abstr_arg    = rewrite(app->arg());
        // A direct-style call's effects bypass the continuation the per-Lam store state follows.
        if (has_mem_ty(app->type())) pin_reachable_slots(abstr_callee, abstr_arg);
        if (auto known = Lam::isa_rewritable(abstr_callee)) {
            auto n = known->num_tvars();
            return apply_known(app, known, abstr_arg->projs(n));
        }
    }

    // Rewrite the arg before the callee; see Rewriter::rewrite_imm_App.
    auto new_arg    = rewrite(app->arg());
    auto new_callee = rewrite(app->callee());
    return abstract_app(new_callee, new_arg);
}

void SEO::Analysis::leave() {
    if (auto src = curr_mut()->isa<Lam>(); src && src->is_set()) {
        auto phi_dsts       = fe::Vector<Lam*>();
        auto phi_vars       = DefVec();
        auto phi_abstr_args = DefVec();

        auto propagate_unknowns = [this, &phi_dsts, &phi_vars, &phi_abstr_args, src](const Def* abstr) {
            for (auto mut : abstr->local_muts())
                if (auto dst = mut->isa<Lam>(); dst && dst->is_open()) {
                    log().d("unknown edge: {} → {}", src, dst);
                    live(dst, {});
                    propagate_phis(dst, phi_vars, phi_abstr_args);
                    phi_dsts.resize(phi_vars.size(), dst);
                }
        };

        auto abstr = rewrite(src->body());
        if (auto app = abstr->isa<App>()) {
            auto known = Lam::isa_rewritable(app->callee());
            auto n     = app->num_targs();
            for (size_t i = 0; i != n; ++i) {
                if (known && !needs_targ(known, i)) continue;
                auto is_ret = i == n - 1 && Pi::isa_returning(app->callee_type());
                if (!is_ret || (known && retains_.contains(known))) pin_captured(app->targ(i), true);
                // The unknown edge below hands the return continuation what the slots hold before the call.
                if (is_ret) pin_captured(app->callee(), false);
            }
            if (!app->callee()->isa<Lam>()) propagate_unknowns(app->callee());
            propagate_unknowns(app->arg());
        }

        // Several unknown edges may reach the same phi in one round.
        for (size_t i = 0, e = phi_vars.size(); i != e; ++i)
            sccp_join(phi_dsts[i], phi_vars[i], phi_abstr_args[i]);
    }
}

/*
 * Post-Analysis:
 * Finds sloxies that are still present + unknown lambdas
 */

static bool keep(Lam* lam, const Def* old_var, const Def* abstr) {
    if (!abstr) return true;                            // no info -> keep
    if (old_var == abstr) return true;                  // ⊤       -> keep
    if (abstr->isa<Bot>()) return false;                // ⊥       -> nuke
    if (Proxy::isa<Proxy_SCCP_Top>(abstr)) return true; // pending ⊤: nothing was propagated -> keep
    if (auto bundle = isa_bundle(abstr, lam)) return bundle->op(1) == old_var; // use first in GVN bundle
    return false;                                                              // propagated value -> nuke
}

void SEO::Analysis::finalize() {
    find_unknowns();

    // An unknown Lam keeps its signature and thus takes no phi.
    for (auto lam : unknowns())
        for (auto ptr : slots())
            if (auto sloxy = lattice(ptr); Proxy::isa<Proxy_Sloxy>(sloxy) && lam2live_[lam].contains(slot_var(ptr)))
                if (auto phi = mk_phi(world(), lam, sloxy); lattice(phi) && keep(lam, phi, lattice(phi))) {
                    log().d("unknown {} needs {}; pinning slot {} to ⊤", lam, phi, ptr);
                    pin_slot(var2slot_[slot_var(ptr)]);
                }

    // A mulxy no mul reads anymore - e.g. as its abstract c has changed - would only thread dead phis.
    // A pinned slot threads no phis, so its mulxies are inert.
    for (auto& [sloxy, mulxies] : sloxy2mulxies_) {
        if (lattice(sloxy->op(1)) != sloxy) continue;
        auto dead
            = std::ranges::remove_if(mulxies, [this](const Def* mulxy) { return !used_mulxies_.contains(mulxy); });
        for (auto mulxy : dead) {
            log().d("dead mulxy {}", mulxy);
            dead_mulxies_.emplace(mulxy);
            restart_ = true;
            touch();
        }
        mulxies.erase(dead.begin(), dead.end());
    }
}

std::pair<Lam*, DefVec> SEO::Analysis::known_call(const App* app) {
    // The slot jump applies its continuation; the ptr var has no argument - the slot itself defines it.
    if (auto slot = Axm::isa<mem::slot>(app))
        if (auto [mem, ret_lam, _, __] = split_slot(slot); ret_lam) return {ret_lam, {mem, nullptr}};
    return Super::known_call(app);
}

bool SEO::Analysis::needs_targ(Lam* lam, size_t i) {
    auto var = lam->tvar(i);
    return keep(lam, var, lattice(var));
}

void SEO::Analysis::reach(const Proxy* proxy) {
    if (proxy->tag() == Proxy_Sloxy) {
        auto slot = var2slot_[slot_var(proxy->op(1))];
        log().d("sloxy {} survived; pinning slot {} to ⊤", proxy, slot);
        pin_slot(slot);
    }
}

/*
 * Transformation:
 * Apply analysis info to code
 */

const Def* SEO::isa_promoted(const Def* old_ptr) const {
    if (auto abstr = lattice(old_ptr))
        if (auto [sloxy, _] = sloxy_path(abstr); sloxy && lattice(sloxy->op(1)) == sloxy) return sloxy;
    return nullptr;
}

bool SEO::analyze() {
    if (Super::analyze()) return true;

    for (auto ptr : analysis_.slots())
        if (auto sloxy = isa_promoted(ptr)) {
            sloxies_.emplace_back(sloxy);
            if (auto mulxies = analysis_.mulxies(sloxy))
                sloxies_.insert(sloxies_.end(), mulxies->begin(), mulxies->end());
        }
    return false;
}

const SEO::Sig& SEO::sig_of(Lam* old_lam) {
    auto [i, ins] = lam2sig_.emplace(old_lam, Sig());
    auto& sig     = i->second;
    if (!ins) return sig;

    auto var = old_lam->has_var();

    sig.sieve = Sieve(old_lam->tvars(), [this, old_lam](const Def* var) { return keep(old_lam, var, lattice(var)); });

    for (auto sloxy : sloxies_) {
        auto phi = mk_phi(old_world(), old_lam, sloxy);
        if (var && phi->type()->has_free_var(var)) continue; // not expressible in old_lam's signature
        auto val = lattice(phi);
        if (!val || Proxy::isa<Proxy_SCCP_Top>(val)) continue;
        // build_args() needs an argument at *every* call site; else the slot has to survive.
        if (analysis_.can_supply(old_lam, sloxy)) sig.phis.emplace_back(sloxy, phi, val);
    }

    sig.sieve.cat(sig.phis.size(), [old_lam, &sig](size_t i) {
        auto [_, phi, val] = sig.phis[i];
        return keep(old_lam, phi, val);
    });

    if (auto muls = analysis_.muls(old_lam); muls && !analysis_.unknowns().contains(old_lam))
        for (auto mul : *muls)
            if (is_affine(old_lam, mul.x,
                          [&](size_t i, core::Mode mode) { return analysis_.is_iv(old_lam->tvar(i), mode); }))
                sig.muls.emplace_back(mul);
    sig.sieve.cat(sig.muls.size(), [](size_t) { return true; });
    if (Pi::isa_returning(old_lam->type()))
        if (auto i = sig.sieve[old_lam->num_tvars() - 1]; i != Sieve::Gone) sig.ret = i;

    // A new signature is needed iff some var is dropped/propagated/merged or some phi/mul has to be threaded in -
    // except for an unknown lam, which is used as a value somewhere and hence must keep its signature as is.
    sig.todo = !sig.sieve.all() && !analysis_.unknowns().contains(old_lam);

    return sig;
}

const Def* SEO::rewrite_imm_App(const App* old_app) {
    if (auto slot = Axm::isa<mem::slot>(old_app)) {
        auto [mem, ret_lam, _, ptr] = split_slot(slot);
        if (!ret_lam) return Super::rewrite_imm_App(old_app);

        if (isa_promoted(ptr)) {
            // The slot was promoted away: jump straight to the (rebuilt) continuation, dropping the ptr var.
            profile_count("seo.slots.eliminated");
            assert(!analysis_.unknowns().contains(ret_lam)); // promoted -> ret_lam was never reached as a value
            auto new_lam  = build_lam(ret_lam);
            auto new_args = build_args(old_app, ret_lam, {mem, ptr});
            return map(old_app, new_world().app(new_lam, new_args));
        }

        // The slot survives: keep the allocation, forwarding the continuation.
        auto [T, a]      = slot->decurry()->args<2>();
        auto new_mem     = rewrite(mem);
        auto new_ret_lam = rewrite(ret_lam)->as_mut<Lam>();
        return map(old_app, new_world().call<mem::slot>(Defs{rewrite(T), rewrite(a)}, Defs{new_mem, new_ret_lam}));
    } else if (auto store = Axm::isa<mem::store>(old_app)) {
        if (isa_promoted(store->arg(2, 0))) return rewrite(op_mem(store));
    } else if (auto load = Axm::isa<mem::load>(old_app)) {
        auto [res_mem, res_val] = load->projs<2>();
        if (auto sloxy = isa_promoted(load->arg())) {
            auto abstr_val = abstracted(res_val);
            assert(abstr_val && "a promoted slot implies every load from it resolved");
            log().d("load from {} resolved to {}", sloxy, abstr_val);
            auto new_mem = rewrite(op_mem(load));
            return new_world().tuple({new_mem, rewrite(abstr_val)});
        }
    } else {
        if (auto [op, a, b] = isa_op(old_app); a && op == Op::mul) {
            if (auto prod = abstracted(old_app)) return map(old_app, rewrite(prod));
            if (auto j = reduced(a, b)) return j;
            if (auto j = reduced(b, a)) return j;
        }

        auto old_lam = old_app->callee()->isa_mut<Lam>();
        if (!old_lam) {
            // The callee may fold to a rebuilt lam in the new world only,
            // e.g. a branch `(f, t)#cond` whose cond becomes constant after GVN merged vars.
            if (auto new_lam = rewrite(old_app->callee())->isa_mut<Lam>())
                if (auto ol = fe::lookup(lam_old2new_.right(), new_lam)) old_lam = ol;
        }

        if (old_lam) {
            log().d("in {}: app of {}", curr_mut(), old_lam);

            if (sig_of(old_lam).todo) {
                log().d("needs seo: {}", old_lam);
                auto new_lam  = build_lam(old_lam);
                auto new_args = build_args(old_app, old_lam, old_app->targs());
                return map(old_app, new_world().app(new_lam, new_args));
            }
        }
    }

    return Super::rewrite_imm_App(old_app);
}

const Def* SEO::rewrite_mut_Lam(Lam* old_lam) {
    // A lam that gets a new signature must never be rebuilt generically:
    // otherwise two new versions of old_lam exist and their (hash-consed, cached) body defs
    // reference whichever version was rewritten first - leaving free vars in the other one.
    if (sig_of(old_lam).todo) return build_lam(old_lam);
    return Super::rewrite_mut_Lam(old_lam);
}

const Def* SEO::rewrite_imm_Var(const Var* var) {
    // The generic Var rewrite fabricates var(new_binder) - the wrong arity for a signature build_lam()
    // narrowed. Reachable before build_lam() maps the whole var, e.g. from rewriting a propagated value.
    if (auto old_lam = var->binder()->isa_mut<Lam>())
        if (sig_of(old_lam).todo) return var_of(old_lam);
    return Super::rewrite_imm_Var(var);
}

const Def* SEO::var_of(Lam* old_lam) {
    auto new_lam    = build_lam(old_lam);
    const auto& sig = sig_of(old_lam);
    size_t n        = old_lam->num_tvars();
    auto elems      = DefVec(n);

    for (size_t i = 0; i != n; ++i)
        if (auto j = sig.sieve[i]; j != Sieve::Gone)
            elems[i] = new_lam->var(sig.sieve.num_new(), sig.pos(j));
        else if (auto abstr = lattice(old_lam->tvar(i)); sloxy_path(abstr).first)
            elems[i] = new_world().bot(rewrite(old_lam->tdom(i))); // a promoted slot carries no value
        else
            elems[i] = rewrite(abstr); // SCCP propagate

    return new_world().tuple(elems);
}

Lam* SEO::build_lam(Lam* old_lam) {
    assert(!old_lam->is_dependent() && "known_edge pins a dependent signature to \u22a4");
    if (auto memo = fe::lookup(lam_old2new_.left(), old_lam)) return memo;

    log().d("build new lam for {}", old_lam);
    invalidate();
    const auto& sig = sig_of(old_lam);
    size_t n        = old_lam->num_tvars();
    auto new_doms   = DefVec();

    for (size_t i = 0; i != n; ++i)
        if (sig.sieve[i] != Sieve::Gone)
            new_doms.emplace_back(rewrite(old_lam->tdom(i)));
        else if (auto abstr = lattice(old_lam->tvar(i)); isa_bundle(abstr, old_lam))
            profile_count("seo.gvn.vars_merged");
        else if (!sloxy_path(abstr).first)
            profile_count("seo.sccp.vars_eliminated");
    for (size_t i = 0, e = sig.phis.size(); i != e; ++i)
        if (sig.sieve.cat(i) != Sieve::Gone) new_doms.emplace_back(rewrite(sig.phis[i].phi->type()));
    for (auto mul : sig.muls)
        new_doms.emplace_back(rewrite(mul.x->type()));

    auto new_lam = new_world().mut_lam(sig.order(new_doms), rewrite(old_lam->codom()))->set(old_lam->dbg_key());
    lam_old2new_.insert(old_lam, new_lam);

    // Map all *kept* vars/phis before rewriting any propagated value below: that rewrite may recursively
    // re-enter old_lam and must be able to resolve them - see var_of().
    for (size_t i = 0; i != n; ++i)
        if (auto j = sig.sieve[i]; j != Sieve::Gone) {
            auto old_var = old_lam->tvar(i);
            auto v       = new_lam->var(sig.sieve.num_new(), sig.pos(j))->set(old_var->dbg_key());
            map(old_var, v);
            if (auto bundle = isa_bundle(lattice(old_var), old_lam)) map(bundle, v); // GVN bundle
        }

    for (size_t i = 0, e = sig.phis.size(); i != e; ++i)
        if (auto j = sig.sieve.cat(i); j != Sieve::Gone) {
            const auto& p = sig.phis[i];
            auto v        = new_lam->var(sig.sieve.num_new(), sig.pos(j));
            profile_count("phis.materialized");
            log().d("map phi {} → {}", p.phi, v);
            map(p.phi, v);
            if (p.val != p.phi) map(p.val, v); // phi is part of a GVN bundle
        }

    // Map the whole var *before* rewriting a dropped phi's value below: such a value may project a *dropped*
    // var of old_lam (e.g. its now-removed empty closure env), which only the whole var resolves.
    map(old_lam->var(), var_of(old_lam));

    for (size_t i = 0, e = sig.phis.size(); i != e; ++i)
        if (sig.sieve.cat(i) == Sieve::Gone) {
            const auto& p = sig.phis[i];
            log().d("map phi {} → its propagated value {}", p.phi, p.val);
            map(p.phi, rewrite(p.val));
        }

    auto _ = enter(old_lam);
    new_lam->set(rewrite_filter_body(old_lam, new_lam));
    return new_lam;
}

DefVec SEO::build_args(const App* old_app, Lam* old_lam, Defs old_targs) {
    const auto& sig = sig_of(old_lam);
    size_t n        = old_lam->num_tvars();
    assert(old_targs.size() == n);
    auto new_args = DefVec();

    for (size_t i = 0; i != n; ++i)
        if (sig.sieve[i] != Sieve::Gone) new_args.emplace_back(rewrite(old_targs[i]));

    for (size_t i = 0, e = sig.phis.size(); i != e; ++i)
        if (sig.sieve.cat(i) != Sieve::Gone) {
            auto sloxy = sig.phis[i].sloxy;
            auto arg   = analysis_.lam2sloxy2val(curr_mut<Lam>(), sloxy);
            assert(arg);
            log().d("wire up phi argument {} for sloxy {}", arg, sloxy);
            new_args.emplace_back(rewrite(arg));
        }

    auto steps = analysis_.steps(old_app);
    for (size_t k = 0, e = sig.muls.size(); k != e; ++k) {
        auto [x, c] = sig.muls[k];
        auto new_c  = rewrite(c);
        auto d      = steps ? delta(old_lam, x, *steps) : std::nullopt;
        // A saturating core.nat.sub only commutes with scaling a bare tvar.
        if (d && d->op == Op::sub && x->type()->isa<Nat>() && !old_lam->isa_tvar(x)) d.reset();
        if (d) {
            auto j = mul_var(old_lam, k);
            new_args.emplace_back(d->t ? mk_op(d->op, j, mk_op(Op::mul, d->t, new_c)) : j);
        } else {
            new_args.emplace_back(mk_op(Op::mul, subst(old_lam, x, old_targs), new_c));
        }
    }

    return sig.order(std::move(new_args));
}

const Def* SEO::reduced(const Def* x, const Def* c) {
    if (auto old_lam = innermost(x)) {
        const auto& muls = sig_of(old_lam).muls;
        if (auto k = std::ranges::find(muls, Mul{x, c}); k != muls.end()) {
            profile_count("seo.osr.muls_reduced");
            return mul_var(old_lam, k - muls.begin());
        }
    }
    return nullptr;
}

const Def* SEO::mul_var(Lam* old_lam, size_t k) {
    const auto& sig = sig_of(old_lam);
    return build_lam(old_lam)->var(sig.sieve.num_new(), sig.pos(sig.sieve.cat(sig.phis.size() + k)));
}

std::optional<SEO::Step> SEO::delta(Lam* lam, const Def* x, const Steps& steps) {
    if (auto i = lam->isa_tvar(x)) {
        if (auto step = steps[*i]) return Step{step->op, step->t ? rewrite(step->t) : nullptr, step->mode};
        return {};
    }
    if (!depends(lam, x)) return Step{Op::add, nullptr, core::Mode::nsuw};

    if (auto [x1, id, hom] = isa_conv(x); x1) {
        auto d = delta(lam, x1, steps);
        if (!hom && (!lam->isa_tvar(x1) || (d && !fe::has_flag(d->mode, no_wrap(id))))) return {};
        if (d && d->t) d->t = mk_conv(id, rewrite(x->type()), d->t);
        return d;
    }

    auto [op, a, b] = isa_op(x);
    if (op == Op::mul) {
        auto [y, k] = depends(lam, a) ? std::pair{a, b} : std::pair{b, a};
        auto d      = delta(lam, y, steps);
        if (d && d->t) d->t = mk_op(Op::mul, d->t, rewrite(k));
        return d;
    }

    auto da = delta(lam, a, steps);
    auto db = delta(lam, b, steps);
    if (!da || !db) return {};
    if (op == Op::sub) db->op = db->op == Op::add ? Op::sub : Op::add;
    if (!da->t) return db;
    if (!db->t) return da;
    if (da->op == db->op) return Step{da->op, mk_op(Op::add, da->t, db->t), core::Mode::none};
    if (x->type()->isa<Nat>()) return {}; // saturates
    return Step{da->op, mk_op(Op::sub, da->t, db->t), core::Mode::none};
}

const Def* SEO::subst(Lam* lam, const Def* x, Defs old_targs) {
    if (auto i = lam->isa_tvar(x)) return rewrite(old_targs[*i]);
    if (!depends(lam, x)) return rewrite(x);
    if (auto [x1, id, _] = isa_conv(x); x1) return mk_conv(id, rewrite(x->type()), subst(lam, x1, old_targs));
    auto [op, a, b] = isa_op(x);
    return mk_op(op, subst(lam, a, old_targs), subst(lam, b, old_targs));
}

} // namespace mim::plug::mem::phase
