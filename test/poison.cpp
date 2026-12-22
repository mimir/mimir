#include <format>

#include <doctest/doctest.h>

#include <mim/check.h>
#include <mim/driver.h>
#include <mim/rewrite.h>

using namespace mim;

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

    auto partial = w1.mut_pi(w1.type())->set_dom(p);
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
    pi->set_dom(w1.poison());
    CHECK(pi->var()->has_poison());
    pi->unset();
    CHECK(!pi->has_poison());

    auto lam = w1.mut_lam(w1.pi(w1.type_nat(), w1.type_nat()));
    lam->set(false, w1.lit_nat(0));
    auto tup = w1.tuple({lam});
    CHECK(!tup->has_poison());
    lam->set(false, w1.poison(w1.type_nat()));
    CHECK(tup->has_poison());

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
    CHECK(!Check::is_uniform({p, p}));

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
