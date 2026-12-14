#include <sstream>
#include <utility>

#include <doctest/doctest.h>

#include <mim/driver.h>
#include <mim/phase.h>
#include <mim/rewrite.h>

#include <mim/ast/parser.h>

#include <mim/plug/core/core.h>

using namespace mim;

// An integer that is not *exactly* nat_t - `size_t` on macOS arm64, `unsigned` everywhere - must still select
// Def::projs(nat_t): an unconstrained Projector overload is an exact match for it and would hijack the call.
static_assert(std::same_as<decltype(std::declval<const Def*>()->projs(0u)), DefVec>);
static_assert(std::same_as<decltype(std::declval<const Lam*>()->doms(size_t(0))), DefVec>);
using namespace mim::plug;

TEST_CASE("World: one-tuples fold away") {
    Driver driver;
    World& w = driver.world();

    CHECK(w.tuple({w.lit_ff()}) == w.lit_ff());

    auto type = w.mut_sigma(w.type(), 2)->set(Defs{w.type_nat(), w.type_nat()});
    CHECK(w.sigma({type}) == type);

    auto v = w.tuple(type, {w.lit_nat(42), w.lit_nat(1337)});
    CHECK(w.tuple({v}) == v);
}

TEST_CASE("World: dependent extract") {
    Driver driver;
    World& w = driver.world();

    auto sig = w.mut_sigma(w.type<1>(), 2); // sig = [T: *, T]
    sig->set_op(0, w.type<0>());
    auto a = w.axm(sig->set(1, sig->var(2, 0)));
    CHECK(a->proj(2, 1)->type() == a->proj(2, 0_u64)); // type_of(a#1_2) == a#0_1
}

/// `[n: Nat, s: «n; Nat», is: «j: n; Idx (s#j)»]`.
/// The third op is a *mutable* `Arr` on two counts: its body uses the binder `j`, so it is not
/// immutabilizable, and `n` is not a literal, so World::seq does not unfold it either.
/// The ops must be set one at a time - each one projects the ones before it out of the Sigma's own Var.
static const Def* dep_sigma(World& w) {
    auto sig = w.mut_sigma(w.type(), 3);
    sig->set_op(0, w.type_nat());
    auto n = sig->var(3, 0);
    sig->set_op(1, w.arr(n, w.type_nat()));
    auto s  = sig->var(3, 1);
    auto is = w.mut_arr(w.type());
    is->set_shape(n);
    return sig->set(2, is->set_body(w.type_idx(w.extract(s, is->var()))));
}

TEST_CASE("World: dependent projection with an immutable op") {
    Driver driver;
    World& w = driver.world();
    auto a   = w.axm(dep_sigma(w))->set("a");

    // `a#1`'s element type is `[sigma_var -> a]«n; Nat»`, an *immutable* Arr, so re-deriving it yields the very
    // same Def and the Extract hash-conses.
    CHECK(w.extract(a, 3, 1) == w.extract(a, 3, 1));
}

TEST_CASE("World: dependent projection with a mutable op") {
    Driver driver;
    World& w = driver.world();
    auto a   = w.axm(dep_sigma(w))->set("a");
    CHECK(w.extract(a, 3, 2) == w.extract(a, 3, 2));
}

TEST_CASE("World: β-reduce a Lam that is its own body") {
    Driver driver;
    World& w = driver.world();
    auto rec = w.mut_pi(w.type())->set_dom(w.type_nat());
    auto pi  = rec->set_codom(rec);
    auto mut = w.mut_lam(pi);
    auto lam = mut->set(true, mut);
    CHECK(w.app(lam, w.lit_nat(0)) == lam);
}

