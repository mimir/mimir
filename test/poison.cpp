#include <format>
#include <sstream>

#include <doctest/doctest.h>

#include <mim/check.h>
#include <mim/driver.h>
#include <mim/rewrite.h>
#include <mim/rule.h>

#include <mim/ast/ast.h>
#include <mim/ast/parser.h>

using namespace mim;

namespace {

void check_world_invariants(World& w) {
#ifdef MIM_ENABLE_CHECKS
    for (u32 gid = 1; gid <= w.curr_gid(); ++gid) {
        auto def = w.gid2def(gid);
        if (!def) continue;
        bool is_type_former = def->isa<Pi>() || def->isa<Sigma>() || def->isa<Variant>() || def->isa<Rho>();
        if (!def->isa<Poison>() && !def->isa<Var>() && !def->isa<Hole>() && !is_type_former) {
            auto t = def->type();
            CHECK(!(t && t->zonk()->isa<Poison>()));
        }
        if (auto app = def->isa<App>()) {
            CHECK(!app->callee()->has_poison());
            if (app->callee() == w.type_idx() && app->arg()->has_poison())
                CHECK(app->arg() == w.poison(w.type_nat()));
            else
                CHECK(!app->arg()->has_poison());
        }
        if (auto fire = def->isa<Fire>()) {
            CHECK(!fire->callee()->has_poison());
            CHECK(!fire->arg()->has_poison());
        }
        if (auto ex = def->isa<Extract>()) {
            CHECK(!ex->tuple()->isa<Poison>());
            CHECK(!ex->index()->has_poison());
        }
        if (auto ins = def->isa<Insert>()) {
            CHECK(!ins->tuple()->isa<Poison>());
            CHECK(!ins->index()->has_poison());
        }
        if (auto m = def->isa<Match>()) {
            CHECK(!m->scrutinee()->isa<Poison>());
            for (auto arm : m->arms())
                CHECK(!arm->isa<Poison>());
        }
        if (auto s = def->isa<Struc>()) CHECK(!s->op()->isa<Poison>());
    }
#else
    (void)w;
#endif
}

} // namespace

TEST_CASE("Poison: node, propagation, rewrite, dump") {
    Driver d1, d2;
    World& w1 = d1.world();
    World& w2 = d2.world();

    CHECK(!w1.has_poison());
    auto nat = w1.type_nat();
    auto p   = w1.poison();
    CHECK(w1.has_poison());
    auto pt = w1.poison(nat);

    CHECK(p->type() == p);
    CHECK(p->deps().empty());
    CHECK(p->arity() == w1.lit_nat_1());
    CHECK(w1.poison(pt) == p);
    auto h_p = w1.mut_hole_type();
    h_p->set(p);
    CHECK(w1.poison(h_p) == p);
    auto h_n = w1.mut_hole_type();
    h_n->set(nat);
    CHECK(w1.poison(h_n) == pt);

    auto partial = w1.sigma({nat, p});
    CHECK(w1.poison(partial)->type() == partial);

    CHECK(std::format("{}", p) == "<poison>");
    CHECK(std::format("{}", pt) == "<poison>:Nat");
    CHECK(d1.diag().render([&] { return std::format("{}, {}", p, pt); }) == "<error>, <error>");
    {
        auto x1 = w1.mut_lam(w1.pi(nat, nat))->set("x")->set(false, w1.lit_nat(0));
        auto x2 = w1.mut_lam(w1.pi(nat, nat))->set("x")->set(false, w1.lit_nat(1));
        CHECK(d1.diag().render([&] { return std::format("{}, {}, {}", x1, x2, pt); })
              == std::format("{}, {}, <error>", x1->unique_name(), x2->unique_name()));
    }

    Rewriter rw(w2);
    CHECK(!w2.has_poison());
    CHECK(rw.rewrite(p) == w2.poison());
    CHECK(w2.has_poison());
    CHECK(rw.rewrite(pt) == w2.poison(w2.type_nat()));

    swap(w1, w2);
    CHECK(&p->world() == &w2);

    auto pi = w1.mut_pi(w1.type());
    pi->set(w1.poison(), w1.type_nat());
    CHECK(pi->var()->has_poison());
    pi->unset();
    CHECK(pi->has_poison()); // type_ remains <poison> after unset

    auto lam = w1.mut_lam(w1.pi(w1.type_nat(), w1.type_nat()));
    lam->set(false, w1.lit_nat(0));
    auto tup = w1.tuple({lam});
    CHECK(!tup->has_poison());
    lam->set(false, w1.poison(w1.type_nat()));
    CHECK(tup->has_poison());
    lam->unset();
    CHECK(!lam->has_poison());

    auto r       = w1.mut_pi(w1.type())->set_dom(w1.type_nat())->var();
    auto s       = w1.mut_pi(w1.type())->set_dom(w1.arr(r, w1.type_nat()))->var();
    auto dyn_arr = w1.mut_arr(w1.type());
    dyn_arr->set_shape(s);
    auto dyn_var    = dyn_arr->var();
    auto gid_before = w1.curr_gid();
    CHECK(!dyn_var->has_poison());
    CHECK(w1.curr_gid() == gid_before);
    {
        auto _f = w1.freeze();
        CHECK(!dyn_var->has_poison());
        CHECK(w1.lit(w1.type_nat(), 999999) == nullptr);
    }

    auto h_mut  = w1.mut_hole_type();
    auto mut_pi = w1.mut_pi(w1.type());
    mut_pi->set(h_mut, w1.type_nat());
    CHECK(!mut_pi->has_poison());
    auto mut_lam = w1.mut_lam(mut_pi);
    mut_lam->set(false, w1.lit_nat(0));
    CHECK(!mut_lam->has_poison());
    h_mut->set(w1.poison());
    CHECK(mut_pi->has_poison());
    CHECK(mut_lam->has_poison());

    auto n1    = w1.type_nat();
    auto inner = w1.mut_lam(w1.pi(n1, n1));
    auto outer = w1.mut_lam(w1.pi(n1, n1));
    outer->set(false, w1.app(inner, w1.lit_nat(0)));
    CHECK(!outer->has_poison());
    inner->set(false, w1.poison(n1));
    CHECK(outer->has_poison());

    auto h1 = w1.mut_hole_type();
    auto h2 = w1.mut_hole_type();
    auto h3 = w1.mut_hole_type();
    h1->set(h2);
    h2->set(h3);
    auto pi_h1 = w1.pi(h1, n1);
    CHECK(!h1->has_poison());
    CHECK(!pi_h1->has_poison());
    h3->set(w1.poison());
    CHECK(pi_h1->has_poison());
    CHECK(h1->has_poison());

    auto var_binder = w1.mut_pi(w1.type())->set_dom(n1);
    auto holder     = w1.mut_lam(w1.pi(n1, n1));
    holder->set(false, var_binder->var());
    CHECK(!holder->has_poison());
    var_binder->set_codom(n1);
    var_binder->unset()->set(w1.poison(), n1);
    CHECK(holder->has_poison());
}

