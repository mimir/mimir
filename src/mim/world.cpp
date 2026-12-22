#include "mim/world.h"

#include <cctype>

#include <algorithm>

#include <fe/container.h>
#include <fe/restore.h>
#include <fe/worklist.h>

#include "mim/check.h"
#include "mim/def.h"
#include "mim/driver.h"
#include "mim/rewrite.h"
#include "mim/tuple.h"

#include "mim/util/gid.h"

namespace mim {

namespace {

/// Does `d#index ← val` rebuild an aggregate right away? Mirrors the two folding rules in World::insert.
bool insert_rebuilds(const Def* d, const Def* index, u64 threshold) {
    if (d->isa<Tuple>()) return bool(Lit::isa(index));
    if (auto pack = d->isa<Pack>()) return bool(pack->unrolls(index, threshold));
    return false;
}

/// How many axes @p type indexes in one go; `1` for anything that isn't an Arr, `std::nullopt` for a dynamic rank.
std::optional<nat_t> own_rank(const Def* type) {
    if (!type) return 1;
    if (auto arr = type->isa<Arr>()) return arr->shape().rank();
    return 1;
}

/// `(t#is)#js` as *one* index into @p t; `nullptr` unless @p t's own shape has room for both ranks.
/// The Extract and the Insert rule are duals and share this check.
Shape fused_index(const Def* t, Shape is, Shape js) {
    auto arr = t->unfold_type()->isa<Arr>();
    if (!arr) return {};
    auto ri = is.rank();
    auto rj = js.rank();
    auto rt = arr->shape().rank();
    if (!ri || !rj || !rt || *ri + *rj > *rt) return {};
    return is + js;
}

/// Coerces @p val to @p elem_type or bails out with the "not assignable" diagnostic.
const Def* assign_or_fail(const Def* elem_type, const Def* val) {
    auto res = Check::coerce(elem_type, val);
    if (!res)
        return val->world().fail(
            val->blame("value is not assignable to element type").n("expected `{}`, got `{}`", elem_type, type_of(val)),
            elem_type);
    return res;
}

const Def* recover_codom(const auto* binder, const Def* arg) {
    return binder->is_set() ? binder->reduce_codom(arg) : nullptr;
}

const Def* recover_codom(const auto* binder) {
    auto& w = binder->world();
    if (!w.is_recovering() || !binder->is_set()) return nullptr;
    return binder->reduce_codom(w.poison(binder->dom()));
}

/// Checks the multi-dimensional @p index against @p d and yields the type it peels to.
const Def* nary_elem_type(const Def* d, Shape index) {
    auto& w   = d->world();
    auto type = d->unfold_type();
    if (!type)
        return w.has_poison() && index->has_poison()
                 ? w.poison()
                 : w.fail(d->blame("`Level` has no type and hence no elements to extract"));
    type = type->zonk();
    if (type->isa<Poison>()) return w.poison();
    auto arr = type->isa<Arr>();
    if (!arr) return w.fail(index->blame("multi-dimensional index expects an array but got `{}`", type));

    auto shape = arr->shape();
    auto ri    = index.rank();
    auto rt    = shape.rank();
    // A *partial* index peels only its own axes and yields a sub-array.
    auto fit = ri && rt ? *ri <= *rt : Check::alpha(index->arity(), shape->arity());
    if (!fit)
        return w.fail(index->blame("index of rank `{}` does not fit shape `{}` of rank `{}`", index->arity(), *shape,
                                   shape->arity()));

    // Only the axes World::extract folds away reach World::extract1's check, so the ones staying fused
    // need it here. A fused shape never binds the Arr's own var, so its extents compare as they stand.
    bool failed = false;
    if (ri && rt)
        for (nat_t i = 0; i != *ri; ++i)
            if (auto size = Idx::isa(index[i]->unfold_type()); size && !Check::alpha(shape[i], size)) {
                w.fail(index[i]->blame("index does not fit within arity `{}`", shape[i]));
                failed = true;
            }
    if (failed) return w.poison();

    if (w.has_poison() && index->has_poison() && !arr->is_set()) return w.poison();
    return w.peel(arr, *index);
}

/// A fresh mutable Seq of @p seq's kind holding @p elem at @p shape, whose body @p rest computes from its own var.
const Def* mut_shaped(const Seq* seq, Shape shape, const Def* elem, auto rest) {
    auto& w      = seq->world();
    auto is_pack = seq->is_intro();
    auto res     = w.mut_seq(is_pack, is_pack ? w.arr(shape, elem) : seq->type());
    res->Def::set(0, *shape);
    return res->Def::set(1, rest(res))->zonk_mut();
}

/// Marks a World::Reduct slot while it is being computed: seeing it again means the op requires its own reduction.
const Def* const Filling = (const Def*)1;

/// Sorts by gid and drops duplicates; Def%s are hash-consed, so pointer identity *is* structural identity.
void sort_unique(DefVec& defs) {
    std::ranges::sort(defs, GIDLt<const Def*>());
    defs.erase(std::unique(defs.begin(), defs.end()), defs.end());
}

} // namespace

bool World::has_reachable_poison(Defs roots) {
    auto todo = fe::DFSWorklist<DefSet>();
    todo.push(roots);

    while (!todo.empty()) {
        auto def = todo.pop();
        if (def->isa<Poison>()) return true;

        if (auto var = def->isa<Var>()) {
            todo.push(var->binder());
            continue;
        }

        if (auto type = def->type()) todo.push(type);
        if (auto resolved = Hole::find(def); resolved != def) todo.push(resolved);
        for (auto op : def->ops())
            if (op) todo.push(op);
    }
    return false;
}

const Def* World::check_type_op(const Def* def) {
    def = def->zonk();
    if (!def->type() && def->isa<Type>()) return def;
    if (auto kind = def->unfold_type()) {
        kind = kind->zonk();
        if (kind->isa<Type>() || kind->isa<Poison>()) return def;
        if (auto hole = Hole::isa_unset(kind)) {
            if (is_frozen() || Check::alpha(hole, type(mut_hole_level()))) return def;
        }
    }
    return fail(def->blame("`{}` is not a type", def));
}

void World::prune_exports() {
    if (!data_.poison_used) return;
    std::erase_if(externals().sym2mut_, [](auto& entry) {
        if (!has_reachable_poison({entry.second})) return false;
        entry.second->external_ = false;
        return true;
    });
    auto& a      = annexes();
    auto removed = std::erase_if(a.flags2entry_, [&](auto& entry) {
        auto def = entry.second.def;
        if (!has_reachable_poison({def})) return false;
        def->annex_ = false;
        a.def2flags_.erase(def);
        return true;
    });
    if (removed) std::erase_if(a.sym2flags_, [&](auto& entry) { return !a.flags2entry_.contains(entry.second); });
}

void World::Externals::externalize(Def* def) {
    if (def->world().has_poison() && has_reachable_poison({def})) return;
    assert(!def->is_external());
    assert(def->is_closed());
    def->external_ = true;
    fe::assert_emplace(sym2mut_, def->sym(), def);
}

void World::Externals::internalize(Def* def) {
    assert(def->is_external());
    def->external_ = false;
    auto num       = sym2mut_.erase(def->sym());
    assert_unused(num == 1);
}

const Def* World::Annexes::attach(flags_t flags, Sym sym, const Def* def) {
    if (def->world().has_poison() && has_reachable_poison({def})) return nullptr;
    driver().log().t("register annex `{}` 0x{:x} → {}", sym, flags, def);
    if (driver().is_loaded(Annex::demangle(flags))) {
        if (!driver().error().ok() && (flags2entry_.contains(flags) || sym2flags_.contains(sym))) return def;
        fe::assert_emplace(flags2entry_, flags, Annexes::Entry{sym, def});
        fe::assert_emplace(sym2flags_, sym, flags);
        def2flags_.emplace(def, flags);
        def->annex_ = true;
        return def;
    }
    return nullptr;
}

void World::Annexes::attach_alias(flags_t flags, Sym sym) {
    if (!flags2entry_.contains(flags)) return;
    // An alias spelled the same as its target's own (unqualified) name registers the identical
    // qualified string as the target - a benign no-op, not a conflict.
    if (auto [i, ins] = sym2flags_.try_emplace(sym, flags); !ins && driver().error().ok()) assert(i->second == flags);
}

/*
 * Library
 */

const Def* World::annex(Sym sym) {
    if (auto flags = fe::lookup(annexes().sym2flags(), sym)) return annex(*flags);
    if (auto lib = driver().library())
        if (auto flags = fe::lookup(lib->annexes().sym2flags(), sym)) return annex(*flags);
    return nullptr;
}

const Def* World::annex_miss(flags_t flags) {
    if (auto lib = driver().library(); lib && lib != this)
        if (auto e = fe::lookup(lib->annexes().flags2entry(), flags)) {
            log().d("import annex `{}`", e->sym);
            return annexes().attach(flags, e->sym, import(e->def));
        }

    fe::throwf("no Axm with ID {}; is plugin `{}` loaded?", flags, Annex::demangle(flags));
}

/*
 * constructor & destructor
 */

World::World(Driver* driver, const State& state)
    : driver_(driver)
    , zonker_(*this)
    , state_(state)
    , importer_(*this)
    , move_(driver) {
    data_.type_level  = insert<Level>(*this);
    data_.lit_level_0 = lit(type_level(), 0);
    data_.lit_level_1 = lit(type_level(), 1);
    data_.type_0      = unify<Type>(lit_level_0());
    data_.type_1      = unify<Type>(lit_level_1());
    data_.type_bot    = insert<Bot>(type());
    data_.type_top    = insert<Top>(type());
    data_.sigma       = unify<Sigma>(type(), Defs{});
    data_.tuple       = unify<Tuple>(sigma(), Defs{});
    data_.type_nat    = insert<mim::Nat>(*this);
    data_.type_idx    = insert<mim::Idx>(pi(type_nat(), type()));
    data_.poison      = insert<Poison>(*this);
    // A frozen World cannot create them on demand, but e.g. Def::num_tprojs needs them to compute an arity.
    for (size_t i = 0; i != Num_Lit_Nats; ++i)
        data_.lit_nats[i] = lit(type_nat(), i);
    data_.lit_idx_1_0 = lit_idx(1, 0);
    data_.type_bool   = type_idx(2);
    data_.lit_bool[0] = lit_idx(2, 0_u64);
    data_.lit_bool[1] = lit_idx(2, 1_u64);
    data_.lit_nat_max = lit_nat(nat_t(-1));
}

World::World(Driver* driver, Sym name)
    : World(driver, State(name)) {}

// ~Def() has nothing to do, so World does not run it.
World::~World() = default;

static_assert(std::is_trivially_destructible_v<Dbg> && std::is_trivially_destructible_v<Vars>
                  && std::is_trivially_destructible_v<Muts> && std::is_trivially_destructible_v<NormalizeFn>,
              "a Def member gained a non-trivial destructor: World::~World must destroy Defs again");

/*
 * Driver
 */

fe::Error& World::error() { return driver().error(); }
const fe::Error& World::error() const { return driver().error(); }
const Def* World::fail(fe::Error& diagnostic, const Def* type) {
    if (!is_recovering()) diagnostic.bail();
    return poison(type);
}
const fe::Log& World::log() const { return driver().log(); }
Flags& World::flags() { return driver().flags(); }

Sym World::sym(const char* s) { return driver().sym(s); }
Sym World::sym(std::string_view s) { return driver().sym(s); }
Sym World::sym(const std::string& s) { return driver().sym(s); }

/*
 * factory methods
 */

const Def* World::type(const Def* level) {
    if (!level) return nullptr;
    level = level->zonk();
    if (auto t = level->type(); t && t->zonk()->isa<Poison>()) return poison();

    if (!level->isa_type<Level>())
        return fail(level->blame("argument to `Type` must be of type `Level` but is of type `{}`", type_of(level)));
    if (level->isa<Poison>()) return poison();
    return type_unchecked(level);
}

const Type* World::type_unchecked(const Def* level) {
    if (!level) return nullptr;
    if (level == lit_level_0()) return data_.type_0;
    if (level == lit_level_1()) return data_.type_1;
    return unify<Type>(level);
}

const Def* World::lsucc(const Def* op, level_t offset) {
    op = op->zonk();
    if (auto t = op->type(); t && t->zonk()->isa<Poison>()) return poison();

    if (!op->isa_type<Level>())
        return fail(op->blame("operand of a level successor must be of type `Level` but is of type `{}`", type_of(op)));
    if (op->isa<Poison>()) return poison();

    if (offset == 0) return op;
    if (auto l = Lit::isa<level_t>(op)) return lit_level(*l + offset);
    if (auto inc = op->isa<LSucc>()) return lsucc(inc->op(), inc->offset() + offset);
    if (auto max = op->isa<LMax>()) return lmax(DefVec(max->ops(), [&](const Def* op) { return lsucc(op, offset); }));
    return unify<LSucc>(op, offset);
}

const Def* World::lmax(Defs levels) {
    level_t lvl = 0;
    auto ops    = DefVec();
    auto push   = [&](const Def* op) {
        if (auto l = Lit::isa<level_t>(op))
            lvl = std::max(lvl, *l);
        else
            ops.emplace_back(op);
    };

    for (auto level : levels) {
        level = level->zonk();
        if (auto t = level->type(); t && t->zonk()->isa<Poison>()) return poison();
        if (!level->isa_type<Level>())
            return fail(
                level->blame("operand of a level max must be of type `Level` but is of type `{}`", type_of(level)));
        if (level->isa<Poison>()) return poison();

        // A zonked LMax is already flat, so one level suffices.
        if (auto max = level->isa<LMax>())
            for (auto op : max->ops())
                push(op);
        else
            push(level);
    }

    if (lvl > 0 || ops.empty()) ops.emplace_back(lit_level(lvl));
    sort_unique(ops);
    return ops.size() == 1 ? ops.front() : unify<LMax>(*this, ops);
}

static void default_level(const Def* level) {
    if (auto hole = Hole::isa_unset(level))
        hole->set(hole->world().lit_level(0));
    else if (auto inc = level->isa<LSucc>())
        default_level(inc->op()->zonk());
    else if (auto max = level->isa<LMax>())
        for (auto op : max->ops())
            default_level(op->zonk());
}

// The value of @p level with all its unset Hole%s read as `0`.
static level_t eval0(const Def* level) {
    level = level->zonk();
    if (auto l = Lit::isa<level_t>(level)) return *l;
    if (auto succ = level->isa<LSucc>()) return eval0(succ->op()) + succ->offset();
    if (auto max = level->isa<LMax>()) {
        auto res = level_t(0);
        for (auto op : max->ops())
            res = std::max(res, eval0(op));
        return res;
    }
    assert(Hole::isa_unset(level));
    return 0;
}

void World::solve_levels() {
    // Retry first: Hole%s solved in the meantime may have turned a constraint into one that determines the rest.
    for (auto eq : std::exchange(move_.levels, {})) {
        if (data_.poison_used && (eq.lmax->zonk()->has_poison() || eq.level->zonk()->has_poison())) continue;
        auto _ = push(eq.loc);
        if (!Check::alpha(eq.lmax, eq.level))
            fail(error().e(eq.loc, "universe level `{}` does not match `{}`", eq.lmax->zonk(), eq.level->zonk()));
    }

    auto eqs = std::exchange(move_.levels, {});
    for (auto eq : eqs) {
        if (data_.poison_used && (eq.lmax->zonk()->has_poison() || eq.level->zonk()->has_poison())) continue;
        if (eval0(eq.lmax) != eval0(eq.level)) {
            fail(error().e(eq.loc, "ambiguous universe levels: `{}` = `{}` has no unique solution", eq.lmax->zonk(),
                           eq.level->zonk()));
            continue;
        }
    }

    for (auto eq : eqs) {
        if (data_.poison_used && (eq.lmax->zonk()->has_poison() || eq.level->zonk()->has_poison())) continue;
        default_level(eq.lmax->zonk());
        default_level(eq.level->zonk());
    }
}

// An untyped binder used as a type has a Hole as sort, which must be a Type of some yet unknown level.
static const Def* level_of(const Def* type) {
    if (auto kind = type->zonk()->unfold_type()) {
        kind = kind->zonk();
        if (kind->isa<Poison>()) return type->world().poison();
        if (auto t = kind->isa<Type>()) return t->level();
        if (auto hole = Hole::isa_unset(kind)) {
            auto& w    = type->world();
            auto level = w.mut_hole_level();
            if (Check::alpha(hole, w.type(level))) return level;
        }
    }
    return type->world().fail(type->blame("`{}` is not a type", type));
}

const Def* World::level(Defs types) {
    auto lvl    = level_t(0);
    auto levels = DefVec();
    for (auto type : types) {
        auto level = level_of(type);
        if (auto l = Lit::isa<level_t>(level))
            lvl = std::max(lvl, *l);
        else
            levels.emplace_back(level);
    }

    if (levels.empty()) return lit_level(lvl);
    levels.emplace_back(lit_level(lvl));
    return lmax(levels);
}

const Def* World::inhabitant_(const Def* type) {
    switch (type->node()) {
        case Node::Single: return wrap(type->as<Single>()->op());
        case Node::Sigma: {
            auto sigma = type->as<Sigma>();
            if (sigma->num_ops() == 0) return tuple(sigma, {});
            if (sigma->isa_mut()) return nullptr;
            auto ops = DefVec();
            for (auto op : sigma->ops())
                if (auto i = inhabitant(op))
                    ops.emplace_back(i);
                else
                    return nullptr;
            return tuple(sigma, ops);
        }
        case Node::Arr:
            if (auto arr = type->isa_imm<Arr>())
                if (auto i = inhabitant(arr->body())) return pack(arr->shape(), i);
            return nullptr;
        case Node::Variant:
            if (auto lone = Variant::isa_lone(type))
                if (auto i = inhabitant(lone)) return inj(type, 0, i);
            return nullptr;
        default: return nullptr;
    }
}

const Def* World::var(Def* mut) {
    if (auto var = mut->var_) return var;

    if (auto var_type = mut->var_type()) // could be nullptr, if frozen
        if (auto inhabitant = this->inhabitant(var_type)) return inhabitant;

    return mut->var_ = unify<Var>(mut);
}

const Def* World::implicit_holes(const Def* callee) {
    while (auto type = callee->unfold_type()) // Level has no type at all and takes no implicit arguments
        if (auto pi = Pi::isa_implicit(type->zonk()))
            callee = app(callee, mut_hole(pi->dom()));
        else
            break;
    return callee;
}

template<bool Normalize>
const Def* World::implicit_app(const Def* callee, const Def* arg) {
    return app<Normalize>(implicit_holes(callee), arg);
}

template<bool Normalize>
const Def* World::app(const Def* callee, const Def* arg) {
    callee = callee->zonk();
    arg    = arg->zonk();
    if (auto t = callee->type(); t && t->zonk()->isa<Poison>()) return poison();

    // Any other hash-consed callee keeps the Loc of wherever it was first built, if any.
    auto declared_here = [callee](fe::Error& err) -> fe::Error& {
        if (callee->isa_mut() || callee->isa<Var>() || callee->isa<Lam>() || callee->isa<Axm>())
            err.n(callee->loc(), "callee `{}` declared here", callee);
        return err;
    };

    auto pi = callee->isa_type<Pi>();
    if (!pi)
        return fail(declared_here(
            callee->blame("callee is not of function type").n("callee `{}` has type `{}`", callee, type_of(callee))));

    auto new_arg = Check::coerce(pi->dom(), arg);
    if (!new_arg && is_lenient()) new_arg = arg;
    if (!new_arg) {
        auto& err = arg->blame("argument is not assignable to callee's domain")
                        .n("expected `{}`, got `{}`", pi->dom(), type_of(arg));
        if (auto dom_t = pi->dom()->isa_type<Type>(); dom_t && Lit::isa(dom_t->level()) == nat_t(0) && !arg->is_term())
            err.n("`{}` is a type, but the callee expects a term of type `{}`", arg, pi->dom());
        else if (pi->dom()->isa<Type>() && arg->is_term())
            err.n("`{}` is a term, but the callee expects a type", arg);
        new_arg = fail(declared_here(err), pi->dom());
        if (!new_arg) return nullptr;
    }

    // re-zonk after assignable check above - we might have inferred new stuff
    arg    = new_arg->zonk();
    callee = callee->zonk();
    pi     = callee->isa_type<Pi>();
    if (!pi) return poison();

    if (data_.poison_used && (callee->has_poison() || arg->has_poison() || pi->has_poison())) {
        if (callee == type_idx() && arg->type() == type_nat()) return raw_app(type(), callee, poison(type_nat()));
        return poison(recover_codom(pi, arg));
    }

    // always β-reduce non-recursive, non-parametric lambdas
    if (auto imm = callee->isa_imm<Lam>()) return imm->body();

    if (!std::get<0>(Axm::get(callee))) {
        if (auto lam = App::uncurry_callee(callee)->isa_mut<Lam>(); lam && lam->is_set()) {
            if (data_.poison_used && has_reachable_poison({callee, arg})) return poison(recover_codom(pi, arg));
            if (auto res = beta(lam, callee, arg)) return res;
        }
    }

    auto type               = pi->reduce_codom(arg)->zonk();
    callee                  = callee->zonk();
    auto [axm, curry, trip] = Axm::next(callee);

    if (data_.poison_used && type->has_poison()) return poison(type);

    if (auto normalizer = Normalize && axm && curry == 0 ? axm->normalizer() : nullptr) {
        if (data_.poison_used && has_reachable_poison({type, callee, arg})) return poison(type);
        auto _ = fe::Restore(state_.pod.recovering, false);
        if (auto norm = normalizer(type, callee, arg)) return norm;
    }

    return raw_app(axm, curry, trip, type, callee, arg);
}

const Def* World::beta(Lam* lam, const Def* callee, const Def* arg) {
    // `callee` is `lam a_0 ... a_{k-1}`, where the first k levels of the curried chain defer.
    auto args = DefVec();
    for (auto def = callee; def != lam; def = def->as<App>()->callee())
        args.emplace_back(def->as<App>()->arg());
    std::ranges::reverse(args);

    auto level = lam;
    auto self  = true; // applying a chain to its own Vars unfolds a self-application or fixed-point reference
    for (auto a : args) {
        if (!defers(level)) return nullptr;
        self &= a == level->has_var();
        level = level->body()->as_mut<Lam>();
    }
    if (!level->is_set()) return nullptr;
    if (self && arg == level->has_var()) return level->body();
    if (level->filter() == lit_ff() || defers(level) || level->has_unset_curry()) return nullptr;

    // Decide before unfolding the outer levels: their copies contain the chain's recursive calls, which decide in turn.
    if (!args.empty() && (is_frozen() || !unfolds(lam, args, arg))) return nullptr;

    const Def* cur = lam;
    for (auto a : args)
        cur = cur->as<Lam>()->reduce_body(a);

    if (auto imm = cur->isa_imm<Lam>()) return imm->body();
    auto l   = cur->as_mut<Lam>();
    auto var = l->has_var();
    if (!var) return l->filter() == lit_tt() ? l->body() : nullptr;
    if (is_frozen()) return cached_reduct(var, arg, 0) == lit_tt() ? cached_reduct(var, arg, 1) : nullptr;
    if (args.empty() && reduce(var, arg, 0) != lit_tt()) return nullptr;

    // Re-entering a body that is still being reduced for this very arg would not terminate.
    auto i    = move_.substs.find({var, arg});
    auto body = i != move_.substs.end() ? i->second->ops()[1] : nullptr;
    if (body == Filling) return nullptr;
    if (body) return reduce(var, arg, 1);
    if (data_.pe_depth == flags().pe_fuel)
        return fail(
            callee->blame("partial evaluation of `{}` ran out of fuel", l)
                .n("nested more than {} partial evaluations; raise the limit with `--pe-fuel`", flags().pe_fuel),
            recover_codom(l->type()->as<Pi>(), arg));
    log().d("partially evaluate `{} ({})`", l, arg);
    auto _ = fe::Restore(data_.pe_depth, data_.pe_depth + 1);
    return reduce(var, arg, 1);
}

bool World::unfolds(Lam* lam, Defs args, const Def* arg) {
    auto rw = VarRewriter(*this);
    for (auto a : args) {
        if (auto v = lam->has_var()) rw.add(v, a);
        lam = lam->body()->as_mut<Lam>();
    }
    if (auto v = lam->has_var()) rw.add(v, arg);
    return rw.rewrite(lam->filter()) == lit_tt();
}

bool World::defers(Lam* lam) {
    // Only a filter that depends on the arguments decides differently once the chain is fully applied.
    // A chain that is not known to be recursive unfolds level by level without risk.
    return lam->is_set() && lam->filter() == lit_tt() && lam->has_dynamic_filter() && is_recursive(lam) == true;
}

const Def* World::force(const Def* def) {
    auto app = def->isa<App>();
    if (!app) return def;
    auto lam = force(app->callee())->isa_mut<Lam>();
    if (!lam || !defers(lam)) return def;
    return lam->reduce_body(app->arg());
}

std::optional<bool> World::is_recursive(Def* mut) {
    if (auto res = fe::lookup(move_.recursive, mut)) return *res;

    // A mutable is set once, so both a cycle and a complete search without one are final.
    auto todo     = fe::DFSWorklist<MutSet>{mut};
    auto complete = mut->is_set();
    while (!todo.empty())
        for (auto dep : todo.pop()->deps())
            for (auto m : dep->local_muts()) {
                if (m == mut) return move_.recursive[mut] = true;
                if (Hole::isa_unset(m) || !todo.push(m)) continue;
                if (!m->is_set()) complete = false;
            }
    if (complete) return move_.recursive[mut] = false;
    return {};
}

const Rule* World::rule(const Rho* rho, const Def* meta, const Def* lhs, const Def* guard, const Def* rhs) {
    return unify<Rule>(rho, meta, lhs, Rule::check_guard(guard), rhs);
}

const Def* World::fire(const Def* callee, const Def* arg) {
    callee = callee->zonk();
    arg    = arg->zonk();
    if (auto t = callee->type(); t && t->zonk()->isa<Poison>()) return poison();

    auto rho = callee->isa_type<Rho>();
    if (!rho)
        return fail(
            callee->blame("callee is not a rewrite rule").n("callee `{}` has type `{}`", callee, type_of(callee)));

    auto new_arg = Check::coerce(rho->dom(), arg);
    if (!new_arg)
        return fail(arg->blame("argument is not assignable to the rule's domain")
                        .n("expected `{}`, got `{}`", rho->dom(), type_of(arg)),
                    recover_codom(rho));

    arg    = new_arg->zonk();
    callee = callee->zonk();
    rho    = callee->isa_type<Rho>();
    if (!rho) return poison();
    if (data_.poison_used && (callee->has_poison() || arg->has_poison() || rho->has_poison()))
        return poison(recover_codom(rho, arg));
    if (auto rule = callee->isa<Rule>())
        if (auto res = rule->fire(arg)) return res;
    return unify<Fire>(rho->reduce_codom(arg)->zonk(), callee, arg);
}

const Def* World::raw_app(const Def* type, const Def* callee, const Def* arg) {
    type   = type->zonk();
    callee = callee->zonk();
    arg    = arg->zonk();

    auto [axm, curry, trip] = Axm::next(callee);
    return raw_app(axm, curry, trip, type, callee, arg);
}

const Def* World::raw_app(const Axm* axm, u8 curry, u8 trip, const Def* type, const Def* callee, const Def* arg) {
    if (auto inhabitant = this->inhabitant(type)) return inhabitant;
    return unify<App>(axm, curry, trip, type, callee, arg);
}

const Pi* World::pi(const Def* dom, const Def* codom, bool implicit) {
    dom   = check_type_op(dom);
    codom = check_type_op(codom);
    return unify<Pi>(Pi::infer(dom, codom), dom, codom, implicit);
}

const Rho* World::rho(const Def* dom, const Def* codom) {
    dom   = check_type_op(dom);
    codom = check_type_op(codom);
    return unify<Rho>(Rho::infer(dom, codom), dom, codom);
}

const Def* World::sigma(Defs ops) {
    auto n = ops.size();
    if (n == 0) return sigma();
    if (n == 1) return ops[0]->zonk();

    auto zops = Def::zonk(ops);
    for (auto& op : zops)
        op = check_type_op(op);
    if (auto uni = Check::is_uniform(zops)) return arr(n, uni);
    return unify<Sigma>(Sigma::infer(*this, zops), zops);
}

static const Def* infer_tuple_type(World& w, DefVec& ops) {
    for (auto& op : ops) {
        if (op->type() || op->isa<Type>()) continue;
        if (op->isa<Level>()) {
            op = w.fail(op->blame("`Level` has no type and cannot be a tuple element"));
            continue;
        }
        static constexpr auto msg = "a tuple element projects out of a mutable that is not set yet";
        auto ex                   = op->isa<Extract>();
        op = w.fail(ex && ex->tuple()->type() ? ex->tuple()->blame(msg) : w.error().e(w.get_loc(), msg));
    }
    return Tuple::infer(w, ops);
}

const Def* World::tuple(Defs ops) {
    auto n = ops.size();
    if (n == 0) return tuple();
    if (n == 1) return ops[0]->zonk();

    auto zops  = Def::zonk(ops);
    auto sigma = infer_tuple_type(*this, zops)->zonk();
    if (sigma->isa<Poison>()) return poison();
    // An immutable Sigma means the ops' types differ, so the ops can't be uniform either.
    auto t     = tuple(sigma, zops, !sigma->isa_imm<Sigma>());
    auto new_t = Check::coerce(sigma, t);
    if (!new_t) return fail(t->blame("tuple of type `{}` is not assignable to inferred type `{}`", type_of(t), sigma));

    return new_t;
}

const Def* World::tuple(const Def* type, Defs ops) {
    type      = type->zonk();
    auto zops = Def::zonk(ops);
    if (type->isa<Poison>()) {
        if (zops.size() == 1) {
            auto elem = zops.front();
            if (auto t = elem->type()) return poison(t);
            if (elem->isa<Type>()) return poison(elem->unfold_type());
            return poison();
        }
        return poison(infer_tuple_type(*this, zops));
    }
    auto t = tuple(type, zops, true);
    if (auto tup = t->isa<Tuple>(); tup && !check_tuple(tup)) return poison(type);
    return t;
}

const Def* World::tuple(const Def* type, Defs ops, bool may_be_uniform) {
    // TODO type-check type vs inferred type
    auto n = ops.size();
    if (!type->isa_mut<Sigma>()) {
        if (n == 0) return tuple();
        if (n == 1) return ops[0];
        if (may_be_uniform)
            if (auto uni = Check::is_uniform(ops)) return pack(n, uni);
    }

    // eta rule for tuples: (extract(tup, 0), extract(tup, 1), extract(tup, 2)) -> tup
    if (auto ex0 = n != 0 ? ops[0]->isa<Extract>() : nullptr) {
        auto tup = ex0->tuple();
        bool eta = tup->type() == type;
        for (size_t i = 0; i != n && eta; ++i) {
            auto ex = ops[i]->isa<Extract>();
            auto id = ex ? Lit::isa(ex->index()) : std::nullopt;
            eta     = ex && id && *id == u64(i) && ex->tuple() == tup;
        }

        if (eta) return tup;
    }

    return unify<Tuple>(type, ops);
}

bool World::check_tuple(const Tuple* t) {
    auto type = t->type();
    auto n    = t->num_ops();
    if (!type->isa<Sigma>() && !type->isa<Arr>()) return true;
    if (auto a = Lit::isa(type->arity()); a && *a != n) {
        fail(t->blame("tuple has {} elements but its type `{}` has arity `{}`", n, type, type->arity()));
        return false;
    }

    bool ok = true;
    for (size_t i = 0; i != n; ++i) {
        auto expected = component(type, t->ops(), n, i);
        auto op       = t->op(i);
        if (!Check::coerce(expected, op) && !is_lenient()) {
            fail(op->blame("tuple element is not assignable to its type")
                     .n("expected `{}`, got `{}` in `{}`", expected, type_of(op), type));
            ok = false;
        }
    }
    return ok;
}

const Def* World::component(const Def* type, Defs parts, size_t n, size_t i) {
    if (auto [sigma, var] = type->isa_binder<Sigma>(); var) {
        if (auto op = sigma->op(i); !op->has_free_var(var)) return op;
        auto args = DefVec(n, [&](size_t k) { return k < parts.size() ? parts[k] : var->proj(n, k); });
        return reduce(var, tuple(args), i);
    }
    if (auto arr = type->isa_imm<Arr>()) return arr->elem();
    return type->proj(n, i);
}

const Def* World::tuple(Sym sym) {
    return tuple(DefVec(sym, [this](char c) { return lit_i8(c); }));
}

const Def* World::extract(const Def* d, const Def* index_) {
    if (!d || !index_) return nullptr; // can happen if frozen
    d = d->zonk();
    if (auto t = d->type(); t && t->zonk()->isa<Poison>()) return poison();

    auto index = check_index(index_->zonk());
    if (!index) return nullptr;
    if (Poison::isa_untyped(*index)) return poison();
    if (index.is_dim()) return extract1(d, *index);

    auto r = index.rank();
    if (!r) return extract_fused(d, index); // a dynamic rank has no axes to fold one by one
    if (*r == 0) return d;                  // the index folded away entirely, i.e. `d` is its own only element

    // Fold from the left as far as `d` allows; whatever is left stays *fused*, mirroring `«a, b; T»`.
    for (nat_t i = 0; i != *r; ++i) {
        auto c    = index[i];
        auto next = extract1(d, c);
        if (!next) return nullptr;
        if (auto ex = next->isa<Extract>(); ex && ex->tuple() == d && ex->index() == c)
            return extract_fused(d, index.drop(i));
        d = next;
    }

    return d;
}

/// Validates @p index and folds its literal size-1 axes away, mirroring the ones World::seq folds out of a shape:
/// `d#(i, 0₁, k)` ≡ `d#(i, k)`. A *scalar* index is left alone - its `Idx 1` carve-out for mutable 1-tuples still
/// applies - and so is a dynamic rank, which has no axes to inspect.
Shape World::check_index(const Def* index) {
    auto type = index->unfold_type(); // nullptr for Level, which the diagnostic below reports
    if (type && type->zonk()->isa<Poison>()) return poison();
    if (type && Idx::isa(type)) return index;
    if (!type || !Shape::isa_indices(type)) {
        if (data_.poison_used && type && type->has_poison()) return Shape(poison());
        auto& err = index->blame("index must be of `Idx` type but is of type `{}`", type_of(index));
        if (auto l = Lit::isa(index); l && type == type_nat())
            err.n("a bare literal is a `Nat`; an index literal carries its arity, e.g. `{}_{}` for an `Idx {}`", *l,
                  *l + 1, *l + 1);
        return Shape(fail(err));
    }
    return Shape(index).fold();
}

const Def* World::drop(const Seq* s, nat_t k) {
    auto shape = s->shape();
    auto r     = shape.rank();
    if (!r || k > *r || s->has_var()) return nullptr; // a dependent shape needs an index; cf. World::peel
    if (k == *r) return s->body();
    if (is_frozen()) return nullptr; // splitting a fused shape builds the sub-Seq
    return seq(s->is_intro(), shape.drop(k), s->body());
}

const Def* World::peel(const Seq* seq, const Def* index) {
    if (!index) return nullptr; // can happen if frozen
    auto shape = seq->shape();
    auto rank  = shape.rank();
    auto k     = Shape(index).rank();
    if (!rank || !k || *k >= *rank) return seq->reduce_body(index); // the index covers every axis
    if (!seq->has_var()) return drop(seq, *k);
    if (is_frozen()) return nullptr; // splitting a fused shape builds the sub-Seq

    // Dependent: the leading axes come from @p index, the trailing ones from the result's own index.
    return mut_shaped(seq, shape.drop(*k), seq->body()->unfold_type(),
                      [&](Seq* res) { return seq->reduce_body(*(Shape(index) + res->var())); });
}

const Def* World::fuse(Seq* seq) {
    auto outer = seq->shape();
    auto inner = seq->body() ? seq->body()->zonk()->isa<Seq>() : nullptr;
    auto var   = seq->has_var();
    // A ragged nest - one whose inner extents depend on the outer index - has no fused shape to spell them in.
    if (!inner || inner->node() != seq->node() || (var && inner->shape()->has_free_var(var))) return seq->zonk_mut();

    auto ro    = outer.rank();
    auto shape = outer + inner->shape();
    if (!ro || !shape) return seq->zonk_mut();

    // The fused index supplies both levels: its leading `ro` axes replace the outer one, the rest the inner.
    return mut_shaped(seq, shape, inner->body()->unfold_type(), [&](Seq* res) {
        auto v = Shape(res->var());
        return seq->reduce_body(*v.take(*ro))->as<Seq>()->reduce_body(*v.drop(*ro));
    });
}

const Def* World::type_indices(Shape shape) {
    if (data_.poison_used && shape->has_poison()) return poison();
    if (shape.is_dim()) return type_idx(*shape);
    if (auto r = shape.rank()) return sigma(shape->projs(*r, [this](const Def* e) { return type_idx(e); }));

    // `«i: r; Idx (s#i)»` - a dynamic rank cannot spell out its axes.
    if (is_frozen()) return nullptr;
    auto res = mut_arr(type())->set_shape(shape->arity());
    return res->set_body(type_idx(extract(*shape, res->var())))->zonk_mut();
}

/// Builds `d#index` for a multi-dimensional @p index that does not fold any further.
const Def* World::extract_fused(const Def* d, Shape index) {
    if (index.is_dim()) return extract1(d, *index);

    // An index reaching past `d`'s own shape continues through the element type - `«2; [Nat, Bool]»` is rank 1,
    // yet `t#(i, j)` is still `t#i#j`. Split it at the boundary, so each Extract matches the shape it indexes.
    auto ri = index.rank();
    auto rt = own_rank(d->unfold_type());
    if (ri && rt && *ri > *rt && !is_frozen()) return extract(extract_fused(d, index.take(*rt)), *index.drop(*rt));

    // `d#is ← val` then `#is` -> `val`; cf. the same rule in World::extract1
    if (auto insert = d->isa<Insert>(); insert && insert->index() == *index) return insert->value();
    auto elem_t = nary_elem_type(d, index);
    if (!elem_t) return nullptr;
    if (elem_t->isa<Poison>()) return poison();
    if (d->isa<Poison>() || (data_.poison_used && index->has_poison())) return poison(elem_t);
    return unify_elim<Extract>(elem_t, d, *index);
}

/// Type-checks a *scalar* @p index of `Idx size` against @p type.
/// @returns `true` if the axis has folded out of @p type - `«1; T»` ≡ `T` - so that `d#index` *is* `d` and
/// `d#index ← val` replaces all of it, or `std::nullopt` on poison or arity mismatch.
std::optional<bool> World::is_folded_axis(const Def* type, const Def* index, const Def* size) {
    if (!size) return std::nullopt;
    size = size->zonk();
    if (type->isa<Poison>() || size->isa<Poison>()) return std::nullopt;
    auto is_folded = [&] {
        if (Lit::isa(size) != 1) return false;
        // A *mutable* Sigma may be a genuine 1-tuple and still needs a real Extract/Insert; TODO mutable Arr?
        auto sigma = type->isa_mut<Sigma>();
        return !sigma || sigma->num_ops() != 1;
    };
    if (is_folded()) return true;

    if (!Check::alpha(type->arity(), size)) {
        fail(index->blame("index does not fit within arity `{}`", type->arity()));
        return std::nullopt;
    }
    size = size->zonk();
    if (size->isa<Poison>()) return std::nullopt;
    return is_folded();
}

std::optional<bool>
World::check_dyn_sigma(const Def* d, const Sigma* sigma, const Def* index, bool is_insert, DefVec* out) {
    auto n  = sigma->num_ops();
    auto ts = DefVec(n);
    if (auto var = sigma->has_var()) {
        for (size_t i = 0; i != n; ++i)
            if (!(ts[i] = is_frozen() ? cached_reduct(var, d, i) : reduce(var, d, i))) return std::nullopt;
    } else {
        ts.assign(sigma->ops().begin(), sigma->ops().end());
    }
    auto levels  = DefVec();
    bool unknown = false;
    for (auto t : ts) {
        auto u = t->unfold_type();
        if (u) u = u->zonk();
        if (!u) {
            if (is_frozen() && t->isa<Type>()) return std::nullopt;
            unknown = true;
        } else if (u->isa<Poison>()) {
            unknown = true;
        } else {
            levels.emplace_back(u);
        }
    }
    // Otherwise, the type of `(ts)#index` would again be a dynamic Extract - one level up, ad infinitum.
    if (!levels.empty() && !Check::is_uniform(levels)) {
        fail(index->blame("cannot {} dynamically {} `{}`: its components live on different type levels",
                          is_insert ? "insert" : "extract", is_insert ? "into" : "from", sigma));
        return false;
    }
    if (unknown) return false;
    if (out) *out = std::move(ts);
    return true;
}

const Def* World::extract1(const Def* d, const Def* index) {
    auto index_ty = index->unfold_type();
    auto size     = Idx::isa(index_ty);
    if (!size) return poison();

    auto type = d->unfold_type();
    if (!type) return fail(d->blame("`Level` has no type and hence no elements to extract"));
    type = type->zonk(); // a Var's type may still be a since-resolved Hole of its binder

    if (size->isa<Poison>()) return poison();
    auto folded = is_folded_axis(type, index, size);
    if (!folded) return poison();
    if (*folded) return index->isa<Poison>() ? poison(type) : d;

    auto lidx = Lit::isa<size_t>(index);
    if (d->isa<Poison>() || index->isa<Poison>()) {
        if (auto arr = type->isa<Arr>()) {
            if (index->isa<Poison>() && !arr->is_set()) return poison();
            auto elem = peel(arr, index);
            return elem ? poison(elem) : nullptr;
        }

        if (auto sigma = type->isa<Sigma>()) {
            if (lidx && *lidx < sigma->num_ops()) {
                auto elem_t = sigma->op(*lidx);
                if (auto var = sigma->has_var(); var && elem_t->has_free_var(var)) {
                    auto t = is_frozen() ? cached_reduct(var, d, *lidx) : reduce(var, d, *lidx);
                    return t ? poison(t) : nullptr;
                }
                return poison(elem_t);
            }
            if (index->isa<Poison>() || sigma->has_var()) return poison();
        }
    }

    if (auto pack = d->isa<Pack>()) {
        if (pack->shape().is_fused()) return peel(pack, index); // one axis off a fused Pack yields a sub-Pack
        return pack->reduce_body(index);
    }

    // extract(insert(x, index, val), index) -> val
    if (auto insert = d->isa<Insert>()) {
        if (index == insert->index()) return insert->value();
    }

    // `(t#is)#j` -> `t#(is, j)`: the maximal-rank Extract into one fused Arr is the normal form.
    if (auto ex = is_frozen() ? nullptr : d->isa<Extract>())
        if (auto is = fused_index(ex->tuple(), ex->index(), index)) return extract_fused(ex->tuple(), is);

    if (lidx) {
        // A Hole only tuplefies into a known number of components; a dynamic rank leaves a symbolic Extract.
        if (auto hole = d->isa_mut<Hole>())
            if (auto n = Idx::isa_lit(index_ty)) d = hole->tuplefy(*n);
        if (auto tuple = d->isa<Tuple>()) return tuple->op(*lidx);

        // extract(insert(x, j, val), i) -> extract(x, i) where i != j (guaranteed by rule above)
        if (auto insert = d->isa<Insert>()) {
            if (insert->index()->isa<Lit>()) return extract(insert->tuple(), index);
        }

        if (auto sigma = type->isa<Sigma>()) {
            if (auto var = sigma->has_var()) {
                if (d == var) return unify_elim<Extract>(sigma->op(*lidx), d, index); // `var -> var` is the identity
                // Frozen, only an already cached reduct can be replayed - rewriting would create nodes.
                if (is_frozen()) {
                    auto t = cached_reduct(var, d, *lidx);
                    return t ? unify_elim<Extract>(t, d, index) : nullptr;
                }
                return unify_elim<Extract>(reduce(var, d, *lidx), d, index);
            }

            return unify_elim<Extract>(sigma->op(*lidx), d, index);
        }
    }

    const Def* elem_t;
    if (auto arr = type->isa<Arr>()) {
        elem_t = peel(arr, index);
    } else {
        auto sigma = type->isa<Sigma>();
        if (!sigma) {
            if (data_.poison_used && (type->has_poison() || size->zonk()->has_poison())) return poison();
            return fail(index->blame("index does not fit within arity `{}`", type->arity()));
        }
        elem_t = nullptr;
        // «(a_0, ..., a_{n-1})#index; body» is more precise than the join if all ops are Arrs of the same body.
        if (sigma->isa_imm()) {
            const Def* body = nullptr;
            auto extents    = DefVec();
            for (auto op : sigma->ops()) {
                auto op_arr = op->zonk()->isa<Arr>();
                if (!op_arr || (body && op_arr->body()->zonk() != body)) {
                    extents.clear();
                    break;
                }
                body = op_arr->body()->zonk();
                extents.emplace_back(*op_arr->shape());
            }
            if (!extents.empty()) elem_t = this->arr(extract(tuple(extents), index), body);
        }
        if (!elem_t && sigma->num_ops() == 0) elem_t = bot(this->type<0>());
        if (!elem_t) {
            auto ts = DefVec();
            auto ok = check_dyn_sigma(d, sigma, index, false, &ts);
            if (!ok) return nullptr;
            if (!*ok) return poison();
            elem_t = extract(tuple(ts), index);
        }
    }

    if (index->isa<Top>()) {
        if (auto hole = Hole::isa_unset(d)) {
            auto elem_hole = mut_hole(elem_t);
            hole->set(pack(size, elem_hole));
            return elem_hole;
        }
    }

    assert(d);
    if (d->isa<Poison>() || index->isa<Poison>()) return poison(elem_t);
    return unify_elim<Extract>(elem_t, d, index);
}

const Def* World::insert(const Def* d, const Def* index_, const Def* val) {
    d         = d->zonk();
    val       = val->zonk();
    auto type = d->unfold_type();
    if (!type) return fail(d->blame("`Level` has no type and hence no elements to insert into"));
    type = type->zonk();
    if (type->isa<Poison>()) return poison();
    auto index = check_index(index_->zonk());
    if (!index) return nullptr;
    if (Poison::isa_untyped(*index)) return poison(type);

    // `d#(i, j, k) ← val` stays *fused* unless the outermost write rebuilds an aggregate on the spot.
    if (!index.is_dim()) {
        auto r = index.rank();
        // The index folded away entirely, so the write replaces all of `d`.
        if (r && *r == 0) return assign_or_fail(type, val);

        // A write deeper than `d`'s own shape reads down to the boundary and writes the levels back out;
        // cf. World::extract_fused. So does one whose outermost write rebuilds an aggregate.
        auto rt  = own_rank(type);
        auto cut = r && rt && *r > *rt                                            ? rt
                 : r && insert_rebuilds(d, index[0], flags().scalarize_threshold) ? std::optional<nat_t>(1)
                                                                                  : std::nullopt;
        if (cut) {
            auto head = *index.take(*cut);
            return insert(d, head, insert(extract(d, head), *index.drop(*cut), val));
        }

        auto elem_t = nary_elem_type(d, index);
        if (!elem_t) return nullptr;
        if (elem_t->isa<Poison>()) return poison(type);
        auto new_val = assign_or_fail(elem_t, val);
        if (d->isa<Poison>() || (data_.poison_used && index->has_poison())) return poison(type);

        // `d#is ← (d#is)#js ← val` -> `d#(is, js) ← val`; cf. the scalar path below, which reaches this
        // through World::extract's per-axis loop - the fused path has none, so it needs the rule itself.
        if (auto inner = is_frozen() ? nullptr : new_val->isa<Insert>())
            if (auto ex = inner->tuple()->isa<Extract>(); ex && ex->tuple() == d && ex->index() == *index)
                if (auto is = fused_index(d, *index, inner->index())) return insert(d, *is, inner->value());

        // `d#is ← d#is` -> `d` and `(d#is ← y)#is ← val` -> `d#is ← val`; cf. the scalar path below
        if (auto ex = new_val->isa<Extract>(); ex && ex->tuple() == d && ex->index() == *index) return d;
        if (auto insert = d->isa<Insert>(); insert && insert->index() == *index) d = insert->tuple();
        if (auto inhabitant = this->inhabitant(d->type())) return inhabitant;
        return unify<Insert>(d, *index, new_val);
    }

    auto index_ty = index->unfold_type();
    auto size     = Idx::isa(index_ty);
    if (!size || size->isa<Poison>()) return poison(type);
    auto lidx = Lit::isa(*index);

    auto folded = is_folded_axis(type, *index, size);
    if (!folded) return poison(type);
    if (*folded) {
        auto res = assign_or_fail(type, val); // the write replaces all of `d`
        return index->isa<Poison>() ? poison(type) : res;
    }
    if (!type->isa<Arr>() && !type->isa<Sigma>()) {
        if (data_.poison_used && (type->has_poison() || size->zonk()->has_poison())) return poison(type);
        return fail(index->blame("index does not fit within arity `{}`", type->arity()), type);
    }
    // A Sigma needs a literal index to name the component; an Arr peels to an element type at any index.
    if (auto arr = type->isa<Arr>()) {
        if (index->isa<Poison>() && !arr->is_set()) return poison(type);
        if (auto elem = peel(arr, *index)) val = assign_or_fail(elem, val);
    } else if (lidx) {
        val = assign_or_fail(type->proj(Lit::as(size), *lidx), val);
    } else if (!index->isa<Poison>() && (!d->isa<Poison>() || !type->as<Sigma>()->has_var())) {
        auto ok = check_dyn_sigma(d, type->as<Sigma>(), *index, true);
        if (!ok) return nullptr;
        if (!*ok) return poison(type);
    }
    if (d->isa<Poison>() || index->isa<Poison>()) return poison(type);
    // The only `Idx 1` left is a mutable 1-tuple; d could be mut - that's why the tuple ctor is needed.
    if (Lit::isa(size) == 1) return tuple(d, {val});

    // insert((a, b, c, d), 2, x) -> (a, b, x, d)
    if (auto t = d->isa<Tuple>(); t && lidx) {
        auto new_ops           = DefVec(t->ops().begin(), t->ops().end());
        new_ops[size_t(*lidx)] = val;
        return tuple(type, new_ops);
    }

    // insert(‹4; x›, 2, y) -> (x, x, y, x)
    if (auto pack = d->isa<Pack>())
        if (auto a = pack->unrolls(*index, flags().scalarize_threshold)) {
            auto new_ops           = DefVec(size_t(*a), pack->body());
            new_ops[size_t(*lidx)] = val;
            return tuple(type, new_ops);
        }

    // `d#i ← (d#i)#js ← val` -> `d#(i, js) ← val`: the dual of the Extract fusion in World::extract1, and what
    // keeps the read-modify-write chain a *single* write. The aggregate-rebuilding rules above win over it.
    if (auto inner = is_frozen() ? nullptr : val->isa<Insert>())
        if (auto ex = inner->tuple()->isa<Extract>(); ex && ex->tuple() == d && ex->index() == *index)
            if (auto is = fused_index(d, *index, inner->index())) return insert(d, *is, inner->value());

    // insert(d, index, d#index) -> d
    if (auto ex = val->isa<Extract>())
        if (ex->tuple() == d && ex->index() == *index) return d;

    // insert(insert(x, index, y), index, val) -> insert(x, index, val)
    if (auto insert = d->isa<Insert>()) {
        if (insert->index() == *index) d = insert->tuple();
    }

    if (auto inhabitant = this->inhabitant(d->type())) return inhabitant;
    return unify<Insert>(d, *index, val);
}

const Def* World::seq(bool is_pack, Shape shape, const Def* body) {
    if (!shape) return nullptr;
    shape         = shape.zonk();
    body          = body->zonk();
    auto shape_ty = shape->unfold_type();
    if (shape_ty) shape_ty = shape_ty->zonk();

    // A literal extent beyond 1 is a well-formed shape that neither folds nor empties.
    auto n   = Lit::isa(*shape);
    auto lit = n && *n >= 2 && shape_ty == type_nat();
    if (!lit) {
        if (data_.poison_used && shape_ty && shape_ty->has_poison()) return poison();
        if (!shape_ty || !Shape::isa_extents(shape_ty))
            return fail(shape->blame("expected a shape but got a value of type `{}`", type_of(*shape)));
        if (data_.poison_used && shape->has_poison()) return poison();

        // `«1; T»` ≡ `T`, mirroring `[T]` ≡ `T`, so a literal size-1 axis folds out of the shape.
        shape = shape.fold();

        if (auto r = shape.rank()) {
            if (*r == 0) return body;
            // A literal-`0` extent empties everything below it: `«2, 0, 3; T»` is `«2; []»`, not `[]`.
            for (nat_t i = 0; i != *r; ++i)
                if (Shape::extent(shape[i]) == 0) return seq(is_pack, shape.take(i), prod(is_pack));
        }
    }

    auto body_t = body->unfold_type();
    if (!body_t) return fail(body->blame("`Level` has no type and cannot be {} body", is_pack ? "a pack" : "an array"));
    if (body_t->isa<Poison>()) return poison();
    if (is_pack && body->isa<Poison>()) {
        auto type = arr(shape, body_t);
        return type ? poison(type) : nullptr;
    }
    if (body->isa<Poison>() && !body_t->isa<Type>()) return poison();

    // `«a; «b; T»»` ≡ `«a, b; T»` - the very compression that already makes `«3; T»` out of `[T, T, T]`,
    // one level up. A *mutable* body binds an index the fused shape could not express, so it stops fusion.
    if (auto inner = body->isa_imm<Seq>(); inner && inner->is_intro() == is_pack)
        if (auto fused = shape + inner->shape()) return seq(is_pack, fused, inner->body());

    if (is_pack) return unify<Pack>(arr(shape, body_t), *shape, body);
    return unify<Arr>(body_t, *shape, body);
}

const Def* World::seq(bool is_pack, Defs shape, const Def* body) {
    if (shape.empty()) return body;
    return seq(is_pack, tuple(shape), body);
}

const Def* World::checked_lit(const Def* type, flags_t val) {
    if (!type) return nullptr;
    type = type->zonk();
    if (type->isa<Poison>()) return poison();

    if (auto size = Idx::isa(type)) {
        if (auto s = Lit::isa(size)) {
            // `0` stays a placeholder even of the empty `Idx 0`, since a symbolic size may turn out to be `0`.
            if (val != 0 && val >= *s)
                return fail(type->blame("index `{}` does not fit within arity `{}`", val, size), type);
        } else if (val != 0) { // 0 of any size is allowed
            return fail(type->blame("cannot create literal `{}` of `Idx {}` as size is unknown", val, size), type);
        }
    }

    return unify<Lit>(type, val);
}

const Lit* World::lit(const Def* type, flags_t val) {
    if (!type) return nullptr;
    auto _   = fe::Restore(state_.pod.recovering, false);
    auto res = checked_lit(type, val);
    return res ? res->as<Lit>() : nullptr;
}

/*
 * set
 */

template<bool Up>
const Def* World::ext(const Def* type) {
    type = type->zonk();
    if (type->isa<Poison>()) return poison();

    if (auto arr = type->isa<Arr>()) return pack(arr->shape(), ext<Up>(arr->body()));
    if (auto sigma = type->isa<Sigma>())
        return tuple(sigma, DefVec(sigma->ops(), [this](const Def* op) { return ext<Up>(op); }));
    return unify<TExt<Up>>(type);
}

const Def* World::inj(const Def* type, const Def* value) {
    type  = type->zonk();
    value = value->zonk();
    if (type->isa<Poison>()) return poison();

    if (type->isa<Variant>())
        return fail(value->blame("injecting into variant type `{}` requires the index of a case", type));
    if (type->isa<Nom>()) return name(type, value);
    return fail(value->blame("cannot inject into `{}`, which is not a nominal type", type));
}

const Def* World::inj(const Def* type, nat_t index, const Def* value) {
    type  = type->zonk();
    value = value->zonk();
    if (type->isa<Poison>()) return poison();

    if (auto nom = type->isa<Nom>()) {
        auto inner = inj(nom->op(), index, value);
        if (inner->isa<Poison>()) return poison(nom);
        return unify<Name>(nom, inner);
    }
    auto variant = type->isa<Variant>();
    if (!variant) return fail(value->blame("cannot inject into case {} of non-variant type `{}`", index, type));
    if (index >= variant->num_ops())
        return fail(
            value->blame("variant type `{}` has {} cases but case {} was requested", type, variant->num_ops(), index),
            type);
    if (auto v = Check::coerce(variant->op(size_t(index)), value)) return unify<Inj>(type, v, flags_t(index));
    return fail(value->blame("value is not assignable to case {} of variant type `{}`", index, type)
                    .n("expected `{}`, got `{}`", variant->op(size_t(index)), type_of(value)),
                type);
}

const Def* World::variant(Defs ops) {
    auto zops = Def::zonk(ops);
    for (auto& op : zops)
        op = check_type_op(op);
    auto kind = Variant::infer(*this, zops);
    if (zops.empty()) return bot(kind);
    return unify<Variant>(kind, zops);
}

const Def* World::match(Defs ops_) {
    auto ops = Def::zonk(ops_);
    if (ops.size() == 1) return ops.front();

    auto scrutinee = ops.front();
    auto arms      = ops.span().subspan(1);
    auto scrut_t   = scrutinee->unfold_type();
    if (!scrut_t) return fail(scrutinee->blame("scrutinee of a match expression has no type"));

    scrut_t      = scrut_t->zonk();
    auto variant = scrut_t->isa<Variant>();
    if (!variant && !scrut_t->isa<Poison>())
        return fail(
            scrutinee->blame("scrutinee of a match expression is of type `{}` but must be of variant type", scrut_t));
    if (variant && arms.size() != variant->num_ops())
        return fail(scrutinee->blame("match expression has {} arms but variant type has {} cases", arms.size(),
                                     variant->num_ops()));

    const Def* type = nullptr;
    bool incomplete = !variant || scrutinee->isa<Poison>();
    for (size_t i = 0, e = arms.size(); i != e; ++i) {
        auto arm   = arms[i];
        auto arm_t = arm->unfold_type();
        if (arm_t) arm_t = arm_t->zonk();
        if (arm_t && arm_t->isa<Poison>()) {
            incomplete = true;
            continue;
        }
        auto pi = arm_t ? arm_t->isa<Pi>() : nullptr;
        if (!pi) {
            fail(arm->blame("arm of a match expression does not have a function type but has type `{}`", type_of(arm)));
            incomplete = true;
            continue;
        }
        if (arm->isa<Poison>()) incomplete = true;
        if (variant && !Check::alpha(pi->dom(), variant->op(i))) {
            fail(arm->blame("domain type `{}` of match-expression arm does not match variant case `{}`", pi->dom(),
                            variant->op(i)));
            incomplete = true;
            continue;
        }
        auto codom = pi->codom()->zonk();
        // A diverging arm fits any result type.
        if (codom->isa<Bot>()) continue;
        if (!type || type->isa<Poison>())
            type = codom;
        else if (!Check::alpha(type, codom)) {
            fail(arm->blame("codomain `{}` of match-expression arm differs from `{}` of the preceding arms", codom,
                            type),
                 type);
            incomplete = true;
            continue;
        }
    }
    if (incomplete) return poison(type);
    if (!type) type = arms.front()->isa_type<Pi>()->codom()->zonk();
    if (auto inj = scrutinee->isa<Inj>()) return app(arms[inj->index()], inj->value());
    return unify_elim<Match>(type, ops);
}

const Def* World::single(const Def* op) {
    op = op->zonk();
    if (auto t = op->unfold_type()) {
        if (t->zonk()->isa<Poison>()) return poison();
        if (auto tt = t->unfold_type()) {
            if (tt->zonk()->isa<Poison>()) return poison();
            return unify<Single>(tt, op);
        }
    }
    return fail(op->blame("operand is too high in the universe hierarchy to inhabit a singleton type")
                    .n("a singleton type sits one level above its inhabitant, and nothing sits above `Level`"));
}

const Def* World::wrap(const Def* op) {
    op     = op->zonk();
    auto s = single(op);
    if (s->isa<Poison>()) return poison();
    return unify<Wrap>(s, op);
}

const Def* World::unwrap(const Def* op) {
    op = op->zonk();
    if (auto t = op->type(); t && t->zonk()->isa<Poison>()) return poison();
    if (auto single = op->isa_type<Single>()) return single->op();
    return fail(
        op->blame("operand of a singleton elimination is of type `{}` but must be of singleton type", type_of(op)));
}

const Def* World::nom(flags_t key, const Def* type) {
    type = type->zonk();
    if (type->isa<Poison>()) return poison();
    if (auto t = type->unfold_type()) return unify<Nom>(t, type, key);
    return fail(type->blame("`Level` cannot be wrapped in a nominal newtype"));
}

const Def* World::name(const Def* n, const Def* value) {
    n     = n->zonk();
    value = value->zonk();
    if (n->isa<Poison>()) return poison();
    auto nom = n->isa<Nom>();
    if (!nom) return fail(value->blame("cannot inject into non-nominal type `{}`", n));
    if (auto v = Check::coerce(nom->op(), value)) return unify<Name>(nom, v);
    return fail(value->blame("value is not assignable to nominal type `{}`", nom)
                    .n("expected `{}`, got `{}`", nom->op(), type_of(value)),
                nom);
}

const Def* World::struc(const Def* value) {
    value = value->zonk();
    if (auto t = value->type(); t && t->zonk()->isa<Poison>()) return poison();
    if (auto name = value->isa<Name>()) return name->op();
    if (auto nom = value->isa_type<Nom>())
        return value->isa<Poison>() ? poison(nom->op()) : unify_elim<Struc>(nom->op(), value);
    return fail(
        value->blame("operand of a nominal elimination is of type `{}` but must be of nominal type", type_of(value)));
}

Sym World::append_suffix(Sym symbol, std::string suffix) {
    auto name = symbol.str();
    if (auto pos = name.rfind(suffix); pos != std::string::npos) {
        auto end = pos + suffix.size();
        auto num = std::string_view(name).substr(end);
        if (num.empty()) return sym(name + "_1");
        if (num.size() > 1 && num[0] == '_'
            && std::ranges::all_of(num.substr(1), [](char c) { return std::isdigit((unsigned char)c); }))
            return sym(name.substr(0, end) + "_" + std::to_string(std::stoull(std::string(num.substr(1))) + 1));
    }
    return sym(name + suffix);
}

Defs World::reduce(const Var* var, const Def* arg) {
    auto mut = var->binder();
    auto off = mut->reduction_offset();
    auto n   = mut->num_ops() - off;
    auto ops = Defs(mut->ops().begin() + off, n);
    // `[var -> var]` is the identity and so is a substitution without an occurrence.
    if (var == arg || std::ranges::none_of(ops, [var](const Def* op) { return op->has_free_var(var); })) return ops;

    auto reduct = this->reduct(var, arg);
    auto rw     = std::optional<VarRewriter>(); // one rewriter for all slots: they share their sub-rewrites
    for (size_t i = 0; i != n; ++i) {
        auto& slot = reduct->ops()[i];
        assert(slot != Filling && "op requires its own reduction");
        if (slot) continue;
        if (!ops[i]->has_free_var(var)) {
            slot = ops[i];
            continue;
        }
        slot = Filling;
        if (!rw) rw.emplace(var, arg);
        slot = rw->rewrite(ops[i]);
    }

    return reduct->ops();
}

const Def* World::cached_reduct(const Var* var, const Def* arg, size_t i) {
    auto mut = var->binder();
    auto op  = mut->op(i + mut->reduction_offset());
    if (var == arg || (op && !op->has_free_var(var))) return op;

    if (auto it = move_.substs.find(std::pair{var, arg}); it != move_.substs.end())
        if (auto slot = it->second->ops()[i]; slot != Filling) return slot;
    return nullptr;
}

const Def* World::reduce(const Var* var, const Def* arg, size_t i) {
    auto mut = var->binder();
    auto off = mut->reduction_offset();
    auto op  = mut->op(i + off);
    if (var == arg) return op; // `[var -> var]` is the identity
    if (!op) fe::throwf("cannot reduce `{}`: operand {} is not set", mut, i + off);
    if (!op->has_free_var(var)) return op; // no occurrence: no Reduct, no VarRewriter

    auto& slot = reduct(var, arg)->ops()[i];
    assert(slot != Filling && "op requires its own reduction");
    if (!slot) {
        slot = Filling;
        // If this ever bites performance, share one VarRewriter per Reduct and free it once all its slots are filled.
        slot = VarRewriter(var, arg).rewrite(op);
    }

    return slot;
}

void World::for_each(bool elide_empty, std::function<void(Def*)> f) {
    auto queue = fe::BFSWorklist<MutSet>();
    for (auto mut : externals().muts())
        queue.push(mut);

    auto muts = fe::Vector<Def*>();
    while (!queue.empty()) {
        auto mut = queue.pop();
        if (mut->is_closed() && (!elide_empty || mut->is_set())) muts.emplace_back(mut);

        for (auto op : mut->deps())
            for (auto local_mut : op->local_muts())
                queue.push(local_mut);
    }

    for (auto mut : muts)
        f(mut);
}

/*
 * debugging
 */

#ifdef MIM_ENABLE_CHECKS

void World::breakpoint(u32 gid) { state_.breakpoints.emplace(gid); }
void World::watchpoint(u32 gid) { state_.watchpoints.emplace(gid); }

const Def* World::gid2def(u32 gid) {
    auto i = std::ranges::find_if(move_.sea, [=](auto def) { return def->gid() == gid; });
    if (i == move_.sea.end()) return nullptr;
    if (*i == data_.poison) return poison();
    return *i;
}

World& World::verify() {
    for (auto mut : externals().muts())
        assert(mut->is_closed() && mut->is_set());
    for (auto anx : annexes().defs())
        assert(anx->is_closed());
    assert(move_.levels.empty() && "postponed universe constraints must be solved via solve_levels");
    return *this;
}

#endif

#ifndef DOXYGEN
template const Def* World::ext<true>(const Def*);
template const Def* World::ext<false>(const Def*);
template const Def* World::app<true>(const Def*, const Def*);
template const Def* World::app<false>(const Def*, const Def*);
template const Def* World::implicit_app<true>(const Def*, const Def*);
template const Def* World::implicit_app<false>(const Def*, const Def*);
#endif

// Interning here - once per push - instead of in unify() keeps ~170k redundant Driver::dbg lookups per compile
// off the hot path: only a few thousand distinct Loc%s occur, yet every emitted Def wants one.
// Restore rolls both fields back together, so popping a scope never re-interns either.
World::ScopedLoc World::push(Loc loc) {
    auto& curr = state_.pod.curr_loc;
    if (loc == curr.loc) return ScopedLoc(curr); // nested emitters push the same Loc; don't re-intern it
    return ScopedLoc(curr, {loc, loc ? driver().dbg(Dbg(loc)) : DbgKey()});
}

} // namespace mim