TEST_CASE("Annex") {
    SUBCASE("mangle") {
        CHECK(Annex::demangle(*Annex::mangle("test")) == "test");
        CHECK(Annex::demangle(*Annex::mangle("azAZ09_")) == "azAZ09_");
        CHECK(Annex::demangle(*Annex::mangle("01234567")) == "01234567");
        CHECK(Annex::demangle(*Annex::mangle("0123456789abcdef")) == "0123456789abcdef");
        CHECK_FALSE(Annex::mangle("0123456789abcdefg"));
        CHECK_FALSE(Annex::mangle("!"));
        // Check whether lower 32 bits are properly ignored
        CHECK(Annex::demangle(*Annex::mangle("test") | 0xFFFF'FFFF_u64) == "test");
        CHECK(Annex::demangle(*Annex::mangle("0123456789abcdef") | 0xFFFF'FFFF_u64) == "0123456789abcdef");
    }

    SUBCASE("fields") {
        auto f = Annex::flags(*Annex::mangle("0123456789abcdef"), 0xABCD, 0x1234);
        CHECK(Annex::flags2plugin(f) == *Annex::mangle("0123456789abcdef"));
        CHECK(Annex::flags2tag(f) == 0xABCD);
        CHECK(Annex::flags2sub(f) == 0x1234);
        CHECK(Annex::flags2base(f) == Annex::flags(*Annex::mangle("0123456789abcdef"), 0xABCD));
    }
}

TEST_CASE("core.trait.size") {
    Driver driver;
    driver.log().set(fe::Log::Level::Debug).set(&std::cerr);
    World& w = driver.world();
    ast::load_plugin(w, "core");

    auto size = [&w](nat_t mod) { return Lit::as(op(core::trait::size, w.type_idx(mod))); };

    CHECK(size(0x0000'0000'0000'00FF_n) == 1);
    CHECK(size(0x0000'0000'0000'0100_n) == 1);
    CHECK(size(0x0000'0000'0000'0101_n) == 2);

    CHECK(size(0x0000'0000'0000'FFFF_n) == 2);
    CHECK(size(0x0000'0000'0001'0000_n) == 2);
    CHECK(size(0x0000'0000'0001'0001_n) == 4);

    CHECK(size(0x0000'0000'FFFF'FFFF_n) == 4);
    CHECK(size(0x0000'0001'0000'0000_n) == 4);
    CHECK(size(0x0000'0001'0000'0001_n) == 8);

    CHECK(size(0xFFFF'FFFF'FFFF'FFFF_n) == 8);
    CHECK(size(0x1'0000'0000'0000'0000_u128) == 8);
    CHECK(size(0x1'0000'0000'0000'0001_u128) == 16);
}

static const Def* normalize_test_curry(const Def* type, const Def* callee, const Def* arg) {
    auto& w = arg->world();
    return w.raw_app(type, callee, w.lit_nat(42));
}

TEST_CASE("Axm: curry and trip") {
    Driver driver;
    World& w = driver.world();

    auto n   = DefVec(11, [&w](size_t i) { return w.lit_nat(i); });
    auto nat = w.type_nat();

    SUBCASE("a recursive Pi that re-enters after 3 of 5 arguments") {
        // N -> N -> N -> N -> N
        //           ^         |
        //           |         |
        //           +---------+
        auto rec = w.mut_pi(w.type())->set_dom(nat);
        auto pi  = w.pi(nat, w.pi(nat, rec->set_codom(w.pi(nat, w.pi(nat, rec)))));

        auto [curry, trip] = Axm::infer_curry_and_trip(pi);
        CHECK(curry == 5);
        CHECK(trip == 3);

        auto ax = w.axm(normalize_test_curry, curry, trip, pi)->set("test_5_3");
        auto a1 = w.app(w.app(w.app(w.app(w.app(ax, n[0]), n[1]), n[2]), n[3]), n[4]);
        auto a2 = w.app(w.app(w.app(a1, n[5]), n[6]), n[7]);
        auto a3 = w.app(w.app(w.app(a2, n[8]), n[9]), n[10]);

        CHECK(a1->as<App>()->curry() == 0);
        CHECK(a2->as<App>()->curry() == 0);
        CHECK(a3->as<App>()->curry() == 0);

        std::ostringstream os;
        a3->stream(os, Def::Dump::Expr);
        CHECK(os.str() == "test_5_3 0 1 2 3 42 5 6 42 8 9 42\n");
    }

    SUBCASE("a Pi that is its own codomain") {
        auto mut = w.mut_pi(w.type())->set_dom(nat);
        auto rec = mut->set_codom(mut);

        auto [curry, trip] = Axm::infer_curry_and_trip(rec);
        CHECK(curry == 1);
        CHECK(trip == 1);

        auto ax = w.axm(normalize_test_curry, curry, trip, rec)->set("test_1_1");
        auto a1 = w.app(ax, n[0]);
        auto a2 = w.app(a1, n[1]);
        auto a3 = w.app(a2, n[2]);

        CHECK(a1->as<App>()->curry() == 0);
        CHECK(a2->as<App>()->curry() == 0);
        CHECK(a3->as<App>()->curry() == 0);

        std::ostringstream os;
        a3->stream(os, Def::Dump::Expr);
        CHECK(os.str() == "test_1_1 42 42 42\n");
    }

    SUBCASE("a non-recursive Pi ends its trip") {
        auto pi            = w.pi(nat, w.pi(nat, w.pi(nat, w.pi(nat, nat))));
        auto [curry, trip] = Axm::infer_curry_and_trip(pi);
        CHECK(curry == 4);
        CHECK(trip == 0);

        auto ax = w.axm(normalize_test_curry, 3, 0, pi)->set("test_3_0");
        auto a1 = w.app(w.app(w.app(ax, n[0]), n[1]), n[2]);
        auto a2 = w.app(a1, n[3]);

        CHECK(a1->as<App>()->curry() == 0);
        CHECK(a2->as<App>()->curry() == Axm::Trip_End);

        std::ostringstream os;
        a2->stream(os, Def::Dump::Expr);
        CHECK(os.str() == "test_3_0 0 1 42 3\n");
    }
}

TEST_CASE("Type: level") {
    Driver driver;
    World& w = driver.world();
    auto pi  = w.pi(w.type<7>(), w.type<2>());
    CHECK(Lit::as(pi->type()->isa<Type>()->level()) == 8);
}

TEST_CASE("Check: alpha and unify") {
    Driver driver;
    World& w = driver.world();
    auto pi  = w.pi(w.type_nat(), w.type_nat());

    SUBCASE("lams") {
        // λx.x
        auto lxx    = w.mut_lam(pi);
        std::ignore = lxx->set(false, lxx->var());
        // λy.y
        auto lyy    = w.mut_lam(pi);
        std::ignore = lyy->set(false, lyy->var());
        // λz.x
        auto lzx    = w.mut_lam(pi);
        std::ignore = lzx->set(false, lxx->var());
        // λw.y
        auto lwy    = w.mut_lam(pi);
        std::ignore = lwy->set(false, lyy->var());
        // λ_.x
        auto l_x = w.lam(pi, false, lxx->var());
        // λ_.y
        auto l_y = w.lam(pi, false, lyy->var());
        // λ_.0
        auto l_0 = w.lam(pi, false, w.lit_nat_0());
        // λ_.1
        auto l_1 = w.lam(pi, false, w.lit_nat_1());

        auto check = [](const Def* l1, const Def* l2, bool infer_res, bool non_infer_res) {
            CHECK(Check::unify(l1, l2) == infer_res);
            CHECK(Check::unify(l2, l1) == infer_res);
            CHECK(Check::alpha(l1, l2) == non_infer_res);
            CHECK(Check::alpha(l2, l1) == non_infer_res);
        };

        // λx.x and λy.y merge, and so do their Vars x and y.
        check(lxx, lxx, true, true);
        check(lxx, lyy, true, true);
        check(lxx, lzx, false, false);
        check(lxx, lwy, false, false);
        check(lxx, l_x, false, false);
        check(lxx, l_y, false, false);
        check(lxx, l_0, false, false);
        check(lxx, l_1, false, false);

        check(lyy, lyy, true, true);
        check(lyy, lzx, false, false);
        check(lyy, lwy, false, false);
        check(lyy, l_x, false, false);
        check(lyy, l_y, false, false);
        check(lyy, l_0, false, false);
        check(lyy, l_1, false, false);

        check(lzx, lzx, true, true);
        check(lzx, lwy, true, true);
        check(lzx, l_x, true, true);
        check(lzx, l_y, true, true);
        check(lzx, l_0, false, false);
        check(lzx, l_1, false, false);

        check(lwy, lwy, true, true);
        check(lwy, l_x, true, true);
        check(lwy, l_y, true, true);
        check(lwy, l_0, false, false);
        check(lwy, l_1, false, false);

        check(l_x, l_x, true, true);
        check(l_x, l_y, true, true);
        check(l_x, l_0, false, false);
        check(l_x, l_1, false, false);

        check(l_y, l_y, true, true);
        check(l_y, l_0, false, false);
        check(l_y, l_1, false, false);

        check(l_0, l_0, true, true);
        check(l_0, l_1, false, false);

        check(l_1, l_1, true, true);
    }

    SUBCASE("Holes under paired binders") {
        auto nat = w.type_nat();
        auto mut = w.mut_pi(w.type())->set_dom(nat);
        auto dep = mut->set_codom(w.type_idx(mut->var())); // Π x: Nat. Idx x

        auto l1     = w.mut_lam(dep);
        auto l2     = w.mut_lam(dep);
        std::ignore = l1->set(false, w.mut_hole(w.type_idx(l1->var()))); // unset Hole whose *type* mentions l1's Var
        std::ignore = l2->set(false, w.mut_hole(w.type_idx(l2->var())));

        CHECK_FALSE(Check::unify(l1, l2)); // either solution would mention the other Lam's Var
        CHECK_FALSE(Check::alpha(l1, l2)); // neither is settled while the Hole is open
    }

    SUBCASE("a Hole solution must not capture a paired Var") {
        auto l1     = w.mut_lam(w.type_nat(), w.type_nat());
        auto l2     = w.mut_lam(w.type_nat(), w.type_nat());
        std::ignore = l1->set(false, w.mut_hole(w.type_nat()));
        std::ignore = l2->set(false, l2->var());

        CHECK_FALSE(Check::unify(l1, l2));
        CHECK(Hole::isa_unset(l1->body()));
    }

    SUBCASE("distinct free Vars") {
        auto l1 = w.mut_lam(w.type_nat(), w.type_nat());
        auto l2 = w.mut_lam(w.type_nat(), w.type_nat());

        CHECK(Check::unify(l1->var(), l1->var()));
        CHECK_FALSE(Check::unify(l1->var(), l2->var()));
    }
}

TEST_CASE("Lam: eta_reduce fast-forwards to the end of the η-chain") {
    Driver driver;
    World& w = driver.world();
    auto pi  = w.pi(w.type_nat(), w.type_nat());

    // x → y → z, where z is no η-redex
    auto x      = w.mut_lam(pi);
    auto y      = w.mut_lam(pi);
    auto z      = w.mut_lam(pi);
    std::ignore = x->set(false, w.app(y, x->var()));
    std::ignore = y->set(false, w.app(z, y->var()));
    std::ignore = z->set(false, z->var());
    CHECK(Lam::eta_reduce(x) == z);
    CHECK(Lam::eta_reduce(y) == z);
    CHECK(Lam::eta_reduce(z) == nullptr);

    // a → b → c → b
    auto a      = w.mut_lam(pi);
    auto b      = w.mut_lam(pi);
    auto c      = w.mut_lam(pi);
    std::ignore = a->set(false, w.app(b, a->var()));
    std::ignore = b->set(false, w.app(c, b->var()));
    std::ignore = c->set(false, w.app(b, c->var()));
    CHECK(Lam::eta_reduce(a) == b);
    CHECK(Lam::eta_reduce(b) == nullptr);
    CHECK(Lam::eta_reduce(c) == nullptr);

    auto s      = w.mut_lam(pi);
    std::ignore = s->set(false, w.app(s, s->var()));
    CHECK(Lam::eta_reduce(s) == nullptr);

    // l[0] → l[1] → l[2] → l[3] → l[4] → l[5] → l[2]: an even cycle the hare must not skip over
    auto l = std::array<Lam*, 6>{};
    for (auto& lam : l)
        lam = w.mut_lam(pi);
    for (size_t i = 0; i != l.size(); ++i)
        std::ignore = l[i]->set(false, w.app(l[i + 1 == l.size() ? 2 : i + 1], l[i]->var()));
    CHECK(Lam::eta_reduce(l[0]) == l[2]);
    CHECK(Lam::eta_reduce(l[1]) == l[2]);
    for (size_t i = 2; i != l.size(); ++i)
        CHECK(Lam::eta_reduce(l[i]) == nullptr);
}

TEST_CASE("free vars") {
    Driver driver;
    World& w    = driver.world();
    auto Nat    = w.type_nat();
    auto lx     = w.mut_lam(Nat, {Nat, Nat});
    auto ly     = w.mut_lam(Nat, {Nat, Nat});
    auto x      = lx->var()->set("x")->as<Var>();
    auto y      = ly->var()->set("y")->as<Var>();
    std::ignore = lx->set(false, w.tuple({x, y}));
    CHECK(lx->free_vars() == Vars(y));
}

TEST_CASE("free vars: fixed point") {
    Driver driver;
    World& w  = driver.world();
    auto Nat  = w.type_nat();
    auto Bool = w.type_bool();

    // con a(cond) = b ();
    // con b() = branch (cond, t, f);
    // con t() = n vt;
    // con f() = n ?;
    auto a  = w.mut_con(Bool)->set("a");
    auto b  = w.mut_con(Defs{})->set("b");
    auto f  = w.mut_con(Defs{})->set("f");
    auto t  = w.mut_con(Defs{})->set("t");
    auto n  = w.mut_con(Nat)->set("n");
    auto kt = w.mut_con(Nat)->set("kt");
    auto kf = w.mut_con(Nat)->set("kf");

    auto cond = (a->var()->set("cond"), a->has_var());
    auto vt   = (kt->var()->set("vt"), kt->has_var());
    auto vf   = (kf->var()->set("vf"), kf->has_var());

    std::ignore = a->app(false, b, Defs{});
    std::ignore = b->branch(false, cond, t, f);
    std::ignore = t->app(false, n, vt);
    auto hole   = w.mut_hole(Nat);
    std::ignore = f->app(false, n, hole);

    auto vt_vf      = w.vars().create({vt, vf});
    auto cond_vt    = w.vars().create({vt, cond});
    auto cond_vt_vf = w.vars().insert(vt_vf, cond);

    CHECK(a->free_vars() == Vars(vt));
    CHECK(b->free_vars() == cond_vt);
    CHECK(t->free_vars() == Vars(vt));
    CHECK(f->free_vars() == Vars());

    auto mark = a->mark();
    CHECK(b->mark() == mark);
    CHECK(f->mark() == mark);
    CHECK(t->mark() == mark);
    CHECK(n->mark() == mark);

    // A sealed mutable is final, so only resolving a Hole invalidates: con f() = n vf;
    hole->set(vf);

    CHECK(a->mark() == 0);
    CHECK(b->mark() == 0);
    CHECK(f->mark() == 0);
    CHECK(t->mark() == mark);
    CHECK(n->mark() == mark);

    CHECK(a->free_vars() == vt_vf);
    CHECK(b->free_vars() == cond_vt_vf);
    CHECK(t->free_vars() == Vars(vt));
    CHECK(f->free_vars() == Vars(vf));

    CHECK(a->mark() == mark + 2);
    CHECK(b->mark() == mark + 2);
    CHECK(f->mark() == mark + 2);
    CHECK(t->mark() == mark);
    CHECK(n->mark() == mark);
}

TEST_CASE("Sealer") {
    Driver driver;
    World& w = driver.world();
    auto nat = w.type_nat();
    auto f   = w.mut_con(nat);
    auto g   = w.mut_con(nat);

    SUBCASE("an SCC seals once all of its members are set") {
        std::ignore = f->app(false, g, f->var());
        CHECK(!f->is_sealed());
        std::ignore = g->app(false, f, g->var());
        CHECK(f->is_sealed());
        CHECK(g->is_sealed());
    }

    SUBCASE("a user waits for the open mutable it references") {
        std::ignore = f->app(false, g, f->var());
        CHECK(!f->is_sealed());
        std::ignore = g->app(false, g, g->var());
        CHECK(f->is_sealed());
        CHECK(g->is_sealed());
    }

    SUBCASE("defer postpones sealing") {
        {
            auto _      = w.sealer().defer();
            std::ignore = f->app(false, f, f->var());
            CHECK(!f->is_sealed());
        }
        CHECK(f->is_sealed());
    }

    SUBCASE("a Hole keeps its user open until zonking removes it") {
        auto hole   = w.mut_hole(nat);
        std::ignore = f->app(false, f, hole);
        CHECK(!f->is_sealed());
        hole->set(w.lit_nat(23));
        CHECK(!f->is_sealed());
        f->zonk_mut();
        CHECK(f->is_sealed());
        CHECK(!hole->is_sealed());
    }

    SUBCASE("an extern declaration seals without a body") {
        std::ignore = f->app(false, g, f->var());
        w.sealer().seal_extern(g);
        CHECK(f->is_sealed());
        CHECK(g->is_sealed());
        CHECK(!g->is_set());
    }

    SUBCASE("isomorphic SCCs share their representatives") {
        auto mk = [&]() {
            auto s      = w.mut_sigma(2);
            auto t      = w.mut_sigma(2);
            std::ignore = s->set({nat, t});
            std::ignore = t->set({s, nat});
            return std::pair{s, t};
        };
        auto [s1, t1] = mk();
        auto [s2, t2] = mk();
        CHECK(s2->find() == s1);
        CHECK(t2->find() == t1);
    }

    SUBCASE("a nested mutable that only uses an outer Var becomes immutable") {
        auto mk = [&]() {
            auto s = w.mut_sigma(2);
            auto t = w.mut_sigma(2);
            s->set_op(0, nat);
            std::ignore = t->set({w.arr(s->var(2, 0), nat), nat});
            CHECK(t->find()->isa_imm<Sigma>());
            std::ignore = s->set(1, t);
            return std::pair{s, t};
        };
        auto [s1, t1] = mk();
        auto [s2, t2] = mk();
        CHECK(s2->find() == s1);
        CHECK(s2->var()->find() == s1->var());
        CHECK(Sealer::canon(t2) == Sealer::canon(t1));
    }

    SUBCASE("different bodies keep their own representatives") {
        auto s      = w.mut_sigma(2);
        auto t      = w.mut_sigma(2);
        std::ignore = s->set({nat, s});
        std::ignore = t->set({w.type_bool(), t});
        CHECK(s->find() == s);
        CHECK(t->find() == t);
    }

    SUBCASE("isomorphic terms share their representatives") {
        CHECK(f->app(false, f, f->var()) == f);
        CHECK(g->app(false, g, g->var()) == f);
        CHECK(g->find() == f);
        CHECK(g->var()->find() == f->var());
    }
}

// The example from Table 1 in "SSA without Dominance for Higher-Order Programs".
TEST_CASE("free vars: SSA without dominance, Table 1") {
    Driver driver;
    driver.log().set(fe::Log::Level::Debug).set(&std::cerr);
    World& w = driver.world();
    ast::load_plugin(w, "core");

    auto nat = w.type_nat();
    auto run = w.curr_run();

    // continuations
    auto f_ = w.mut_con({nat, w.cn(nat)})->set("f");
    auto hi = w.mut_con(nat)->set("hi");
    auto hj = w.mut_con(nat)->set("hj");
    auto bi = w.mut_con(Defs{})->set("bi");
    auto bj = w.mut_con(Defs{})->set("bj");
    auto xi = w.mut_con(Defs{})->set("xi");
    auto xj = w.mut_con(Defs{})->set("xj");

    // vars
    auto n   = f_->var(2, 0)->set("n");
    auto ret = f_->var(2, 1)->set("ret");
    auto vf  = f_->var()->as<Var>()->set("vf");
    auto i1  = hi->var()->set("i1")->as<Var>();
    auto j1  = hj->var()->set("j1")->as<Var>();
    auto j2  = w.call(core::nat::add, Defs{j1, w.lit_nat_1()});
    auto i2  = w.call(core::nat::add, Defs{i1, j1});

    // var sets
    auto vf_i1    = w.vars().create(fe::Vector<const Var*>{vf, i1});
    auto vf_j1    = w.vars().create(fe::Vector<const Var*>{vf, j1});
    auto vf_i1_j1 = w.vars().create(fe::Vector<const Var*>{vf, i1, j1});

    // connect
    std::ignore = f_->app(false, hi, w.lit_nat_0());
    std::ignore = hi->branch(false, w.call(core::ncmp::l, Defs{i1, n}), bi, xi);
    std::ignore = hj->branch(false, w.call(core::ncmp::l, Defs{j1, n}), bj, xj);
    std::ignore = bi->app(false, hj, i1);
    std::ignore = bj->app(false, hj, j2);
    std::ignore = xi->app(false, ret, i1);
    // xj's argument stays open, since only resolving a Hole may invalidate a cache.
    auto hole   = w.mut_hole(nat);
    std::ignore = xj->app(false, hi, hole);

    CHECK(f_->mark() == 0);
    CHECK(hi->mark() == 0);
    CHECK(hj->mark() == 0);
    CHECK(bi->mark() == 0);
    CHECK(bj->mark() == 0);
    CHECK(xi->mark() == 0);
    CHECK(xj->mark() == 0);

    xi->free_vars();
    CHECK(w.curr_run() == run + 2);
    CHECK(f_->mark() == 0);
    CHECK(hi->mark() == 0);
    CHECK(hj->mark() == 0);
    CHECK(bi->mark() == 0);
    CHECK(bj->mark() == 0);
    CHECK(xi->mark() == run + 2);
    CHECK(xj->mark() == 0);
    CHECK(xi->free_vars() == vf_i1);

    f_->free_vars();
    CHECK(w.curr_run() == run + 6);
    CHECK(f_->mark() == run + 6);
    CHECK(hi->mark() == run + 6);
    CHECK(hj->mark() == run + 6);
    CHECK(bi->mark() == run + 6);
    CHECK(bj->mark() == run + 6);
    CHECK(xi->mark() == run + 2);
    CHECK(xj->mark() == run + 6);
    CHECK(f_->free_vars() == Vars());
    CHECK(hi->free_vars() == Vars(vf));
    CHECK(hj->free_vars() == Vars(vf));
    CHECK(bi->free_vars() == vf_i1);
    CHECK(bj->free_vars() == vf_j1);
    CHECK(xi->free_vars() == vf_i1);
    CHECK(xj->free_vars() == Vars(vf));

    hole->set(i2);
    CHECK(w.curr_run() == run + 6);
    CHECK(f_->mark() == 0);
    CHECK(hi->mark() == 0);
    CHECK(hj->mark() == 0);
    CHECK(bi->mark() == 0);
    CHECK(bj->mark() == 0);
    CHECK(xj->mark() == 0);
    CHECK(xi->mark() == run + 2);
    CHECK(xi->free_vars() == vf_i1);

    f_->free_vars();
    CHECK(w.curr_run() == run + 10);
    CHECK(f_->mark() == run + 10);
    CHECK(hi->mark() == run + 10);
    CHECK(hj->mark() == run + 10);
    CHECK(bi->mark() == run + 10);
    CHECK(bj->mark() == run + 10);
    CHECK(xj->mark() == run + 10);
    CHECK(xi->mark() == run + 2);
    CHECK(f_->free_vars() == Vars());
    CHECK(hi->free_vars() == Vars(vf));
    CHECK(hj->free_vars() == vf_i1);
    CHECK(bi->free_vars() == vf_i1);
    CHECK(bj->free_vars() == vf_i1_j1);
    CHECK(xi->free_vars() == vf_i1);
    CHECK(xj->free_vars() == vf_i1_j1);
}

TEST_CASE("Def::nests") {
    Driver driver;
    driver.log().set(fe::Log::Level::Debug).set(&std::cerr);
    World& w = driver.world();

    auto nat    = w.type_nat();
    auto pi     = w.pi(nat, nat);
    auto f      = w.mut_lam(pi);
    auto g      = w.mut_lam(pi);
    auto h      = w.mut_lam(pi);
    auto z      = w.mut_lam({nat, nat}, nat);
    std::ignore = f->app(false, g, w.lit_nat(23));
    std::ignore = g->app(false, h, f->var());
    std::ignore = h->app(false, z, {h->var(), g->var()});
    std::ignore = z->app(false, z, z->var());

    SUBCASE("nests(Def*) on muts") {
        CHECK(f->nests(g));
        CHECK(g->nests(h));
        CHECK(f->nests(h));

        CHECK_FALSE(f->nests(f));
        CHECK_FALSE(g->nests(g));
        CHECK_FALSE(h->nests(h));
        CHECK_FALSE(g->nests(f));
        CHECK_FALSE(h->nests(g));
        CHECK_FALSE(h->nests(f));
    }

    SUBCASE("nests(Def*) on arbitrary Defs") {
        CHECK(f->nests(g->var()));  // g is nested in f
        CHECK(g->nests(h->body())); // h's body hangs below h, which is nested in g
        CHECK(f->nests(h->body())); // transitive via h's/g's free vars

        CHECK_FALSE(f->nests(f->var())); // f's var sits at f's level - like f->nests(f)
        CHECK_FALSE(f->nests(w.lit_nat(23)));
        CHECK_FALSE(g->nests(f->var()));
        CHECK_FALSE(h->nests(f->var()));
    }
}

TEST_CASE("Hole") {
    Driver driver;
    World& w = driver.world();
    auto nat = w.type_nat();
    auto n23 = w.lit_nat(23);

    auto hole1 = w.mut_hole(nat)->set("a");
    auto hole2 = w.mut_hole(nat)->set("b");
    auto hole3 = w.mut_hole(nat)->set("c");

    SUBCASE("Rewriter collapses an assigned chain") {
        hole1->set(hole2->set(hole3->set(n23)));
        auto rw = Rewriter(w);
        CHECK(rw.rewrite(hole1) == n23);
        CHECK(hole1->op() == hole2->find());
        CHECK(hole2->find() == n23);
        CHECK(hole3->find() == n23);
    }

    SUBCASE("Rewriter stops at the unset Hole") {
        hole1->set(hole2->set(hole3));
        auto rw = Rewriter(w);
        CHECK(rw.rewrite(hole1)->isa<Hole>());
        CHECK(hole1->op() == hole2->find());
        CHECK(hole2->find() == hole3);
    }

    SUBCASE("zonk collapses an assigned chain") {
        hole1->set(hole2->set(hole3->set(n23)));
        CHECK(hole1->zonk() == n23);
        CHECK(hole1->op() == hole2->find());
        CHECK(hole2->find() == n23);
        CHECK(hole3->find() == n23);
    }

    SUBCASE("zonk stops at the unset Hole") {
        hole1->set(hole2->set(hole3));
        CHECK(hole1->zonk() == hole3);
        CHECK(hole1->op() == hole2->find());
        CHECK(hole2->find() == hole3);
    }
}

namespace {

// An Analysis that never converges: every round claims to have learned something new.
class Oscillate : public Analysis {
public:
    Oscillate(World& world)
        : Analysis(world, "oscillate") {}

private:
    void finalize() override { invalidate(); }
};

class OscPhase : public RWPhase {
public:
    OscPhase(World& world)
        : RWPhase(world, "osc_phase", &analysis_)
        , analysis_(world) {}

private:
    Oscillate analysis_;
};

/// Minimal propagation analysis: joins the (abstract) argument into the callee's var at every App site.
class Prop : public Analysis {
public:
    Prop(World& world, bool sparse)
        : Analysis(world, "prop") {
        if (!sparse) make_dense();
    }

    void run_fixed_point() {
        for (bool todo = true; todo;) {
            reset();
            run();
            todo = this->todo();
        }
    }

private:
    const Def* join(const Def* var, const Def* def) {
        auto cur = lattice(var);
        if (!cur) return lattice(var, def), def;
        if (cur == def || cur == var) return cur;
        return pin(var), var;
    }

    const Def* rewrite_imm_App(const App* app) override {
        if (auto lam = app->callee()->isa_mut<Lam>(); lam && lam->is_set()) {
            auto j = join(lam->var(), rewrite(app->arg()));
            // Seed the abstract value into the rewriter map so the callee's body consumes it:
            // a no-op on the lattice when nothing changed, but re-installs the map entry each round.
            lattice(lam->var(), j);
        }
        return Analysis::rewrite_imm_App(app);
    }
};

} // namespace

TEST_CASE("Phase: fixed-point iteration cap") {
    Driver driver;
    driver.flags().max_fp_iters = 8;
    CHECK_THROWS_AS(Phase::run<OscPhase>(driver.world()), std::logic_error);
}

TEST_CASE("Analysis: sparse and dense reach the same fixed point") {
    Driver driver;
    World& w = driver.world();
    auto nat = w.type_nat();
    auto pi  = w.pi(nat, nat);

    auto f      = w.mut_lam(pi)->set(w.sym("f")); // f x = x
    std::ignore = f->set(w.lit_ff(), f->var());

    auto g = w.mut_lam(pi)->set(w.sym("g")); // g x = f x - facts about g's var flow onward into f's var via g's body
    std::ignore = g->set(w.lit_ff(), w.app(f, g->var()));

    auto r      = w.mut_lam(pi)->set(w.sym("r")); // r x = r 1 - self-recursive so the fixed point needs several rounds
    std::ignore = r->set(w.lit_ff(), w.app(r, w.lit_nat(1)));

    auto main1  = w.mut_lam(pi)->set(w.sym("main1")); // main1 x = g 5
    std::ignore = main1->set(w.lit_ff(), w.app(g, w.lit_nat(5)));
    main1->externalize();

    auto main2  = w.mut_lam(pi)->set(w.sym("main2")); // main2 x = g (r 2) - joins a second value into g's var
    std::ignore = main2->set(w.lit_ff(), w.app(g, w.app(r, w.lit_nat(2))));
    main2->externalize();

    Prop dense(w, false);
    dense.run_fixed_point();
    auto dense_lattice = Def2Def(dense.lattice());

    Prop sparse(w, true);
    sparse.run_fixed_point();
    const auto& sparse_lattice = sparse.lattice();

    // r's var joins 1 (self) and 2 (main) -> ⊤; sanity-check we computed something non-trivial
    CHECK(dense.is_top(r->var()));
    CHECK_FALSE(dense_lattice.empty());

    CHECK(dense_lattice.size() == sparse_lattice.size());
    for (auto [concr, abstr] : dense_lattice) {
        auto i = sparse_lattice.find(concr);
        REQUIRE_MESSAGE(i != sparse_lattice.end(), "missing lattice entry in sparse run");
        CHECK_MESSAGE(i->second == abstr, "diverging lattice entry");
    }
}