TEST_CASE("World: recover and fail") {
    Driver driver;
    World& w = driver.world();
    auto nat = w.type_nat();

    CHECK_FALSE(w.is_recovering());
    CHECK_THROWS_AS(w.fail(w.error().e({}, "fatal")), Error::Bail);
    {
        auto _ = w.recover();
        CHECK(w.is_recovering());
        CHECK(w.fail(w.error().e({}, "recoverable")) == w.poison());
        CHECK(w.fail(w.error().e({}, "typed"), nat) == w.poison(nat));
    }
    CHECK_FALSE(w.is_recovering());
    CHECK(w.error().num_errors() == 2);
    CHECK_THROWS_AS(w.error().ack(), Error::Bail);
}

TEST_CASE("Recover: Check") {
    Driver driver;
    World& w = driver.world();

    auto nat   = w.type_nat();
    auto b     = w.type_bool();
    auto p     = w.poison();
    auto pnat  = w.poison(nat);
    auto pbool = w.poison(b);
    auto ptype = w.poison(w.type());

    CHECK(Check::alpha(p, nat));
    CHECK(!Check::test_alpha(p, nat));
    CHECK(w.sigma({nat, p})->isa<Sigma>());
    CHECK(!Check::is_uniform({p, p}));
    CHECK(w.sigma({p, p})->isa<Sigma>());

    CHECK(!Check::alpha(pbool, nat));
    CHECK(!Check::alpha(nat, pbool));
    CHECK(!Check::alpha(pbool, w.lit_nat(1)));
    CHECK(!Check::alpha(pbool, pnat));
    CHECK(!Check::alpha(pbool, w.type_level()));
    CHECK(Check::alpha(pnat, w.lit_nat(1)));
    CHECK(Check::alpha(ptype, nat));
    CHECK(Check::alpha(nat, ptype));
    CHECK(!Check::test_alpha(ptype, nat));

    auto h1 = w.mut_hole_type();
    CHECK(Check::alpha(h1, p));
    CHECK(h1->op() == p);

    auto h_ty_bad = w.mut_hole_type();
    CHECK(!Check::alpha(h_ty_bad, pbool));
    CHECK(!h_ty_bad->is_set());

    auto h_nat_bad = w.mut_hole(nat);
    CHECK(!Check::alpha(h_nat_bad, pbool));
    CHECK(!h_nat_bad->is_set());

    auto h_nat_ok = w.mut_hole(nat);
    CHECK(Check::alpha(h_nat_ok, pnat));
    CHECK(h_nat_ok->op() == pnat);

    auto h_ty_ok = w.mut_hole_type();
    CHECK(Check::alpha(h_ty_ok, ptype));
    CHECK(h_ty_ok->op() == ptype);

    CHECK(Check::coerce(p, w.lit_nat(1)) == w.lit_nat(1));
    CHECK(Check::coerce(p, w.type_level()) == p);
    CHECK(Check::coerce(nat, p) == pnat);
    CHECK(Check::coerce(pbool, w.lit_nat(1)) == nullptr);
    CHECK(Check::coerce(pbool, w.type_level()) == nullptr);
    CHECK(Check::coerce(ptype, w.lit_nat(1)) == w.lit_nat(1));

    auto h2 = w.mut_hole_type();
    CHECK(Check::coerce(h2, p) == p);
    CHECK(h2->op() == p);

    CHECK(Check::coerce(nat, pnat) == pnat);
    CHECK(Check::coerce(b, pnat) == nullptr);

    // 2-hop mutable poison must not unite unrelated defs.
    auto pi_nn = w.pi(nat, nat);
    auto leaf  = w.mut_lam(pi_nn);
    auto mid   = w.mut_lam(pi_nn)->set(false, w.app(leaf, w.lit_nat(0)));
    auto root1 = w.mut_lam(pi_nn)->set(false, w.app(mid, w.lit_nat(0)));
    auto root2 = w.mut_lam(pi_nn)->set(false, w.app(mid, w.lit_nat(0)));
    leaf->set(false, pnat);
    CHECK(!root1->has_poison());
    CHECK(World::has_reachable_poison({root1}));
    CHECK(Check::alpha(root1, root2));
    CHECK(root1->repr() != root2->repr());
}

TEST_CASE("Recover: declared sigma sort") {
    Driver driver;
    World& w    = driver.world();
    auto fields = DefVec{w.type(), w.type_nat()};

    CHECK(w.mut_sigma(w.type_pending(), 2)->set(fields)->type() == w.type<1>());
    CHECK_THROWS_AS(w.mut_sigma(w.type(), 2)->set(fields), Error::Bail);

    auto _   = w.recover();
    auto sig = w.mut_sigma(w.type(), 2)->set(fields);
    CHECK(sig->type() == w.poison());
    CHECK(sig->has_poison());
    REQUIRE(w.error().num_errors() == 1);
    CHECK(w.error().msgs().front().str.contains("declared sort of sigma"));
    CHECK_THROWS_AS(w.error().ack(), Error::Bail);
}

