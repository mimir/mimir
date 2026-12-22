#include "mim/check.h"

#include <fe/assert.h>

#include "mim/rewrite.h"
#include "mim/rule.h"
#include "mim/world.h"

namespace mim {

bool Def::has_set_hole() const {
    for (auto mut : local_muts())
        if (Hole::isa_set(mut)) return true;
    return false;
}

const Def* Def::zonk() const {
    // A Hole needs special care: even when it is still unset, its *type* may have to be refreshed; see zonk_mut.
    if (isa_mut<Hole>()) return zonk_mut();
    return needs_zonk() ? world().zonker().rewrite(this) : this;
}

const Def* Def::zonk_mut() const {
    if (isa_mut<Hole>()) {
        auto root = repr();
        auto last = Hole::isa_unset(root);
        if (!last) return root->zonk();
        // The Hole is still unset, but its *type* may mention Hole%s that have been resolved in the meantime.
        // Refresh it; otherwise e.g. an `«?n; T»` type won't collapse to `T` after `?n` has been unified with `1`.
        if (auto t = last->type())
            if (auto new_t = t->zonk_mut(); new_t != t) last->set_type(new_t);
        return last;
    }

    if (!is_set()) return this;

    if (auto mut = isa_mut()) {
        for (auto def : deps())
            if (def->needs_zonk()) return world().zonker().rewire_mut(mut);

        if (auto imm = mut->immutabilize()) return imm;
        return this;
    }

    return zonk();
}

DefVec Def::zonk(Defs defs) {
    return DefVec(defs, [](const Def* def) { return def->zonk(); });
}

const Def* Def::repr_root() const {
    auto root = this;
    while (root->repr_)
        root = root->repr_;

    for (auto def = this; def != root;) {
        auto next  = def->repr_;
        def->repr_ = root;
        def        = next;
    }

    return root;
}

void Def::unite(const Def* other) const {
    auto r1 = repr(), r2 = other->repr();
    assert(!r1->isa_mut<Hole>() && !r2->isa_mut<Hole>() && "only Hole::set adds to the class of an unset Hole");
    if (r1 == r2) return;
    if (r1->gid() < r2->gid())
        r2->repr_ = r1;
    else
        r1->repr_ = r2;
}

/*
 * Hole
 */

Hole* Hole::set(const Def* op) {
    assert(op != this && !repr_);
    Def::set({op});
    repr_ = op->repr();
    return this;
}

const Def* Hole::tuplefy(nat_t n) {
    if (is_set()) return this;

    auto& w    = world();
    auto holes = DefVec(size_t(n));
    if (auto [sigma, var] = type()->isa_binder<Sigma>(); sigma && n >= 1) {
        auto rw  = VarRewriter(var, this);
        holes[0] = w.mut_hole(sigma->op(0));
        for (size_t i = 1; i != n; ++i) {
            rw.map(sigma->var(n, i - 1), holes[i - 1]);
            holes[i] = w.mut_hole(rw.rewrite(sigma->op(i)));
        }
    } else {
        for (size_t i = 0; i != n; ++i)
            holes[i] = w.mut_hole(type()->proj(n, i));
    }

    auto tuple = w.tuple(holes);
    set(tuple);
    return tuple;
}

/*
 * Checker
 */

#ifdef MIM_ENABLE_CHECKS
template<Check::Mode mode>
bool Check::fail() {
    if (mode == C && world().flags().break_on_alpha) fe::breakpoint();
    return false;
}

const Def* Check::fail() {
    if (world().flags().break_on_alpha) fe::breakpoint();
    return {};
}
#endif

// Unless both are of this kind, an immutable Prod or Seq may still be α-equivalent to a Def of another Node.
static bool is_rigid(Node n1, Node n2) {
    return !Prod::isa_node(n1) && !Prod::isa_node(n2) && !(Seq::isa_node(n1) && Seq::isa_node(n2));
}

// Is @p d1 certainly not α-equivalent to @p d2 in Mode::T, where @p l1 and @p l2 are the only binders?
// Only walks the parts that Def::zonk leaves alone, and gives up after @p budget pairs.
static bool differ(const Def* d1, const Def* d2, int& budget, const Lam* l1 = nullptr, const Lam* l2 = nullptr) {
    if (d1 == d2 || d1->repr() == d2->repr() || --budget < 0) return false;

    auto n1 = d1->node(), n2 = d2->node();
    if (d1->needs_zonk() || d2->needs_zonk()) return false;
    if (d1->isa_mut() || d2->isa_mut()) {
        if (n1 != n2 || n1 == Node::Hole || !d1->is_set() || !d2->is_set()) return false;
        // A mutable's type cannot mention its own Var.
        if (d1->type() && d2->type() && differ(d1->type(), d2->type(), budget, l1, l2)) return true;
        if (l1 || n1 != Node::Lam || !d1->isa_mut() || !d2->isa_mut()) return false;
        l1 = d1->as<Lam>(), l2 = d2->as<Lam>();
        return differ(l1->filter(), l2->filter(), budget, l1, l2) || differ(l1->body(), l2->body(), budget, l1, l2);
    }

    if (n1 != n2 || d1->flags() != d2->flags()) return is_rigid(n1, n2);
    if (n1 == Node::Var) return !l1 || d1->as<Var>()->binder() != l1 || d2->as<Var>()->binder() != l2;
    if (Seq::isa_node(n1) || d1->num_ops() != d2->num_ops()) return false;
    if (d1->type() && d2->type() && differ(d1->type(), d2->type(), budget, l1, l2)) return true;

    for (size_t i = 0, e = d1->num_ops(); i != e; ++i)
        if (differ(d1->op(i), d2->op(i), budget, l1, l2)) return true;
    return false;
}

const Def* Check::is_uniform(Defs defs) {
    if (defs.empty()) return nullptr;
    auto first = defs.front();
    if (Poison::isa_untyped(first)) return nullptr;
    auto same = [first](const Def* def) {
        int budget = 512;
        return first == def || (!differ(first, def, budget) && alpha<T>(first, def));
    };
    return std::ranges::all_of(defs.subspan(1), same) ? first : nullptr;
}

const Def* Check::coerce_(const Def* type, const Def* val) {
    auto val_t = val->unfold_type();
    auto& w    = world();
    if (!val_t)
        return Poison::isa_untyped(type) ? w.poison() : fail(); // Level has no type, so it is assignable to nothing
    auto val_ty = val_t->zonk();
    if (type == val_ty) return val;
    if (Poison::isa_untyped(type)) return val;
    if (auto p = val->isa<Poison>()) {
        if (!p->is_untyped()) return alpha_<C>(type, val_ty) ? val : fail();
        if (auto hole = Hole::isa_unset(type)) return hole->set(w.poison()), val;
        return w.poison(type);
    }
    if (val_ty->isa<Poison>()) return alpha_<C>(type, val_ty) ? val : fail();

    // Implicit insertion at a coercion site: @p val expects implicit arguments, but @p type is an
    // *explicit* function type. Fill them with Hole%s, as World::implicit_app does at application sites.
    // This lets polymorphic functions be passed as arguments, e.g. `affine.id` to a parameter of type
    // `«r; affine.Index» → «r; affine.Index»`, without writing `affine.id @r`.
    // Only do this when @p type is a Pi: if it is a Hole, we'd commit before knowing what's expected;
    // if it's an aggregate, we might consume implicits belonging to the value's element type.
    if (auto pi = type->isa<Pi>(); pi && !pi->is_implicit() && Pi::isa_implicit(val_ty)) {
        val    = w.implicit_holes(val);
        val_ty = val->unfold_type()->zonk();
        if (type == val_ty) return val;
    }

    if (auto sigma = type->isa<Sigma>()) {
        if (!alpha_<C>(type->arity(), val_ty->arity())) return fail();

        size_t a     = sigma->num_ops();
        auto new_ops = DefVec(a, [&](size_t i) { return val->proj(a, i); });
        for (size_t i = 0; i != a; ++i) {
            // A telescope's component only depends on its predecessors, which must have been checked.
            auto new_val = coerce_(w.component(sigma, new_ops, a, i), new_ops[i]);
            if (!new_val) return fail();
            new_ops[i] = new_val;
        }
        return w.tuple(new_ops);
    }

    // A dynamic Extract's type selects among its components' types, which may only agree once each is coerced.
    if (auto extract = val->isa<Extract>(), ty = val_ty->isa<Extract>();
        extract && ty && ty->tuple()->isa<Tuple>() && ty->index() == extract->index() && !type->isa<Extract>()
        && !Hole::isa_unset(type)) {
        auto tuple = extract->tuple();
        if (auto sigma = tuple->unfold_type()->zonk()->isa_imm<Sigma>()) {
            auto n       = sigma->num_ops();
            auto new_ops = DefVec(n);
            for (size_t i = 0; i != n; ++i)
                if (!(new_ops[i] = coerce_(type, tuple->proj(n, i)))) return fail();
            return w.extract(w.tuple(new_ops), extract->index());
        }
    }

    auto num_deferred = deferred_.size();
    if (alpha_<C>(type, val_ty)) return val;
    // Ex falso: a value of the empty type is dead code, e.g. an extract with an `Idx 0` index.
    if (auto bot = val_ty->isa<Bot>(); bot && bot->type()->isa<Type>()) {
        deferred_.resize(num_deferred);
        return val;
    }
    return fail();
}

std::pair<Check::Binders::iterator, bool> Check::bind(Def* mut, const Def* d) {
    if (!mut) return {binders_.end(), true};

    auto res = binders_.emplace(mut, d);
    if (res.second) {
        // A new binding may change how bound Var%s compare, so positive memo entries may become invalid.
        for (auto& memo : memo_)
            memo.clear();
        // A Var that has never been created cannot occur in any Def.
        if (auto var = mut->has_var()) bound_ = world().vars().insert(bound_, var);
    }

    return res;
}

/// The statically known rank of @p def: `0` if it isn't a Seq at all, `nullopt` if its own rank is dynamic.
static std::optional<nat_t> known_rank(const Def* def) {
    if (auto seq = def->zonk_mut()->isa<Seq>()) return seq->shape().rank();
    return 0;
}

/// The rank of `«s; T»` with `s: «r; Nat»` is unknown as long as `r` is, and so is Def::arity.
/// @returns the unset Hole standing for `r`, or `nullptr`.
static Hole* isa_flex_rank(const Def* def) {
    if (auto seq = def->isa_imm<Seq>()) {
        if (auto shape = Hole::isa_unset(seq->shape()->zonk_mut())) {
            if (auto arr = shape->type()->zonk_mut()->isa<Arr>()) return Hole::isa_unset(arr->arity()->zonk_mut());
        }
    }
    return nullptr;
}

// These may be α-equivalent to a Def with a different Node or Def::flags(); see alpha_impl_.
static bool is_flex(const Def* def) {
    auto n = def->node();
    return n == Node::Hole || Prod::isa_node(n) || Seq::isa_node(n) || n == Node::Poison;
}

template<Check::Mode mode>
std::optional<bool> Check::try_alpha_(const Def* d1, const Def* d2) {
    // Pointer equality decides the matter, unless a free Var of an immutable is bound on one side only: λx.x vs λz.x.
    if (d1 == d2 && (d1->isa_mut() || bound_.empty() || !d1->has_free_vars_in(bound_))) return true;
    if (d1->repr() == d2->repr() && !depends_on_binders(d1, d2)) return true;

    if (d1->node() != d2->node() || d1->flags() != d2->flags()) {
        if constexpr (mode == T) {
            // Mode::T neither unifies Hole%s nor defers Level%s.
            // So only Def::zonk can change an immutable's node, and only a Prod or two Seq%s remain flexible.
            auto stable = [](const Def* d) { return d->isa_imm() && !d->needs_zonk(); };
            if (stable(d1) && stable(d2) && is_rigid(d1->node(), d2->node())) return fail<T>();
        } else if (d1->is_ground() && d2->is_ground() && !is_flex(d1) && !is_flex(d2)) {
            // Only a ground Def is stable under Def::zonk_mut, which rewires mutables in place and unifies Hole%s.
            return fail<C>();
        }
    }

    return {};
}

template<Check::Mode mode>
bool Check::alpha_(const Def* d1, const Def* d2) {
    if (auto res = try_alpha_<mode>(d1, d2)) return *res;

    auto& memo = memo_[mode];
    auto key   = memo_key(d1, d2);
    if (memo.contains(key)) return true;

    // An outer assumption in assumed_ may still fail, which voids what has been proven under it.
    auto num_unite    = unite_.size();
    auto num_deferred = deferred_.size();
    auto unbound      = !bound_;
    if (!alpha_impl_<mode>(d1, d2)) {
        unite_.resize(num_unite);
        return false;
    }

    memo.emplace(key);
    // A deferred_ level constraint may still fail, and testing a pair under binders_ costs more than its union saves.
    // A root must not mention a Hole, as Hole::set adopts the root of its solution: `max(?a, 1) = 2` would loop.
    // Never unite poisoned Def%s, as transitivity through Poison would equate unrelated Def%s.
    if (unbound && num_deferred == deferred_.size() && !d1->has_hole() && !d2->has_hole()
        && (!world().has_poison() || !World::has_reachable_poison({d1, d2})))
        unite_.emplace_back(d1, d2);
    return true;
}

template<Check::Mode mode>
bool Check::alpha_impl_(const Def* d1, const Def* d2) {
    for (bool todo = true; todo;) {
        // below we check type and arity which may in turn open up more opportunities for zonking
        todo = false;
        d1   = d1->zonk_mut();
        d2   = d2->zonk_mut();

        if (auto res = try_alpha_<mode>(d1, d2); res.has_value()) return *res;

        auto h1 = d1->isa_mut<Hole>();
        auto h2 = d2->isa_mut<Hole>();

        if constexpr (mode == C) {
            if (h1) return Poison::isa_untyped(d2) ? (h1->set(world().poison()), true) : check(h1, d2);
            if (h2) return Poison::isa_untyped(d1) ? (h2->set(world().poison()), true) : check(h2, d1);
            if (auto p1 = d1->isa<Poison>()) {
                if (p1->is_untyped()) return true;
                auto t2 = d2->unfold_type();
                return t2 && alpha_<C>(p1->type(), t2);
            }
            if (auto p2 = d2->isa<Poison>()) {
                if (p2->is_untyped()) return true;
                auto t1 = d1->unfold_type();
                return t1 && alpha_<C>(t1, p2->type());
            }
        } else if (h1 || h2 || d1->isa<Poison>() || d2->isa<Poison>()) {
            return fail<T>();
        }

        if (!d1->is_set() || !d2->is_set()) return fail<mode>();

        auto mut1 = d1->isa_mut();
        auto mut2 = d2->isa_mut();

        if (mut1 && mut2 && mut1 == mut2) return true;

        // Only a Var needs a unique partner; else, a mutable may be α-equivalent to several copies of a recursive type.
        if ((mut1 && mut1->has_var()) || (mut2 && mut2->has_var())) {
            if (auto [i, ins] = bind(mut1, d2); !ins) return i->second == d2;
            if (auto [i, ins] = bind(mut2, d1); !ins) return i->second == d1;
        } else if ((mut1 || mut2) && !assumed_.emplace(memo_key(d1, d2)).second) {
            return true;
        }

        auto t1 = d1->type();
        auto t2 = d2->type();
        if (t1 && t2 && !alpha_<mode>(t1, t2)) return fail<mode>();

        // Def::arity of a flex-rank Seq is its first extent, which needs the rank pinned down first.
        if constexpr (mode == C) {
            // Only a statically known rank on the *other* side pins it down; two dynamic ranks unify
            // their shapes structurally further below.
            if (auto rank = isa_flex_rank(d1); rank && known_rank(d2)) {
                if (!check_rank(d1->as<Seq>(), rank, d2)) return fail<C>();
                todo = true;
                continue;
            }
            if (auto rank = isa_flex_rank(d2); rank && known_rank(d1)) {
                if (!check_rank(d2->as<Seq>(), rank, d1)) return fail<C>();
                todo = true;
                continue;
            }
        }

        if (!alpha_<mode>(d1->arity(), d2->arity())) return fail<mode>();

        auto new_d1 = d1->zonk_mut();
        auto new_d2 = d2->zonk_mut();
        if (new_d1 != d1 || new_d2 != d2) {
            todo = true;
            d1   = new_d1;
            d2   = new_d2;
        }
    }

    auto seq1 = d1->isa<Seq>();
    auto seq2 = d2->isa<Seq>();

    if constexpr (mode == C) {
        if (auto lmax = d1->isa<LMax>()) return check(lmax, d2);
        if (auto lmax = d2->isa<LMax>()) return check(lmax, d1);
        if (auto inc = d1->isa<LSucc>()) return check(inc, d2);
        if (auto inc = d2->isa<LSucc>()) return check(inc, d1);

        if (seq1 && !seq1->shape().is_fused() && seq1->arity() == world().lit_nat_1() && !seq2) return check1(seq1, d2);
        if (seq2 && !seq2->shape().is_fused() && seq2->arity() == world().lit_nat_1() && !seq1) return check1(seq2, d1);

        if (seq1 && seq2) {
            if (auto mut_seq = seq1->isa_mut<Seq>(); mut_seq && seq2->isa_imm()) return check(mut_seq, seq2);
            if (auto mut_seq = seq2->isa_mut<Seq>(); mut_seq && seq1->isa_imm()) return check(mut_seq, seq1);
        }
    }

    if (auto prod = d1->isa<Prod>()) return check<mode>(prod, d2);
    if (auto prod = d2->isa<Prod>()) return check<mode>(prod, d1);
    if (seq1 && seq2) return check<mode>(seq1, seq2);

    if (d1->node() != d2->node() || d1->flags() != d2->flags()) return fail<mode>();

    if (auto var1 = d1->isa<Var>()) {
        auto var2 = d2->as<Var>();
        if (auto i = binders_.find(var1->binder()); i != binders_.end()) return i->second == var2->binder();
        if (binders_.contains(var2->binder())) return fail<mode>(); // var2 is bound
        return var1 == var2 || fail<mode>();                        // two distinct free Var%s never unify
    }

    for (size_t i = 0, e = d1->num_ops(); i != e; ++i)
        if (!alpha_<mode>(d1->op(i), d2->op(i))) return fail<mode>();
    return true;
}

template<Check::Mode mode>
bool Check::check(const Prod* prod, const Def* def) {
    size_t a = prod->num_ops();
    for (size_t i = 0; i != a; ++i)
        if (!alpha_<mode>(prod->op(i), def->proj(a, i))) return fail<mode>();
    return true;
}

// A recursive type yields `l = max(ops..., l)` for its level whose least solution is `max(ops...)`.
static const Def* drop_self(Hole* hole, const Def* def) {
    auto lmax = def->isa<LMax>();
    if (!lmax) return def;

    DefVec ops;
    for (auto op : lmax->ops())
        if (op->zonk_mut() != hole) ops.emplace_back(op);

    return ops.size() == lmax->num_ops() ? def : hole->world().lmax(ops);
}

// A Hole may only be solved with a Def its type accepts; this is what pins `r` down in `s: «r; Nat»`.
bool Check::check(Hole* hole, const Def* def) {
    def = drop_self(hole, def);
    // A paired binder's Var would escape into the other side.
    if (def->has_free_vars_in(bound_) || (def->type() && def->type()->has_free_vars_in(bound_))) return fail<C>();

    if (def->unfold_type()) { // Level has no type and is assignable to nothing
        if (auto new_def = coerce_(hole->type(), def))
            def = new_def;
        else
            return fail<C>();
    }
    return hole->set(def), true;
}

// alpha(«?s; body», «e₀, …, e_{r-1}; def»): the fused shape spells out every axis, so the rank follows from
// what `body` still claims - all of them while it is unknown, all but its own while it is a Seq itself.
bool Check::check_rank(const Seq* seq, Hole* rank, const Def* def) {
    auto r = known_rank(def);
    if (!r) return fail<C>();

    auto n    = *r;
    auto body = seq->body()->zonk_mut();
    if (!Hole::isa_unset(body))
        if (auto bseq = body->isa<Seq>())
            if (auto q = bseq->shape().rank(); q && *q <= *r) n = *r - *q;
    if (n == 0) return fail<C>();

    rank->set(world().lit_nat(n));
    Hole::isa_unset(seq->shape()->zonk_mut())->tuplefy(n);
    return true;
}

// alpha(«s₁; b₁», «s₂; b₂»): the two shapes may fuse a different number of axes, so compare the leading
// ones they share and the remainders - `«2, 3; T»` against `«2; X»` binds `X` to `«3; T»`.
template<Check::Mode mode>
bool Check::check(const Seq* seq1, const Seq* seq2) {
    auto r1 = seq1->shape().rank();
    auto r2 = seq2->shape().rank();
    if (r1 && r2 && *r1 != *r2) {
        auto k     = std::min(*r1, *r2);
        auto rest1 = world().drop(seq1, k);
        auto rest2 = world().drop(seq2, k);
        if (!rest1 || !rest2) return fail<mode>();
        for (size_t i = 0; i != k; ++i)
            if (!alpha_<mode>(seq1->shape()[i], seq2->shape()[i])) return fail<mode>();
        return alpha_<mode>(rest1, rest2);
    }

    return alpha_<mode>(*seq1->shape(), *seq2->shape()) && alpha_<mode>(seq1->body(), seq2->body());
}

// alpha(«1; body», def) -> alpha(body, def);
bool Check::check1(const Seq* seq, const Def* def) {
    auto body = seq->reduce_body(world().lit_idx_1_0()); // try to get rid of var inside of body
    if (!alpha_<C>(body, def)) return fail<C>();
    if (auto mut_seq = seq->isa_mut<Seq>()) mut_seq->set(world().lit_nat_1(), body->zonk());
    return true;
}

// Try to get rid of mut_seq's var: it may occur in its body and vanish after reduction
// as holes might have been filled in the meantime.
bool Check::check(Seq* mut_seq, const Seq* imm_seq) {
    // `mut_seq` binds only its own axes, so a *fused* `imm_seq` keeps the remaining ones in a sub-Seq:
    // `«i: n; Ts#i»` against `«n, c, h; T»` matches `Ts#⊤` with `«c, h; T»`, not with `T`.
    auto r    = mut_seq->shape().rank();
    auto rest = r ? world().drop(imm_seq, *r) : nullptr;

    if (!rest) return fail<C>();

    auto mut_body = mut_seq->reduce_body(world().top(world().type_indices(mut_seq->shape())));
    if (!alpha_<C>(mut_body, rest)) return fail<C>();

    mut_seq->set(*mut_seq->shape(), mut_body->zonk());
    return true;
}

// `max(xs, c) = l` determines the xs only if `l = 0` or a single x has to reach `l`; World::solve_levels does the rest.
bool Check::check(const LMax* lmax, const Def* def) {
    if (auto l = Lit::isa(def)) {
        auto c  = level_t(0);
        auto xs = DefVec();
        for (auto op : lmax->ops())
            if (auto k = Lit::isa<level_t>(op))
                c = *k;
            else
                xs.emplace_back(op);

        if (c > *l) return fail<C>();
        if (*l == 0 || (c < *l && xs.size() == 1)) {
            for (auto x : xs)
                if (!alpha_<C>(x, def)) return fail<C>();
            return true;
        }
    }

    deferred_.emplace_back(lmax, def);
    return true;
}

// `x + k = l` determines `x = l - k`; with `l = y + j` the smaller offset cancels.
bool Check::check(const LSucc* inc, const Def* def) {
    auto k = inc->offset();
    if (auto l = Lit::isa<level_t>(def)) return *l >= k && alpha_<C>(inc->op(), world().lit_level(*l - k));
    if (auto other = def->isa<LSucc>()) {
        auto j = other->offset();
        return j >= k ? alpha_<C>(inc->op(), world().lsucc(other->op(), j - k))
                      : alpha_<C>(world().lsucc(inc->op(), k - j), other->op());
    }
    return fail<C>();
}

void Check::commit() {
    for (auto [lmax, level] : deferred_)
        world().postpone(lmax, level);
    for (auto [d1, d2] : unite_)
        d1->unite(d2);
}

#ifndef DOXYGEN
template bool Check::alpha_<Check::C>(const Def*, const Def*);
template bool Check::alpha_<Check::T>(const Def*, const Def*);
#endif

/*
 * infer
 */

const Def* Tuple::infer(World& w, Defs ops) {
    return w.sigma(DefVec(ops, [](const Def* op) { return op->unfold_type(); }));
}

const Def* Sigma::infer(World& w, Defs ops) { return w.type(w.level(ops)); }

const Def* Variant::infer(World& w, Defs ops) { return Sigma::infer(w, ops); }

const Def* Pi::infer(const Def* dom, const Def* codom) {
    auto& w = dom->world();
    return w.type(w.level({dom, codom}));
}

const Def* Rho::infer(const Def* dom, const Def* codom) { return Pi::infer(dom, codom); }

const Def* Rule::check_guard(const Def* guard) {
    auto& w = guard->world();
    if (auto res = Check::coerce(w.type_bool(), guard)) return res;
    return w.fail(guard->blame("guard of a rewrite rule is of type `{}` but must be of type `Bool`", type_of(guard)),
                  w.type_bool());
}

/*
 * Def::check
 */

namespace {

const Def* check_rule(const Rule* rule, size_t i, const Def* def) {
    if (i == 0) return rule->world().check_type_op(def);
    if (i == 1) {
        if (auto lhs = Check::coerce(rule->dom(), def)) return lhs;
        return rule->world().fail(def->blame("left-hand side of a rewrite rule is not assignable to its domain")
                                      .n("expected `{}`, got `{}`", rule->dom(), type_of(def)),
                                  rule->dom());
    }
    if (i == 2) return Rule::check_guard(def);
    assert(i == 3);
    if (auto rhs = Check::coerce(rule->codom(), def)) return rhs;
    return rule->world().fail(def->blame("right-hand side of a rewrite rule is not assignable to its codomain")
                                  .n("expected `{}`, got `{}`", rule->codom(), type_of(def)),
                              rule->codom());
}

} // namespace

const Def* Def::check(size_t i, const Def* def) {
    if (auto rule = isa<Rule>()) return check_rule(rule, i, def);
    auto lam = isa<Lam>();
    if (!lam) {
        switch (mut_node()) {
            case MutNode::Pi:
            case MutNode::Rho:
            case MutNode::Sigma:
            case MutNode::Variant: return world().check_type_op(def);
            default: return def;
        }
    }

    if (i == 0) {
        if (auto filter = Check::coerce(world().type_bool(), def)) return filter;
        return world().fail(def->blame("filter of a lambda is of type `{}` but must be of type `Bool`", type_of(def)),
                            world().type_bool());
    }
    assert(i == 1);
    // The body sees the Lam's own Var where its Pi::codom sees the Pi's.
    auto codom = lam->type()->has_var() ? lam->type()->reduce_codom(lam->var()) : lam->codom();
    if (auto body = Check::coerce(codom, def)) return body;
    auto& err = def->blame("function body is not assignable to its declared codomain")
                    .n("expected `{}`, got `{}`", codom, type_of(def));
    if (codom->isa_mut() || codom->isa<Var>()) err.n(codom->loc(), "codomain `{}` declared here", codom);
    return world().fail(err, codom);
}

const Def* Def::check() {
    auto& w      = world();
    bool pending = type() == w.type_pending();

    switch (mut_node()) {
        case MutNode::Pi: {
            auto pi = as<Pi>();
            auto t  = Pi::infer(pi->dom(), pi->codom());
            if (!pending && !Check::alpha(t, type()))
                return w.fail(type()->blame("declared sort of function type does not match inferred sort `{}`", t));
            return t;
        }
        case MutNode::Arr: {
            auto t = as<Arr>()->body()->unfold_type();
            if (!t) return w.fail(as<Arr>()->body()->blame("`Level` has no type and cannot be an array body"));
            if (!pending && !Check::alpha(t, type()))
                return w.fail(type()->blame("declared sort of array does not match inferred sort `{}`", t));
            return t;
        }
        case MutNode::Sigma: {
            auto t = Sigma::infer(w, ops());
            if (!pending && !Check::alpha(t, type()))
                return w.fail(type()->blame("declared sort of sigma does not match inferred sort `{}`", t));
            return t;
        }
        case MutNode::Variant: {
            auto t = Variant::infer(w, ops());
            if (!Check::alpha(t, type()))
                return w.fail(type()->blame("declared sort of variant does not match inferred sort `{}`", t));
            return t;
        }
        case MutNode::Rho: {
            auto rho = as<Rho>();
            auto t   = Rho::infer(rho->dom(), rho->codom());
            if (!pending && !Check::alpha(t, type()))
                return w.fail(type()->blame("declared sort of rule type does not match inferred sort `{}`", t));
            return t;
        }
        // A Lam's and a Rule's ops are checked one by one in Def::check(size_t, const Def*).
        case MutNode::Lam:
        case MutNode::Rule:
        case MutNode::Pack:
        case MutNode::Hole: return type();
    }
    std::unreachable();
}

} // namespace mim
