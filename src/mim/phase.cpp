#include "mim/phase.h"

#include <algorithm>
#include <memory>
#include <utility>

#include <fe/bitset.h>

#include "mim/driver.h"
#include "mim/flags.h"

namespace mim {

/*
 * Phase
 */

Phase::Phase(World& world, flags_t annex)
    : world_(world)
    , annex_(annex)
    , name_(world.annex(annex)->sym()) {}

fe::View<std::string> Phase::args() { return driver().args(Annex::demangle(Annex::flags2plugin(annex_))); }

std::unique_ptr<Phase> Phase::create(const Def* def) {
    auto& world = def->world();
    auto callee = App::uncurry_callee(def);
    world.log().d("apply phase {}", callee);

    auto axm = callee->isa<Axm>();
    if (!axm) fe::throwf("unsupported callee for a phase: `{}`", callee);
    if (auto ctor = world.driver().phase(axm->flags())) return (*ctor)(world, def->isa<App>());
    fe::throwf("no phase registered for stage `{}`; is its plugin loaded?", axm->sym());
}

std::unique_ptr<Phase> Phase::recreate() { return (*driver().phase(annex()))(world(), nullptr); }

void Phase::run() {
    auto profiling = driver().flags().profile != Flags::Profile::None;
    if (profiling) driver().profiler().start(name());
    world().verify().log().i("🚀 launch phase `{}`", name());
    start();
    world().verify().log().i("🏁 finish phase `{}`", name());
    if (profiling) driver().profiler().stop();
}

void Phase::profile_count(std::string_view key, uint64_t n) {
    if (driver().flags().profile != Flags::Profile::None) driver().profiler().count(key, n);
}

/*
 * Analyzer
 */

void Analysis::reset() {
    Rewriter::reset();
    worklist_ = {};
    todo_     = false;
}

void Analysis::start() {
    auto _ = world().lenient();

    auto sparse = !dense_ && !nonlocal_ && !dirty_.empty();
    auto seeds  = fe::Vector<Def*>(dirty_.begin(), dirty_.end());
    nonlocal_   = false;
    dirty_.clear();

    prepare();

    if (sparse) {
        log().v("sparse round: re-drain {} dirty muts", seeds.size());
        std::ranges::sort(seeds, GIDLt<Def*>()); // MutSet iteration order is nondeterministic

        // Pre-install what earlier rounds substituted, so this round prunes everything they already settled -
        // except for mutables, whose map entry doubles as the per-round "already scheduled" marker and would
        // suppress their drain. Pruning skips rewrite hooks, which is why only a sparse round does it: the
        // full round that certifies the fixed point always re-derives from the program.
        old2new().reserve(lattice_.size());
        for (auto [concr, abstr] : lattice_)
            if (!concr->isa_mut()) map(concr, abstr);

        for (auto mut : seeds)
            rewrite(mut);
        drain();
    } else {
        for (auto mut : world().externals().muts())
            rewrite_external(mut);
        drain();

        finalize();
    }

    profile_count(sparse ? "rounds.sparse" : "rounds.full");
    profile_count("muts.drained", std::exchange(num_drained_, size_t(0)));

    // A quiet sparse round only certifies the muts it visited:
    // force one full round; the fixed point counts only if that one stays quiet, too.
    if (sparse && !todo()) invalidate();
}

void Analysis::rewrite_external(Def* mut) { rewrite(mut); }

const Def* Analysis::lookup(const Def* def) {
    if (auto res = Rewriter::lookup(def)) return res;
    return world().annexes().opaque(def) ? def : nullptr;
}

bool Analysis::write(const Def* concr, const Def* abstr, bool force) {
    // find_unknowns() skips ground Def%s, so a sentinel must come from Analysis::proxy().
    [[maybe_unused]] auto proxy = abstr->isa<Proxy>();
    assert((!proxy || proxy->tracks_vars()) && "create sentinels with Analysis::proxy()");
    if (is_singleton(concr)) return false;
    map(concr, abstr);

    if (auto [i, ins] = lattice_.emplace(concr, abstr); !ins) {
        assert((force || i->second != concr || abstr == concr) && "monotonicity violation: must not descend from ⊤");
        if (i->second == abstr) return false;
        i->second = abstr;
    } else if (!force && concr == abstr) {
        return false;
    }
    return touch(), true;
}

DefVec Analysis::pin_tvars(Lam* lam) {
    auto vars = lam->tvars();
    for (auto var : vars)
        pin(var);
    return vars;
}

bool Analysis::is_cyclic(const Def* def) const {
    auto slow = follow(def), fast = follow(slow);
    for (; slow != fast; slow = follow(slow), fast = follow(follow(fast))) {}
    return follow(fast) != fast;
}

const Def* Analysis::rewrite_known(const App* app) {
    auto abstr_arg    = rewrite(app->arg());
    auto abstr_callee = rewrite(app->callee());
    if (auto lam = Lam::isa_rewritable(abstr_callee)) return known_edge(app, lam, abstr_arg->projs(lam->num_tvars()));
    return Rewriter::rewrite_imm_App(app);
}

const Def* Analysis::known_edge(const App* site, Lam* lam, DefVec abstr_targs) {
    assert(abstr_targs.size() == lam->num_tvars() && "one abstract arg per tvar");
    if (lam->is_dependent()) {
        log().d("dependent signature; keeping all vars: {}", lam);
        pin_tvars(lam);
    } else {
        auto abstr_vars = join_args(site, lam, abstr_targs);
        assert(abstr_vars.size() == lam->num_tvars() && abstr_targs.size() == lam->num_tvars());
        lattice(lam->var(), world().tuple(abstr_vars));
    }
    return abstract_app(lam, world().tuple(abstr_targs));
}

DefVec Analysis::join_args(const App*, Lam* lam, DefVec&) { return pin_tvars(lam); }

const Def* Analysis::abstract_app(const Def* callee, const Def* arg) {
    // Only an Axm keeps the checked, normalizing World::app: its normalizer is what folds a propagated
    // expression. Everywhere else abstract operands (⊤/⊥/proxies) need not be assignable to the domain -
    // and World::app would either throw or partially evaluate the callee.
    if (std::get<0>(Axm::next(callee))) return world().app(callee, arg);
    auto pi = callee->type()->isa<Pi>();
    return world().raw_app(pi ? pi->reduce_codom(arg) : arg->type(), callee, arg);
}

void Analysis::find_unknowns() {
    auto visited = DefSet();
    for (auto mut : world().externals().muts())
        find_unknowns(visited, mut);
}

void Analysis::find_unknowns(DefSet& visited, const Def* def) {
    // A Var's binder is reached anyway, and lookup() would remap it; a ground def has no Lam or Proxy below.
    if (def->isa<Var>() || def->is_ground()) return;
    if (auto [_, ins] = visited.emplace(def); !ins) return;
    if (auto l = lookup(def); l && l != def) return find_unknowns(visited, l);
    if (auto proxy = def->isa<Proxy>()) return reach(proxy); // its deps are meta info, not uses

    if (auto app = def->isa<App>()) {
        if (auto [lam, targs] = known_call(app); lam) {
            find_unknowns(visited, app->type());
            for (size_t i = 0, e = targs.size(); i != e; ++i)
                if (targs[i] && needs_targ(lam, i)) find_unknowns(visited, targs[i]);
            for (auto d : lam->deps())
                find_unknowns(visited, d);
            return;
        }
    } else if (auto lam = def->isa_mut<Lam>()) {
        log().d("unknown lam: {}", lam);
        unknown(lam);
    }

    for (auto d : def->deps())
        find_unknowns(visited, d);
}

std::pair<Lam*, DefVec> Analysis::known_call(const App* app) {
    if (auto lam = Lam::isa_rewritable(app->callee())) return {lam, app->targs()};
    return {};
}

void Analysis::unknown(Lam* lam) {
    unknowns_.emplace(lam);
    pin(lam->var()); // known_edge's whole-var tuple would otherwise resurface an earlier round's value via repr()
    pin_tvars(lam);
}

const Def* Analysis::rewrite(const Def* def) {
    if (def->is_ground()) return def; // would rebuild to itself
    if (def->isa_mut()) return Rewriter::rewrite(def);
    return repr(Rewriter::rewrite(def));
}

const Def* Analysis::rewrite_mut(Def* mut) {
    map(mut, mut);
    worklist_.push(mut);
    [[maybe_unused]] auto res = Rewriter::rewrite_mut(mut);
    assert(res == mut && "an Analysis observes a mutable but never rebuilds it");
    return mut;
}

void Analysis::drain() {
    while (!worklist_.empty()) {
        auto mut = fe::pop(worklist_);
        ++num_drained_;

        auto _ = enter(mut);
        log().d("enter {}", mut);
        for (auto d : mut->deps())
            rewrite(d);
        leave();
    }
}

/*
 * RWPhase
 */

void RWPhase::start() {
    if (analysis_) analyze();
    prepare();

    auto gid = new_world().curr_gid();
    for (auto mut : old_world().externals().muts())
        rewrite_external(mut);
    finalize();
    profile_count("rw.defs", new_world().curr_gid() - gid);

    swap(old_world(), new_world());
}

void RWPhase::analyze() {
    auto max_iters = driver().flags().max_fp_iters;
    bool todo      = true;
    for (uint32_t i = 0; todo; ++i) {
        if (i >= max_iters) fe::throwf("phase `{}` did not reach a fixed point after {} iterations", name(), max_iters);
        log().v("iteration {}", i);
        analysis_->reset();
        analysis_->run();
        todo = analysis_->todo();
    }
}

const Def* RWPhase::lookup(const Def* old_def) {
    if (auto new_def = Rewriter::lookup(old_def)) return new_def;
    return lookup_opaque(old_def);
}

const Def* RWPhase::lookup_opaque(const Def* old_def) {
    if (auto flags = old_world().annexes().opaque(old_def)) {
        if (auto axm = old_def->isa<Axm>(); axm && retype(axm)) return nullptr;
        return map(old_def, new_world().annex(*flags));
    }
    return nullptr;
}

const Def* RWPhase::lookup_shadowed(const Def* old_def) {
    for (const auto& scope : scopes_ | std::views::reverse) {
        if (auto new_def = fe::lookup(scope.old2new, old_def)) return new_def;
        if (old_def->has_free_vars_in(scope.old_vars)) return nullptr;
    }
    return lookup_opaque(old_def);
}

void RWPhase::rewrite_external(Def* old_mut) {
    // A phase may have externalized the new mutable itself already, or replaced it by an immutable.
    if (auto new_mut = rewrite(old_mut)->isa_mut(); new_mut && !new_mut->is_external()) new_mut->externalize();
}

const Def* RWPhase::rewrite_imm_App(const App* app) {
    // The arg goes first for the same reason as in Rewriter::rewrite_imm_App.
    auto arg    = rewrite(app->arg());
    auto callee = rewrite(app->callee());
    if (auto pi = callee->isa_type<Pi>()) arg = coerce(pi->dom(), arg);
    return new_world().app(callee, arg);
}

/// Is @p tuple%'s type what World::tuple would infer from its ops?
static bool has_inferred_type(const Tuple* tuple) {
    auto& w = tuple->world();
    if (w.is_frozen()) return false;

    // Only World::sigma builds an immutable Sigma, so ops that are exactly the Tuple's op types settle the matter.
    auto is_op_type = [](const Def* op, const Def* t) { return op->unfold_type() == t && !t->needs_zonk(); };
    if (auto sigma = tuple->type()->isa_imm<Sigma>();
        sigma && std::ranges::equal(tuple->ops(), sigma->ops(), is_op_type))
        return true;

    return tuple->type() == Tuple::infer(w, tuple->ops());
}

const Def* RWPhase::rewrite_imm_Tuple(const Tuple* tuple) {
    // Only an annotated type constrains the ops; an inferred one follows them.
    if (has_inferred_type(tuple)) return new_world().tuple(rewrite(tuple->ops()));

    auto type = rewrite(tuple->type());
    auto ops  = rewrite(tuple->ops());
    auto n    = ops.size();
    if (Lit::isa(type->arity()) != n) return coerce(type, new_world().tuple(ops));
    for (size_t i = 0; i != n; ++i)
        ops[i] = coerce(new_world().component(type, Defs(ops).subspan(0, i), n, i), ops[i]);
    return new_world().tuple(type, ops);
}

const Def* RWPhase::rewrite_stub(Def* old_mut, Def* new_mut, fe::View<size_t> new2old) {
    auto old_lam = old_mut->isa<Lam>();
    auto new_lam = new_mut->isa<Lam>();
    if (!old_lam || !new_lam || !old_lam->is_set()) return Rewriter::rewrite_stub(old_mut, new_mut, new2old);

    map(old_mut, new_mut);
    auto _  = enter(old_mut);
    auto pi = new_lam->type();
    // Creating the Var just to reduce a non-dependent codomain would mark it as used.
    auto codom          = pi->has_var() ? pi->reduce_codom(new_lam->var()) : pi->codom();
    auto [filter, body] = rewrite_filter_body(old_lam, new_lam);
    new_lam->set(filter, coerce(codom, body));
    return seal(old_mut, new_mut);
}

const Def* RWPhase::coerce(const Def* type, const Def* val) {
    if (val->type() == type) return val;
    auto todo = DefVec{val};
    auto res  = reshape(todo, type);
    while (!todo.empty() && new_world().inhabitant(todo.back()->type()))
        todo.pop_back();
    if (!todo.empty()) fe::throwf("cannot coerce `{}` to `{}`", val, type);
    return res;
}

const Def* RWPhase::reshape(DefVec& todo, const Def* type) {
    auto& w    = new_world();
    auto front = todo.empty() ? nullptr : todo.back();
    if (front) {
        if (auto res = Check::coerce(type, front)) return todo.pop_back(), res;
        if (auto res = eta_coerce(type, front)) return todo.pop_back(), res;
        if (auto res = coerce_leaf(type, front)) return todo.pop_back(), res;
    }

    if (auto s = w.inhabitant(type)) return s;
    if (front && w.inhabitant(front->type())) return todo.pop_back(), reshape(todo, type);

    if (splittable(type)) {
        auto n     = type->num_tprojs();
        auto parts = DefVec();
        for (size_t i = 0; i != n; ++i)
            parts.emplace_back(reshape(todo, w.component(type, parts, n, i)));
        return w.tuple(type, parts);
    }

    if (front && front->type()->num_tprojs() != 1) {
        todo.pop_back();
        auto pieces = front->tprojs();
        todo.insert(todo.end(), pieces.rbegin(), pieces.rend());
        return reshape(todo, type);
    }

    fe::throwf("cannot coerce `{}` to `{}`", todo, type);
}

const Def* RWPhase::eta_coerce(const Def* type, const Def* val) {
    auto dst = type->isa<Pi>();
    auto src = val->type()->isa<Pi>();
    if (!dst || !src) return nullptr;
    auto& memo = etas_[type][val];
    if (memo) return memo;

    auto eta   = new_world().mut_lam(dst)->set(val->dbg_key());
    memo       = eta; // before the recursion below may rehash etas_
    auto arg   = coerce(src->dom(), eta->var());
    auto codom = dst->reduce_codom(eta->var());
    log().d("coerce {}: {} → {}", val, src, dst);
    // No backend calls a direct-style function, so its wrapper must reduce.
    return eta->set(!Pi::isa_cn(dst), coerce(codom, new_world().app(val, arg)));
}

/*
 * SigPhase
 */

Lam* SigPhase::version(Lam* old_lam) {
    if (auto new_lam = fe::lookup(old2new_.left(), old_lam)) return new_lam;
    return build_lam(old_lam);
}

Lam* SigPhase::stub(Lam* old_lam, Defs new_doms) {
    invalidate();
    auto new_lam = new_world().mut_lam(new_doms, rewrite(old_lam->codom()))->set(old_lam->dbg_key());
    old2new_.insert(old_lam, new_lam);
    log().d("new signature: {} → {}", old_lam, new_lam);
    return new_lam;
}

const Def* SigPhase::call(const App* old_app, Lam* old_lam, Defs old_targs) {
    auto new_lam  = version(old_lam);
    auto new_args = build_args(old_app, old_lam, old_targs);
    return new_world().app(new_lam, new_args);
}

const Def* SigPhase::rewrite_imm_App(const App* old_app) {
    auto old_lam = old_app->callee()->isa_mut<Lam>();
    // The callee may only fold to a version in the new World, e.g. a branch whose condition becomes constant.
    if (!old_lam)
        if (auto new_lam = rewrite(old_app->callee())->isa_mut<Lam>()) old_lam = fe::lookup(old2new_.right(), new_lam);

    if (old_lam && has_version(old_lam)) return call(old_app, old_lam, old_app->targs());
    return RWPhase::rewrite_imm_App(old_app);
}

const Def* SigPhase::rewrite_imm_Var(const Var* var) {
    if (auto old_lam = var->binder()->isa_mut<Lam>(); old_lam && has_version(old_lam)) return var_of(old_lam);
    return RWPhase::rewrite_imm_Var(var);
}

const Def* SigPhase::rewrite_mut_Lam(Lam* old_lam) {
    return has_version(old_lam) ? version(old_lam) : RWPhase::rewrite_mut_Lam(old_lam);
}

/*
 * DropParams
 */

const Sieve& DropParams::sieve(Lam* old_lam) {
    if (auto s = fe::lookup(lam2sieve_, old_lam)) return *s;
    return lam2sieve_.emplace(old_lam, keep(old_lam)).first->second;
}

Lam* DropParams::build_lam(Lam* old_lam) {
    const auto& s = sieve(old_lam);
    auto new_lam  = stub(old_lam, rewrite(s.gather(old_lam->tdoms())));
    profile_count("params.dropped", s.num_old() - s.num_new());

    // The value of a dropped param may mention the kept ones.
    for (size_t j = 0, m = s.num_new(); j != m; ++j) {
        auto old_var = old_lam->tvar(s.new2old()[j]);
        map(old_var, new_lam->var(m, j)->set(old_var->dbg_key()));
    }
    map(old_lam->var(), var_of(old_lam));

    auto _ = enter(old_lam);
    new_lam->set(rewrite_filter_body(old_lam, new_lam));
    return new_lam;
}

const Def* DropParams::var_of(Lam* old_lam) {
    const auto& s = sieve(old_lam);
    auto new_lam  = version(old_lam);
    return new_world().tuple(DefVec(s.num_old(), [&](size_t i) {
        auto j = s[i];
        return j == Sieve::Gone ? dropped(old_lam, i) : new_lam->var(s.num_new(), j);
    }));
}

DefVec DropParams::build_args(const App*, Lam* old_lam, Defs old_targs) {
    return rewrite(sieve(old_lam).gather(old_targs));
}

/*
 * PhaseMan
 */

std::unique_ptr<Phase> PhaseMan::recreate() {
    auto man        = std::make_unique<PhaseMan>(world(), annex());
    auto new_phases = Phases();
    for (auto& old_phase : phases())
        new_phases.emplace_back(old_phase->recreate());
    man->apply(fixed_point(), std::move(new_phases));
    return man;
}

void PhaseMan::apply(bool fp, Phases&& phases) {
    fixed_point_ = fp;
    phases_      = std::move(phases);
    name_ += fixed_point_ ? " tt" : " ff";
}

void PhaseMan::apply(const App* app) {
    auto [fp, args] = app->uncurry_args<2>();

    auto phases = Phases();
    for (auto arg : args->projs())
        if (auto phase = create(arg)) phases.emplace_back(std::move(phase));

    apply(Lit::as<bool>(fp), std::move(phases));
}

void PhaseMan::start() {
    auto max_iters = driver().flags().max_fp_iters;
    auto n         = phases().size();
    // A phase's run is a deterministic function of the World's content.
    // So a phase only needs to run (again) if the World (may have) changed since its last quiet run.
    auto all   = fe::Bitset(n, true);
    auto stale = all;
    auto ran   = fe::Bitset(n, false);

    for (uint32_t iter = 0; stale.any(); ++iter) {
        if (iter >= max_iters)
            fe::throwf("phase `{}` did not reach a fixed point after {} iterations", name(), max_iters);
        if (fixed_point()) log().v("🔄 fixed-point iteration {}", iter);

        bool todo = false;
        for (size_t i = 0; i != n; ++i) {
            auto& phase = phases()[i];
            if (!stale.test(i)) {
                log().v("skip `{}`: World unchanged since its last quiet run", phase->name());
                profile_count("phases.skipped");
                continue;
            }

            if (ran.test(i)) phase = phase->recreate(); // re-runs need a fresh instance

            phase->run();
            phase->release();
            ran.set(i);
            stale.clear(i);

            if (phase->todo()) {
                todo = true;
                // The World changed: everyone - including this phase itself - gets another look.
                stale = all;
            }
        }

        invalidate(todo);
        if (!fixed_point()) break;
    }
}

} // namespace mim