TEST_CASE("Poison: normalizer skips poison behind mutable references") {
    Driver driver;
    World& w = driver.world();
    auto nat = w.type_nat();
    auto pi  = w.pi(nat, nat);

    auto leaf = w.mut_lam(pi);
    auto mid  = w.mut_lam(pi);
    auto root = w.mut_lam(pi);
    mid->set(false, w.app(leaf, w.lit_nat(0)));
    root->set(false, w.app(mid, w.lit_nat(0)));

    auto normalize = [](const Def*, const Def*, const Def* arg) -> const Def* { return arg->world().lit_nat(42); };
    auto axm       = w.axm(normalize, 1, 0, w.pi(pi, nat));
    auto marker    = w.lit_nat(42);

    SUBCASE("clean argument reaches the normalizer") {
        leaf->set(false, w.lit_nat(0));
        CHECK(w.app(axm, root) == marker);
    }

    SUBCASE("argument with late poison skips the normalizer") {
        leaf->set(false, w.poison(nat));
        CHECK(w.app(axm, root) == w.poison(nat));
    }

    SUBCASE("poison in the argument's binder skips the normalizer") {
        auto unary = w.axm(normalize, 1, 0, pi);
        auto arg   = leaf->var();
        leaf->set(false, w.poison(nat));
        REQUIRE_FALSE(arg->has_poison());
        CHECK(w.app(unary, arg) == w.poison(nat));
    }

    SUBCASE("a hole solved to poison skips the normalizer") {
        auto hole = w.mut_hole(nat);
        leaf->set(false, hole);
        hole->set(w.poison(nat));
        REQUIRE_FALSE(root->has_poison());
        CHECK(w.app(axm, root) == w.poison(nat));
    }

    SUBCASE("late poison in an earlier argument skips the normalizer") {
        auto curried = w.axm(normalize, 2, 0, w.pi(pi, pi));
        auto partial = w.app(curried, root);
        REQUIRE(partial->isa<App>());
        leaf->set(false, w.poison(nat));
        REQUIRE_FALSE(partial->has_poison());
        CHECK(w.app(partial, w.lit_nat(0)) == w.poison(nat));
    }

    SUBCASE("an unknown index extent stays out of the normalizer") {
        auto ctor = w.axm(normalize, 1, 0, w.pi(w.type(), nat));
        auto size = w.poison(nat);
        auto idx  = w.type_idx(size);
        CHECK(Idx::isa(idx) == size);
        CHECK(idx->type() == w.type());
        CHECK(idx->has_poison());
        CHECK(w.app(ctor, idx) == w.poison(nat));
        CHECK(w.app(ctor, w.type_idx(3)) == marker);
    }

    SUBCASE("clean recursive argument reaches the normalizer") {
        w.poison(nat);
        leaf->set(false, w.app(root, w.lit_nat(0)));
        CHECK(w.app(axm, root) == marker);
    }
}

TEST_CASE("Recover: normalizers suspend recovery and beta skips 2-hop poison") {
    Driver driver;
    World& w = driver.world();
    auto nat = w.type_nat();
    auto _   = w.recover();

    static bool continued = false;
    continued             = false;
    auto bad_norm         = [](const Def*, const Def*, const Def* arg) -> const Def* {
        auto& nw  = arg->world();
        auto res  = nw.app(arg, arg);
        continued = true;
        return res;
    };
    auto axm = w.axm(bad_norm, 1, 0, w.pi(nat, nat));
    CHECK_THROWS_AS(w.app(axm, w.lit_nat(1)), Error::Bail);
    CHECK_FALSE(continued);

    auto pi_nn = w.pi(nat, nat);
    auto leaf  = w.mut_lam(pi_nn);
    auto mid   = w.mut_lam(pi_nn)->set(false, w.app(leaf, w.lit_nat(0)));
    auto root  = w.mut_lam(pi_nn)->set(true, w.app(mid, w.lit_nat(0)));
    leaf->set(false, w.poison(nat));
    REQUIRE_FALSE(root->has_poison());
    CHECK(w.app(root, w.lit_nat(0)) == w.poison(nat));
}

TEST_CASE("Recover: app, fire, Rule::fire and pe-fuel") {
    Driver driver;
    World& w   = driver.world();
    auto nat   = w.type_nat();
    auto b     = w.type_bool();
    auto p     = w.poison();
    auto pnat  = w.poison(nat);
    auto pbool = w.poison(b);
    auto one   = w.lit_nat(1);
    auto tt    = w.lit_tt();

    CHECK_THROWS_AS(w.app(one, w.lit_nat(2)), Error::Bail);

    auto _      = w.recover();
    size_t errs = 0;
    CHECK(w.app(one, w.lit_nat(2)) == p);
    CHECK(w.error().num_errors() == ++errs);

    auto dep_pi = w.mut_pi(w.type());
    dep_pi->set_dom(nat);
    dep_pi->set_codom(w.type_idx(dep_pi->var()));
    auto dep_fn = w.mut_lam(dep_pi)->set(false, p);
    CHECK(w.app(dep_fn, pnat) == w.poison(w.type_idx(pnat)));
    CHECK(w.error().num_errors() == errs);

    auto rho  = w.rho(nat, b);
    auto rule = w.mut_rule(rho);
    rule->set_meta(nat);
    rule->set(nat, rule->var(), tt, tt);
    CHECK(rule->fire(w.lit_nat(3)) == tt);
    CHECK(rule->fire(pnat) == nullptr);
    CHECK(w.fire(p, one) == p);
    CHECK(w.fire(w.poison(rho), one) == pbool);
    CHECK(w.fire(rule, pnat) == pbool);
    CHECK(w.error().num_errors() == errs);
    CHECK(w.fire(pnat, one) == p);
    CHECK(w.error().num_errors() == ++errs);
    CHECK(w.fire(rule, pbool) == pbool);
    CHECK(w.error().num_errors() == ++errs);

    auto kind = w.type<1>();
    auto id   = w.mut_rule(w.rho(kind, kind))->set_meta(kind);
    id->set_lhs(id->var())->set_guard(tt)->set_rhs(id->var());
    CHECK(w.fire(id, w.type()) == w.type());
    CHECK(id->fire(w.type_level()) == nullptr);

    auto _fuel = fe::Restore(w.flags().pe_fuel, u32(4));
    auto step  = w.axm(w.pi(nat, nat));
    auto loop  = w.mut_lam(w.pi(nat, nat));
    loop->set(true, w.app(loop, w.app(step, loop->var())));
    CHECK(w.app(loop, one) == pnat);
    CHECK(w.error().num_errors() == ++errs);
    CHECK_THROWS_AS(w.error().ack(), Error::Bail);
}

TEST_CASE("Recover: tuple construction") {
    Driver driver;
    World& w    = driver.world();
    auto _      = w.recover();
    size_t errs = 0;

    auto nat  = w.type_nat();
    auto b    = w.type_bool();
    auto p    = w.poison();
    auto pnat = w.poison(nat);
    auto one  = w.lit_nat(1);
    auto two  = w.lit_nat(2);
    auto tt   = w.lit_tt();

    CHECK(w.tuple(p, {}) == w.poison(w.sigma()));
    CHECK(w.tuple(p, {one}) == pnat);
    CHECK(w.tuple(p, {w.type<0>()}) == w.poison(w.type<1>()));
    CHECK(w.tuple(p, {w.type<0>(), one}) == w.poison(w.sigma({w.type<1>(), nat})));
    CHECK(w.tuple(p, {one, two}) == w.poison(w.arr(two, nat)));
    auto pp = w.tuple({p, p});
    CHECK(pp->isa<Tuple>());
    CHECK(pp->type() == w.sigma({p, p}));
    CHECK(pp->arity() == two);
    CHECK(Check::coerce(nat, pp) == nullptr);
    CHECK(w.extract(pp, w.lit_idx(2, 0)) == p);
    CHECK(w.error().num_errors() == 0);

    // Valid explicit tuple stays unchanged.
    auto sig    = w.sigma({nat, b});
    auto ok_tup = w.tuple(sig, {one, tt});
    REQUIRE(ok_tup->isa<Tuple>());
    CHECK(ok_tup->type() == sig);
    CHECK(ok_tup->op(0) == one);
    CHECK(ok_tup->op(1) == tt);
    CHECK(w.error().num_errors() == 0);

    // check_tuple reports all mismatched elements and returns typed poison for the entire tuple.
    auto bad_tup = w.tuple(sig, {tt, one});
    CHECK(bad_tup == w.poison(sig));
    errs += 2;
    CHECK(w.error().num_errors() == errs);

    // A plugin normalizer does not receive the failed explicitly typed tuple.
    static bool norm_called = false;
    norm_called             = false;
    auto norm               = [](const Def*, const Def*, const Def* arg) -> const Def* {
        norm_called = true;
        return arg->world().lit_nat(42);
    };
    auto axm = w.axm(norm, 1, 0, w.pi(sig, nat));
    CHECK(w.app(axm, bad_tup) == pnat);
    CHECK_FALSE(norm_called);
    CHECK(w.app(axm, ok_tup) == w.lit_nat(42));
    CHECK(norm_called);

    // Arity mismatch returns typed poison without accessing invalid components.
    CHECK(w.tuple(sig, {one, tt, one}) == w.poison(sig));
    CHECK(w.error().num_errors() == ++errs);

    // Lenient mode preserves tuple construction without diagnostics.
    {
        auto _l  = w.lenient();
        auto len = w.tuple(sig, {tt, one});
        CHECK(len->isa<Tuple>());
        CHECK(w.error().num_errors() == errs);
    }

    // Elements of a type whose own type is poison infer a poisoned sigma.
    auto T = w.mut_pi(w.type())->set(p, nat)->var();
    auto x = w.mut_pi(w.type())->set(T, nat)->var();
    auto y = w.mut_pi(w.type())->set(T, nat)->var();
    CHECK(w.tuple({x, y}) == p);
    CHECK(w.error().num_errors() == errs);

    auto levels_tup = w.tuple({w.lit_level_0(), w.lit_level(1)});
    CHECK(levels_tup->has_poison());
    CHECK(levels_tup->arity() == two);
    errs += 2;
    CHECK(w.error().num_errors() == errs);

    if (errs) CHECK_THROWS_AS(w.error().ack(), Error::Bail);
}

TEST_CASE("Recover: sequence and index-type construction") {
    Driver driver;
    World& w    = driver.world();
    auto _      = w.recover();
    size_t errs = 0;

    auto nat   = w.type_nat();
    auto p     = w.poison();
    auto pnat  = w.poison(nat);
    auto pbool = w.poison(w.type_bool());
    auto one   = w.lit_nat(1);
    auto two   = w.lit_nat(2);

    CHECK(w.type_indices(w.tuple({two, p})) == p);
    CHECK(w.type_indices(pnat) == p);
    CHECK(w.seq(false, w.tuple({two, p}), nat) == p);
    CHECK(w.seq(true, w.tuple({two, p}), one) == p);
    CHECK(w.seq(true, two, pnat) == w.poison(w.arr(two, nat)));
    CHECK(w.seq(false, p, nat) == p);
    CHECK(w.seq(true, two, p) == p);
    CHECK(w.error().num_errors() == 0);

    CHECK(w.seq(false, pbool, nat) == p);
    CHECK(w.error().num_errors() == ++errs);
    CHECK(w.seq(false, two, w.type_level()) == p);
    CHECK(w.error().num_errors() == ++errs);

    if (errs) CHECK_THROWS_AS(w.error().ack(), Error::Bail);
}

TEST_CASE("Recover: index validation") {
    Driver driver;
    World& w    = driver.world();
    auto _      = w.recover();
    size_t errs = 0;

    auto nat     = w.type_nat();
    auto b       = w.type_bool();
    auto p       = w.poison();
    auto pnat    = w.poison(nat);
    auto one     = w.lit_nat(1);
    auto two     = w.lit_nat(2);
    auto tt      = w.lit_tt();
    auto idx2    = w.type_idx(2);
    auto i5_6    = w.lit_idx(6, 5);
    auto psig    = w.poison(w.sigma({nat, b}));
    auto tup     = w.tuple({one, tt});
    auto arr_t   = w.arr(two, nat);
    auto arr_val = w.pack(two, w.lit_nat_0());

    CHECK(w.extract(tup, p) == p);
    auto unknown_i = w.poison(w.type_idx(pnat));
    CHECK(w.extract(arr_val, unknown_i) == p);
    CHECK(w.insert(arr_val, unknown_i, tt) == w.poison(arr_t));
    CHECK(w.extract(psig, i5_6) == p);
    CHECK(w.error().num_errors() == ++errs);
    CHECK(w.insert(tup, pnat, two) == psig);
    CHECK(w.error().num_errors() == ++errs);

    auto r             = w.mut_pi(w.type())->set_dom(nat)->var();
    auto s             = w.mut_pi(w.type())->set_dom(w.arr(r, nat))->var();
    auto dyn_idx       = w.poison(w.type_indices(s));
    auto valid_dyn_idx = w.mut_pi(w.type())->set_dom(w.type_indices(s))->var();
    CHECK(w.extract(w.type_level(), dyn_idx) == p);
    CHECK(w.error().num_errors() == ++errs);
    CHECK(w.extract(w.type_level(), valid_dyn_idx) == p);
    CHECK(w.error().num_errors() == ++errs);

    auto i0      = w.mut_pi(w.type())->set_dom(idx2)->var();
    auto arr_var = w.mut_pi(w.type())->set_dom(w.arr({two, two, two}, nat))->var();
    w.extract(arr_var, w.tuple({i0, w.lit_idx(4, 0), w.lit_idx(5, 0)}));
    errs += 2;
    CHECK(w.error().num_errors() == errs);

    auto ok_sig = w.sigma({nat, b});
    auto t_ok   = w.mut_pi(w.type())->set_dom(ok_sig)->var();
    auto h      = w.mut_hole(nat);
    auto idx_h  = w.lit(w.type_idx(h), 0);
    CHECK(w.insert(t_ok, idx_h, one)->isa<Insert>());
    CHECK(h->zonk() == two);
    CHECK(w.error().num_errors() == errs);

    auto s1   = w.mut_sigma(w.type(), 1)->set(0, nat);
    auto d1   = w.mut_pi(w.type())->set_dom(s1)->var();
    auto h1   = w.mut_hole(nat);
    auto i_h1 = w.mut_pi(w.type())->set_dom(w.type_idx(h1))->var();
    CHECK(w.insert(d1, i_h1, one) == one);
    CHECK(h1->zonk() == one);
    CHECK(w.error().num_errors() == errs);

    auto hi = w.mut_hole(w.type());
    auto iv = w.mut_pi(w.type())->set_dom(hi)->var();
    hi->set(idx2);
    CHECK(w.extract(arr_val, iv) == w.lit_nat_0());
    CHECK(w.insert(arr_val, iv, one)->isa<Insert>());
    CHECK(w.error().num_errors() == errs);

    if (errs) CHECK_THROWS_AS(w.error().ack(), Error::Bail);
}

TEST_CASE("Recover: aggregate extraction") {
    Driver driver;
    World& w    = driver.world();
    auto _      = w.recover();
    size_t errs = 0;

    auto nat     = w.type_nat();
    auto b       = w.type_bool();
    auto p       = w.poison();
    auto pnat    = w.poison(nat);
    auto one     = w.lit_nat(1);
    auto two     = w.lit_nat(2);
    auto tt      = w.lit_tt();
    auto idx2    = w.type_idx(2);
    auto i0_2    = w.lit_idx(2, 0);
    auto i1_3    = w.lit_idx(3, 1);
    auto psig    = w.poison(w.sigma({nat, b}));
    auto tup     = w.tuple({one, tt});
    auto arr_t   = w.arr(two, nat);
    auto arr_val = w.pack(two, w.lit_nat_0());
    auto arr_23  = w.arr({two, w.lit_nat(3)}, nat);
    auto pack_22 = w.pack({two, two}, w.lit_nat_0());

    CHECK(w.extract(p, i0_2) == p);
    CHECK(w.extract(psig, i0_2) == pnat);
    CHECK(w.extract(w.poison(arr_t), i0_2) == pnat);
    CHECK(w.extract(arr_val, w.poison(idx2)) == pnat);
    CHECK(w.extract(w.poison(arr_23), w.tuple({i0_2, i1_3})) == pnat);
    CHECK(w.extract(w.tuple({one, p}), i0_2) == one);
    CHECK(w.extract(pack_22, w.tuple({i0_2, p})) == p);

    auto i_dyn   = w.mut_pi(w.type())->set_dom(idx2)->var();
    auto dep_sig = w.mut_sigma(w.type<1>(), 2);
    dep_sig->set(0, w.type());
    dep_sig->set(1, dep_sig->var()->proj(2, 0));
    CHECK(w.extract(w.poison(dep_sig), w.lit_idx(2, 1)) == p);
    CHECK(w.error().num_errors() == errs);

    auto i_fresh = w.mut_pi(w.type())->set_dom(idx2)->var();
    auto t_dep2  = w.mut_pi(w.type())->set_dom(dep_sig)->var();
    {
        auto _f = w.freeze();
        CHECK(w.extract(psig, i_fresh) == nullptr);
        CHECK(w.extract(t_dep2, i_fresh) == nullptr);
    }
    CHECK(w.error().num_errors() == errs);

    auto unknown_sig = w.sigma({p, nat});
    auto t_unknown   = w.mut_pi(w.type())->set_dom(unknown_sig)->var();
    CHECK(w.extract(t_unknown, i_dyn) == p);
    CHECK(w.error().num_errors() == errs);

    auto part_sig = w.sigma({p, nat, w.type()});
    auto t_part   = w.mut_pi(w.type())->set_dom(part_sig)->var();
    auto i3       = w.mut_pi(w.type())->set_dom(w.type_idx(3))->var();
    CHECK(w.extract(t_part, i3) == p);
    CHECK(w.error().num_errors() == ++errs);

    auto unset_arr = w.mut_arr(w.type());
    unset_arr->set_shape(two);
    CHECK(w.extract(w.poison(unset_arr), i0_2) == p);
    auto r             = w.mut_pi(w.type())->set_dom(nat)->var();
    auto s             = w.mut_pi(w.type())->set_dom(w.arr(r, nat))->var();
    auto valid_dyn_idx = w.mut_pi(w.type())->set_dom(w.type_indices(s))->var();
    auto unset_arr_dyn = w.mut_arr(w.type());
    unset_arr_dyn->set_shape(s);
    CHECK(w.extract(w.poison(unset_arr_dyn), valid_dyn_idx) == p);
    CHECK(w.error().num_errors() == errs);

    auto unset_sig = w.mut_sigma(w.type(), 2);
    auto p_unset   = w.poison(unset_sig);
    unset_sig->var();
    CHECK(w.extract(p_unset, i0_2) == p);
    CHECK(w.extract(p_unset, i_dyn) == p);
    CHECK(w.error().num_errors() == errs);

    auto p_empty = w.poison(w.sigma());
    CHECK(w.extract(p_empty, w.lit_idx(0, 0)) == p);
    CHECK(w.error().num_errors() == errs);

    CHECK(w.extract(w.poison(dep_sig), i_dyn) == p);
    CHECK(w.error().num_errors() == ++errs);
    auto dep_ok = w.mut_sigma(w.type(), 2);
    dep_ok->set(0, nat);
    dep_ok->set(1, w.type_idx(dep_ok->var()->proj(2, 0)));
    auto dep_res = w.extract(w.poison(dep_ok), i_dyn);
    CHECK(dep_res->isa<Poison>());
    CHECK(!Poison::isa_untyped(dep_res));
    CHECK(w.error().num_errors() == errs);

    auto p_idx1 = w.poison(w.type_idx(1));
    auto i0_1   = w.lit_idx(1, 0);
    CHECK(w.extract(arr_val, p_idx1) == w.poison(arr_t));
    CHECK(w.extract(arr_val, w.tuple({p_idx1, i0_1})) == w.poison(arr_t));
    CHECK(w.extract(tup, w.tuple({i0_2, p_idx1})) == pnat);
    CHECK(w.error().num_errors() == errs);

    if (errs) CHECK_THROWS_AS(w.error().ack(), Error::Bail);
}

TEST_CASE("Recover: aggregate insertion") {
    Driver driver;
    World& w    = driver.world();
    auto _      = w.recover();
    size_t errs = 0;

    auto nat     = w.type_nat();
    auto b       = w.type_bool();
    auto p       = w.poison();
    auto one     = w.lit_nat(1);
    auto two     = w.lit_nat(2);
    auto tt      = w.lit_tt();
    auto idx2    = w.type_idx(2);
    auto i0_2    = w.lit_idx(2, 0);
    auto i1_3    = w.lit_idx(3, 1);
    auto i5_6    = w.lit_idx(6, 5);
    auto psig    = w.poison(w.sigma({nat, b}));
    auto tup     = w.tuple({one, tt});
    auto arr_t   = w.arr(two, nat);
    auto arr_val = w.pack(two, w.lit_nat_0());
    auto arr_23  = w.arr({two, w.lit_nat(3)}, nat);

    auto i_dyn     = w.mut_pi(w.type())->set_dom(idx2)->var();
    auto mixed_sig = w.sigma({nat, w.type()});
    auto t_mixed   = w.mut_pi(w.type())->set_dom(mixed_sig)->var();
    CHECK(w.insert(t_mixed, i_dyn, one) == w.poison(mixed_sig));
    CHECK(w.error().num_errors() == ++errs);

    auto dep_sig = w.mut_sigma(w.type<1>(), 2);
    dep_sig->set(0, w.type());
    dep_sig->set(1, dep_sig->var()->proj(2, 0));
    auto t_dep = w.mut_pi(w.type())->set_dom(dep_sig)->var();
    CHECK(w.insert(t_dep, i_dyn, one) == w.poison(dep_sig));
    CHECK(w.error().num_errors() == ++errs);

    auto ok_sig = w.sigma({nat, b});
    auto t_ok   = w.mut_pi(w.type())->set_dom(ok_sig)->var();
    auto elem   = w.extract(w.tuple({nat, b}), i_dyn);
    auto value  = w.mut_pi(w.type())->set_dom(elem)->var();
    CHECK(w.insert(t_ok, i_dyn, value)->isa<Insert>());
    CHECK(w.error().num_errors() == errs);
    auto bad = w.insert(t_ok, i_dyn, one);
    REQUIRE(bad->isa<Insert>());
    CHECK(bad->as<Insert>()->value() == w.poison(elem));
    CHECK(w.error().num_errors() == ++errs);

    CHECK(w.insert(psig, i0_2, tt) == psig);
    CHECK(w.error().num_errors() == ++errs);

    auto nest_sig = w.sigma({w.arr(w.lit_nat(3), nat), b});
    auto t_nest   = w.mut_pi(w.type())->set_dom(nest_sig)->var();
    CHECK(w.insert(t_nest, w.tuple({i5_6, i1_3}), one) == w.poison(nest_sig));
    CHECK(w.error().num_errors() == ++errs);
    CHECK(w.insert(t_mixed, w.tuple({i_dyn, i0_2}), one) == w.poison(mixed_sig));
    CHECK(w.error().num_errors() == ++errs);

    auto i_fresh      = w.mut_pi(w.type())->set_dom(idx2)->var();
    auto t_dep2       = w.mut_pi(w.type())->set_dom(dep_sig)->var();
    auto nested_index = w.tuple({i0_2, i1_3});
    REQUIRE(w.extract(t_nest, i0_2));
    {
        auto _f = w.freeze();
        CHECK(w.insert(t_ok, i_fresh, value) == nullptr);
        CHECK(w.insert(t_dep2, i_fresh, one) == nullptr);
        CHECK(w.insert(t_nest, nested_index, one) == nullptr);
    }
    CHECK(w.error().num_errors() == errs);

    auto unknown_sig = w.sigma({p, nat});
    auto t_unknown   = w.mut_pi(w.type())->set_dom(unknown_sig)->var();
    CHECK(w.insert(t_unknown, i_dyn, one) == w.poison(unknown_sig));
    CHECK(w.error().num_errors() == errs);

    auto part_sig = w.sigma({p, nat, w.type()});
    auto t_part   = w.mut_pi(w.type())->set_dom(part_sig)->var();
    auto i3       = w.mut_pi(w.type())->set_dom(w.type_idx(3))->var();
    CHECK(w.insert(t_part, i3, one) == w.poison(part_sig));
    CHECK(w.error().num_errors() == ++errs);

    auto unset_arr = w.mut_arr(w.type());
    unset_arr->set_shape(two);
    CHECK(w.insert(w.poison(unset_arr), i0_2, one) == w.poison(unset_arr));
    auto unset_arr_23 = w.mut_arr(w.type());
    unset_arr_23->set_shape(w.tuple({two, w.lit_nat(3)}));
    CHECK(w.insert(w.poison(unset_arr_23), w.tuple({i0_2, i1_3}), one) == w.poison(unset_arr_23));
    auto unset_arr_232 = w.mut_arr(w.type());
    unset_arr_232->set_shape(w.tuple({two, w.lit_nat(3), two}));
    CHECK(w.insert(w.poison(unset_arr_232), w.tuple({i0_2, i1_3}), one) == w.poison(unset_arr_232));
    CHECK(w.error().num_errors() == errs);

    auto unset_sig = w.mut_sigma(w.type(), 2);
    auto p_unset   = w.poison(unset_sig);
    CHECK(w.insert(p_unset, i0_2, one) == p_unset);
    CHECK(w.insert(p_unset, i_dyn, one) == p_unset);
    unset_sig->var();
    CHECK(w.insert(p_unset, i_dyn, one) == p_unset);
    CHECK(w.error().num_errors() == errs);
    unset_sig->set(0, nat);
    CHECK(w.insert(p_unset, i0_2, tt) == p_unset);
    CHECK(w.error().num_errors() == ++errs);

    auto p_empty = w.poison(w.sigma());
    CHECK(w.insert(p_empty, w.lit_idx(0, 0), one) == p_empty);
    CHECK(w.error().num_errors() == errs);

    CHECK(w.insert(w.poison(dep_sig), i_dyn, one) == w.poison(dep_sig));
    CHECK(w.error().num_errors() == ++errs);
    auto dep_ok = w.mut_sigma(w.type(), 2);
    dep_ok->set(0, nat);
    dep_ok->set(1, w.type_idx(dep_ok->var()->proj(2, 0)));
    CHECK(w.insert(w.poison(dep_ok), i_dyn, p) == w.poison(dep_ok));
    CHECK(w.error().num_errors() == errs);
    CHECK(w.insert(w.poison(dep_ok), i_dyn, one) == w.poison(dep_ok));
    CHECK(w.error().num_errors() == ++errs);

    auto p_idx1 = w.poison(w.type_idx(1));
    auto i0_1   = w.lit_idx(1, 0);
    CHECK(w.insert(arr_val, p_idx1, tt) == w.poison(arr_t));
    CHECK(w.error().num_errors() == ++errs);
    CHECK(w.insert(arr_val, w.tuple({p_idx1, i0_1}), tt) == w.poison(arr_t));
    CHECK(w.error().num_errors() == ++errs);
    CHECK(w.insert(tup, w.tuple({i0_2, p_idx1}), tt) == psig);
    CHECK(w.error().num_errors() == ++errs);
    CHECK(w.insert(w.poison(arr_23), w.tuple({i0_2, i1_3}), tt) == w.poison(arr_23));
    CHECK(w.error().num_errors() == ++errs);

    if (errs) CHECK_THROWS_AS(w.error().ack(), Error::Bail);
}

TEST_CASE("Recover: literal, variant, match, singleton, and nominal constructors") {
    Driver driver;
    World& w    = driver.world();
    auto _      = w.recover();
    size_t errs = 0;

    auto nat   = w.type_nat();
    auto b     = w.type_bool();
    auto p     = w.poison();
    auto pnat  = w.poison(nat);
    auto pbool = w.poison(b);
    auto one   = w.lit_nat(1);
    auto two   = w.lit_nat(2);
    auto tt    = w.lit_tt();
    auto lvl   = w.type_level();

    SUBCASE("a failed type argument rewrites a literal in the codomain") {
        auto pi = w.mut_pi(w.type<1>())->set_dom(w.type());
        pi->set_codom(w.single(w.lit(pi->var(), 0)));
        CHECK(w.app(w.mut_lam(pi), one) == p);
        CHECK(w.error().num_errors() == ++errs);
    }

    SUBCASE("inj, match, single, nom, checked_lit, ext") {
        auto var     = w.variant({nat, b});
        auto nom_var = w.nom(2, var);

        CHECK(w.inj(p, one) == p);
        CHECK(w.inj(p, 0, one) == p);
        CHECK(w.inj(var, 0, pnat)->type() == var);
        CHECK(w.error().num_errors() == errs);

        CHECK(w.inj(var, 0, pbool) == w.poison(var));
        CHECK(w.error().num_errors() == ++errs);
        CHECK(w.inj(var, 9, one) == w.poison(var));
        CHECK(w.error().num_errors() == ++errs);
        CHECK(w.inj(nom_var, 0, pbool) == w.poison(nom_var));
        CHECK(w.error().num_errors() == ++errs);

        auto nom = w.nom(1, nat);
        CHECK(w.nom(99, lvl) == p);
        CHECK(w.error().num_errors() == ++errs);
        CHECK(w.name(p, one) == p);
        CHECK(w.name(nom, pnat)->type() == nom);
        CHECK(w.struc(p) == p);
        CHECK(w.struc(w.poison(nom)) == pnat);
        CHECK(w.name(nom, pbool) == w.poison(nom));
        CHECK(w.error().num_errors() == ++errs);
        CHECK(w.struc(pnat) == p);
        CHECK(w.error().num_errors() == ++errs);

        auto var_of_p = w.mut_pi(w.type())->set(p, nat)->var();
        CHECK(w.unwrap(w.wrap(pnat)) == pnat);
        CHECK(w.single(p) == p);
        CHECK(w.single(var_of_p) == p);
        CHECK(w.wrap(p) == p);
        CHECK(w.unwrap(p) == p);
        CHECK(w.unwrap(w.poison(w.single(one))) == one);
        CHECK(w.unwrap(pnat) == p);
        CHECK(w.error().num_errors() == ++errs);

        auto arm_nat        = w.mut_lam(w.pi(nat, nat))->set(false, one);
        auto arm_b          = w.mut_lam(w.pi(b, nat))->set(false, two);
        auto arm_poison     = w.mut_lam(w.pi(nat, p))->set(false, p);
        auto arm_bool_codom = w.mut_lam(w.pi(b, b))->set(false, tt);
        auto scrut_var      = w.mut_lam(w.pi(var, nat))->var();
        CHECK(w.match({p, arm_nat, arm_b}) == pnat);
        CHECK(w.match({scrut_var, p, arm_b}) == pnat);
        CHECK(w.match({w.poison(var), arm_nat, arm_b}) == pnat);
        CHECK(w.match({scrut_var, arm_poison, arm_b})->type() == nat);
        CHECK(w.error().num_errors() == errs);

        // Multiple bad arms in match are all reported.
        CHECK(w.match({scrut_var, pnat, pbool}) == p);
        errs += 2;
        CHECK(w.error().num_errors() == errs);
        CHECK(w.match({scrut_var, arm_nat, arm_bool_codom}) == pnat);
        CHECK(w.error().num_errors() == ++errs);

        auto idx2 = w.type_idx(2);
        CHECK(w.checked_lit(p, 5) == p);
        CHECK(w.checked_lit(idx2, 5) == w.poison(idx2));
        CHECK(w.error().num_errors() == ++errs);

        CHECK(w.bot(p) == p);
        auto bot_tup = w.bot(w.sigma({nat, p}));
        CHECK(bot_tup->isa<Tuple>());
        CHECK(bot_tup->op(0) == w.bot(nat));
        CHECK(bot_tup->op(1) == p);
        CHECK(w.top(w.arr(two, p)) == p);
    }

    check_world_invariants(w);
    if (errs) CHECK_THROWS_AS(w.error().ack(), Error::Bail);
}

TEST_CASE("Recover: level solving and type formers") {
    Driver driver;
    World& w    = driver.world();
    auto _      = w.recover();
    size_t errs = 0;

    auto nat   = w.type_nat();
    auto p     = w.poison();
    auto pnat  = w.poison(nat);
    auto pbool = w.poison(w.type_bool());
    auto one   = w.lit_nat(1);
    auto l0    = w.lit_level_0();
    auto lvl   = w.type_level();

    CHECK(w.lsucc(p) == p);
    CHECK(w.lsucc(w.poison(lvl)) == p);
    CHECK(w.lmax({p, l0}) == p);
    CHECK(w.lmax({w.poison(lvl), l0}) == p);
    CHECK(w.type(p) == p);
    CHECK(w.type(w.poison(lvl)) == p);
    CHECK(w.level({w.poison(w.type()), nat}) == l0);
    CHECK(w.level({w.poison(w.type<1>()), nat}) == w.lit_level_1());
    CHECK(w.level({p, nat}) == p);
    // [Nat, <poison>] has unknown sort, so it fits Type 1 without cascading.
    auto partial_sig = w.sigma({nat, p});
    CHECK(partial_sig->type() == p);
    CHECK(Check::coerce(w.type<1>(), partial_sig) == partial_sig);
    CHECK(w.error().num_errors() == 0);

    CHECK(w.lsucc(pnat) == p);
    CHECK(w.error().num_errors() == ++errs);
    CHECK(w.lmax({pnat, l0}) == p);
    CHECK(w.error().num_errors() == ++errs);
    CHECK(w.type(pnat) == p);
    CHECK(w.error().num_errors() == ++errs);
    CHECK(w.level({pbool, nat}) == p);
    CHECK(w.error().num_errors() == ++errs);

    auto bad_pi = w.pi(pbool, nat);
    CHECK(bad_pi->dom() == p);
    CHECK(bad_pi->type() == p);
    CHECK(World::has_reachable_poison({bad_pi}));
    CHECK(w.error().num_errors() == ++errs);

    auto bad_sig = w.sigma({pbool, nat});
    CHECK(bad_sig->op(0) == p);
    CHECK(bad_sig->type() == p);
    CHECK(World::has_reachable_poison({bad_sig}));
    CHECK(w.error().num_errors() == ++errs);

    auto bad_var = w.variant({one, nat});
    CHECK(bad_var->op(0) == p);
    CHECK(bad_var->type() == p);
    CHECK(World::has_reachable_poison({bad_var}));
    CHECK(w.error().num_errors() == ++errs);

    auto bad_rho = w.rho(one, nat);
    CHECK(bad_rho->dom() == p);
    CHECK(bad_rho->type() == p);
    CHECK(World::has_reachable_poison({bad_rho}));
    CHECK(w.error().num_errors() == ++errs);

    // solve_levels continues defaulting valid constraints after an ambiguous one.
    auto h_amb1 = w.mut_hole_level();
    auto h_amb2 = w.mut_hole_level();
    auto h_ok1  = w.mut_hole_level();
    auto h_ok2  = w.mut_hole_level();
    w.postpone(w.lmax({h_amb1, h_amb2})->as<LMax>(), w.lit_level_1());
    w.postpone(w.lmax({h_ok1, h_ok2})->as<LMax>(), l0);
    w.solve_levels();
    CHECK(h_ok1->zonk() == l0);
    CHECK(h_ok2->zonk() == l0);
    CHECK(w.error().num_errors() == ++errs);

    check_world_invariants(w);
    if (errs) CHECK_THROWS_AS(w.error().ack(), Error::Bail);
}

TEST_CASE("Recover: emit after parse and binding errors") {
    auto run_emit = [](const char* code, std::initializer_list<std::string_view> expected) {
        Driver driver;
        World& w = driver.world();
        ast::AST ast(w);
        ast::Parser parser(ast);
        std::istringstream input(code);
        auto file = parser.import(input, "step5.mim");
        REQUIRE(file);
        file->bind(ast);
        file->emit(ast);
        CHECK(w.error().num_errors() == expected.size());
        auto msg = w.error().msgs().begin();
        for (auto needle : expected) {
            if (msg == w.error().msgs().end()) break;
            CHECK_MESSAGE(msg->str.contains(needle), msg->str);
            ++msg;
        }
        for (; msg != w.error().msgs().end(); ++msg)
            FAIL_CHECK("unexpected diagnostic: ", msg->str);
        CHECK_THROWS_AS(w.error().ack(), Error::Bail);
    };

    SUBCASE("ErrorExpr emits poison and continues") {
        run_emit("let x = ;\nlet y: Bool = 5;\n", {"expected", "value bound to `y` is not assignable"});
    }

    SUBCASE("ErrorPtrn emits poison and continues") {
        run_emit("let (, x) = (1, 2);\nlet y: Bool = 5;\n", {"expected", "value bound to `y` is not assignable"});
    }

    SUBCASE("non-mutable RecDecl skips allocation and continues") {
        run_emit("rec bad_rec = 1;\nlet ok: Nat = 42;\nlet bad: Bool = 5;\n",
                 {"unsupported expression in a recursive declaration", "value bound to `bad` is not assignable"});
    }

    SUBCASE("mixed parse, bind and emit errors all report in File::compile") {
        Driver driver;
        World& w = driver.world();
        ast::AST ast(w);
        ast::Parser parser(ast);
        std::istringstream input("bogus_top\nlet b = unknown_id;\nrec bad_rec = 1;\nlet e: Bool = 5;\n");
        auto file = parser.import(input, "mixed.mim");
        REQUIRE(file);
        file->bind(ast);
        file->emit(ast);
        CHECK(w.error().num_errors() == 4);
        CHECK_THROWS_AS(w.error().ack(), Error::Bail);
    }
}

TEST_CASE("World: dynamic type level") {
    Driver driver;
    auto& w = driver.world();
    CHECK(w.type(nullptr) == nullptr);
    CHECK(w.type(w.lit_level(2)) == w.type<2>());
    CHECK(w.type_infer_level()->level()->isa<Hole>());
    {
        auto _ = w.freeze();
        CHECK(w.type<45678>() == nullptr);
    }
    CHECK(w.type(w.poison()) == w.poison());
    CHECK(w.type(w.poison(w.type_level())) == w.poison());
    CHECK_THROWS_AS(w.type(w.lit_nat(1)), Error::Bail);
}

TEST_CASE("Recover: invalid level in a higher universe") {
    Driver driver;
    auto& w  = driver.world();
    auto _   = w.recover();
    auto bad = w.type(w.lit_nat(1));
    CHECK(bad == w.poison());
    CHECK(Check::coerce(w.type<2>(), bad));
    CHECK(w.error().num_errors() == 1);
    CHECK_THROWS_AS(w.error().ack(), Error::Bail);
}

TEST_CASE("Recover: level hole resolves to poison") {
    Driver driver;
    auto& w   = driver.world();
    auto _    = w.recover();
    auto hole = w.mut_hole_level();
    auto t    = w.type(hole);
    hole->set(w.poison(w.type_level()));
    CHECK(t->zonk() == w.poison());
    CHECK(Check::coerce(w.type<2>(), t->zonk()) == w.poison(w.type<2>()));
    CHECK(w.error().num_errors() == 0);
}
