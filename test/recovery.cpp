#include <format>
#include <initializer_list>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>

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
            CHECK(!app->callee()->isa<Poison>());
            if (app->callee() == w.type_idx() && app->arg()->has_poison())
                CHECK(app->arg() == w.poison(w.type_nat()));
            else
                CHECK(!app->arg()->isa<Poison>());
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

struct RecoveryFixture {
    Driver driver;
    World& w         = driver.world();
    const Nat* nat   = w.type_nat();
    const Def* b     = w.type_bool();
    const Level* lvl = w.type_level();
    const Lit* one   = w.lit_nat(1);
    const Lit* two   = w.lit_nat(2);
    const Lit* tt    = w.lit_tt();
    const Def* ty_i2 = w.type_idx(2);
    const Lit* i0_2  = w.lit_idx(2, 0);
    const Lit* i1_3  = w.lit_idx(3, 1);
    ast::AST ast{w};
    const ast::File* file = nullptr;
    size_t seen_errors_   = 0;

    const Poison* p() { return w.poison(); }
    const Poison* pnat() { return w.poison(nat); }
    const Poison* pbool() { return w.poison(b); }

    void expect_errors(std::initializer_list<std::string_view> needles) {
        auto& msgs = w.error().msgs();
        auto msg   = msgs.begin();
        for (size_t i = 0; i != seen_errors_ && msg != msgs.end(); ++i)
            ++msg;
        for (auto needle : needles) {
            if (msg == msgs.end()) {
                FAIL_CHECK("missing expected diagnostic: ", needle);
                continue;
            }
            CHECK_MESSAGE(msg->str.contains(needle), msg->str);
            ++msg;
            ++seen_errors_;
        }
        for (; msg != msgs.end(); ++msg) {
            FAIL_CHECK("unexpected diagnostic: ", msg->str);
            ++seen_errors_;
        }
        CHECK(w.error().num_errors() == seen_errors_);
    }

    void emit_demo(std::string code, std::initializer_list<std::string_view> errors) {
        REQUIRE(driver.load("demo"));
        auto parser = ast::Parser(ast);
        auto input  = std::istringstream(std::move(code));
        file        = parser.import(input, "demo.mim");
        REQUIRE(file);
        file->bind(ast);
        w.error().ack();
        {
            auto _ = w.recover();
            file->emit(ast);
        }
        expect_errors(errors);
    }

    const ast::Decl* decl(const char* name) { return file->scope()->at(w.sym(name)).decl; }

    const Def* local(const char* name) {
        auto def = decl(name)->def();
        REQUIRE(def);
        return def;
    }

    void check_missing_annex(const char* name) {
        auto [annex, sub] = decl(name)->annex_sub();
        REQUIRE(annex);
        auto flags = Annex::flags(annex->plugin_id(), annex->id.tag, sub);
        CHECK_FALSE(w.annex(annex->qualified(driver, w.sym(name))));
        CHECK_THROWS_AS(w.annex(flags), std::logic_error);
        CHECK_FALSE(w.annexes().flags(local(name)));
        CHECK(w.annexes().begin() == w.annexes().end());
    }

    ~RecoveryFixture() {
        check_world_invariants(w);
        CHECK(w.error().num_errors() == seen_errors_);
        if (!w.error().ok()) CHECK_THROWS_AS(w.error().ack(), Error::Bail);
    }
};

} // namespace

TEST_CASE_FIXTURE(RecoveryFixture, "Recovery: poison node, dump, rewrite, and fail") {
    SUBCASE("untyped and typed poison identity") {
        CHECK(!w.has_poison());
        auto untyped = p();
        CHECK(w.has_poison());
        auto typed = pnat();

        CHECK(untyped->type() == untyped);
        CHECK(untyped->deps().empty());
        CHECK(untyped->arity() == w.lit_nat_1());
        CHECK(w.poison(typed) == untyped);

        auto h_p = w.mut_hole_type();
        h_p->set(untyped);
        CHECK(w.poison(h_p) == untyped);

        auto h_n = w.mut_hole_type();
        h_n->set(nat);
        CHECK(w.poison(h_n) == typed);

        auto partial = w.sigma({nat, untyped});
        CHECK(w.poison(partial)->type() == partial);
    }

    SUBCASE("formatting and diagnostic rendering") {
        CHECK(std::format("{}", p()) == "<poison>");
        CHECK(std::format("{}", pnat()) == "<poison>:Nat");
        CHECK(driver.diag().render([&] { return std::format("{}, {}", p(), pnat()); }) == "<error>, <error>");

        auto x1 = w.mut_lam(w.pi(nat, nat))->set("x")->set(false, w.lit_nat(0));
        auto x2 = w.mut_lam(w.pi(nat, nat))->set("x")->set(false, one);
        CHECK(driver.diag().render([&] { return std::format("{}, {}, {}", x1, x2, pnat()); })
              == std::format("{}, {}, <error>", x1->unique_name(), x2->unique_name()));
    }

    SUBCASE("rewriter and world swap") {
        Driver d1, d2;
        World& w1 = d1.world();
        World& w2 = d2.world();
        auto pu   = w1.poison();
        auto pt   = w1.poison(w1.type_nat());

        Rewriter rw(w2);
        CHECK(!w2.has_poison());
        CHECK(rw.rewrite(pu) == w2.poison());
        CHECK(w2.has_poison());
        CHECK(rw.rewrite(pt) == w2.poison(w2.type_nat()));

        swap(w1, w2);
        CHECK(&pu->world() == &w2);
        check_world_invariants(w1);
        check_world_invariants(w2);
    }

    SUBCASE("recover and fail") {
        CHECK_FALSE(w.is_recovering());
        CHECK_THROWS_AS(w.fail(w.error().e({}, "fatal")), Error::Bail);
        {
            auto _ = w.recover();
            CHECK(w.is_recovering());
            CHECK(w.fail(w.error().e({}, "recoverable")) == p());
            CHECK(w.fail(w.error().e({}, "typed"), nat) == pnat());
        }
        CHECK_FALSE(w.is_recovering());
        expect_errors({"recoverable", "typed"});
    }
}

TEST_CASE_FIXTURE(RecoveryFixture, "Recovery: poison propagation and reachability") {
    SUBCASE("has_poison on mutables, unset, holes, and vars") {
        auto pi = w.mut_pi(w.type());
        pi->set(p(), nat);
        CHECK(pi->var()->has_poison());
        pi->unset();
        CHECK(pi->has_poison()); // type_ remains <poison> after unset

        auto lam = w.mut_lam(w.pi(nat, nat));
        lam->set(false, w.lit_nat(0));
        auto tup = w.tuple({lam});
        CHECK(!tup->has_poison());
        lam->set(false, pnat());
        CHECK(tup->has_poison());
        lam->unset();
        CHECK(!lam->has_poison());

        auto r       = w.mut_pi(w.type())->set_dom(nat)->var();
        auto s       = w.mut_pi(w.type())->set_dom(w.arr(r, nat))->var();
        auto dyn_arr = w.mut_arr(w.type());
        dyn_arr->set_shape(s);
        auto dyn_var    = dyn_arr->var();
        auto gid_before = w.curr_gid();
        CHECK(!dyn_var->has_poison());
        CHECK(w.curr_gid() == gid_before);
        {
            auto _f = w.freeze();
            CHECK(!dyn_var->has_poison());
            CHECK(w.lit(nat, 999999) == nullptr);
        }

        auto h_mut  = w.mut_hole_type();
        auto mut_pi = w.mut_pi(w.type());
        mut_pi->set(h_mut, nat);
        CHECK(!mut_pi->has_poison());
        auto mut_lam = w.mut_lam(mut_pi);
        mut_lam->set(false, w.lit_nat(0));
        CHECK(!mut_lam->has_poison());
        h_mut->set(p());
        CHECK(mut_pi->has_poison());
        CHECK(mut_lam->has_poison());

        auto inner = w.mut_lam(w.pi(nat, nat));
        auto outer = w.mut_lam(w.pi(nat, nat));
        outer->set(false, w.app(inner, w.lit_nat(0)));
        CHECK(!outer->has_poison());
        inner->set(false, pnat());
        CHECK(outer->has_poison());

        auto h1 = w.mut_hole_type();
        auto h2 = w.mut_hole_type();
        auto h3 = w.mut_hole_type();
        h1->set(h2);
        h2->set(h3);
        auto pi_h1 = w.pi(h1, nat);
        CHECK(!h1->has_poison());
        CHECK(!pi_h1->has_poison());
        h3->set(p());
        CHECK(pi_h1->has_poison());
        CHECK(h1->has_poison());

        auto var_binder = w.mut_pi(w.type())->set_dom(nat);
        auto holder     = w.mut_lam(w.pi(nat, nat));
        auto imm_var    = w.tuple({var_binder->var(), one});
        holder->set(false, var_binder->var());
        CHECK(!holder->has_poison());
        var_binder->set_codom(nat);
        var_binder->unset()->set(p(), nat);
        CHECK(holder->has_poison());

        REQUIRE_FALSE(imm_var->has_poison());
        CHECK(World::has_reachable_poison({imm_var}));

        auto h_leaf = w.mut_hole(nat);
        auto h_mid  = w.mut_lam(w.pi(nat, nat))->set(false, h_leaf);
        auto imm_m  = w.tuple({h_mid, one});
        h_leaf->set(pnat());
        REQUIRE_FALSE(imm_m->has_poison());
        CHECK(World::has_reachable_poison({imm_m}));
    }

    SUBCASE("normalizer skips poison behind mutable references") {
        auto pi   = w.pi(nat, nat);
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
            leaf->set(false, pnat());
            CHECK(w.app(axm, root) == pnat());
        }

        SUBCASE("poison in the argument's binder skips the normalizer") {
            auto unary = w.axm(normalize, 1, 0, pi);
            auto arg   = leaf->var();
            leaf->set(false, pnat());
            REQUIRE_FALSE(arg->has_poison());
            CHECK(w.app(unary, arg) == pnat());
        }

        SUBCASE("a hole solved to poison skips the normalizer") {
            auto hole = w.mut_hole(nat);
            leaf->set(false, hole);
            hole->set(pnat());
            REQUIRE_FALSE(root->has_poison());
            CHECK(w.app(axm, root) == pnat());
        }

        SUBCASE("late poison in an earlier argument skips the normalizer") {
            auto curried = w.axm(normalize, 2, 0, w.pi(pi, pi));
            auto partial = w.app(curried, root);
            REQUIRE(partial->isa<App>());
            leaf->set(false, pnat());
            REQUIRE_FALSE(partial->has_poison());
            CHECK(w.app(partial, w.lit_nat(0)) == pnat());
        }

        SUBCASE("an unknown index extent stays out of the normalizer") {
            auto ctor = w.axm(normalize, 1, 0, w.pi(w.type(), nat));
            auto size = pnat();
            auto idx  = w.type_idx(size);
            CHECK(Idx::isa(idx) == size);
            CHECK(idx->type() == w.type());
            CHECK(idx->has_poison());
            CHECK(w.app(ctor, idx) == pnat());
            CHECK(w.app(ctor, w.type_idx(3)) == marker);
        }

        SUBCASE("clean recursive argument reaches the normalizer") {
            (void)pnat();
            leaf->set(false, w.app(root, w.lit_nat(0)));
            CHECK(w.app(axm, root) == marker);
        }
    }

    SUBCASE("normalizers suspend recovery and beta skips 2-hop poison") {
        auto _                = w.recover();
        static bool continued = false;
        continued             = false;
        auto bad_norm         = [](const Def*, const Def*, const Def* arg) -> const Def* {
            auto res  = arg->world().app(arg, arg);
            continued = true;
            return res;
        };
        auto axm = w.axm(bad_norm, 1, 0, w.pi(nat, nat));
        CHECK_THROWS_AS(w.app(axm, one), Error::Bail);
        CHECK_FALSE(continued);

        auto pi_nn   = w.pi(nat, nat);
        auto leaf    = w.mut_lam(pi_nn);
        auto mid     = w.mut_lam(pi_nn)->set(false, w.app(leaf, w.lit_nat(0)));
        auto root_ff = w.mut_lam(pi_nn)->set(false, w.app(mid, w.lit_nat(0)));
        auto root    = w.mut_lam(pi_nn)->set(true, w.app(mid, w.lit_nat(0)));
        leaf->set(false, pnat());
        REQUIRE_FALSE(root_ff->has_poison());
        REQUIRE_FALSE(root->has_poison());
        CHECK(w.app(root_ff, w.lit_nat(0))->isa<App>());
        CHECK(w.app(root, w.lit_nat(0)) == pnat());
    }
}

TEST_CASE_FIXTURE(RecoveryFixture, "Recovery: Check on poison") {
    auto ptype = w.poison(w.type());

    SUBCASE("alpha, test_alpha, and is_uniform") {
        CHECK(Check::alpha(p(), nat));
        CHECK(!Check::test_alpha(p(), nat));
        CHECK(w.sigma({nat, p()})->isa<Sigma>());
        CHECK(!Check::is_uniform({p(), p()}));
        CHECK(w.sigma({p(), p()})->isa<Sigma>());

        CHECK(!Check::alpha(pbool(), nat));
        CHECK(!Check::alpha(nat, pbool()));
        CHECK(!Check::alpha(pbool(), one));
        CHECK(!Check::alpha(pbool(), pnat()));
        CHECK(!Check::alpha(pbool(), lvl));
        CHECK(Check::alpha(pnat(), one));
        CHECK(Check::alpha(ptype, nat));
        CHECK(Check::alpha(nat, ptype));
        CHECK(!Check::test_alpha(ptype, nat));

        auto h1 = w.mut_hole_type();
        CHECK(Check::alpha(h1, p()));
        CHECK(h1->op() == p());

        auto h_ty_bad = w.mut_hole_type();
        CHECK(!Check::alpha(h_ty_bad, pbool()));
        CHECK(!h_ty_bad->is_set());

        auto h_nat_bad = w.mut_hole(nat);
        CHECK(!Check::alpha(h_nat_bad, pbool()));
        CHECK(!h_nat_bad->is_set());

        auto h_nat_ok = w.mut_hole(nat);
        CHECK(Check::alpha(h_nat_ok, pnat()));
        CHECK(h_nat_ok->op() == pnat());

        auto h_ty_ok = w.mut_hole_type();
        CHECK(Check::alpha(h_ty_ok, ptype));
        CHECK(h_ty_ok->op() == ptype);
    }

    SUBCASE("coerce") {
        CHECK(Check::coerce(p(), one) == one);
        CHECK(Check::coerce(p(), lvl) == p());
        CHECK(Check::coerce(nat, p()) == pnat());
        CHECK(Check::coerce(pbool(), one) == nullptr);
        CHECK(Check::coerce(pbool(), lvl) == nullptr);
        CHECK(Check::coerce(ptype, one) == one);

        auto h2 = w.mut_hole_type();
        CHECK(Check::coerce(h2, p()) == p());
        CHECK(h2->op() == p());

        CHECK(Check::coerce(nat, pnat()) == pnat());
        CHECK(Check::coerce(b, pnat()) == nullptr);
    }

    SUBCASE("2-hop mutable poison does not unite") {
        auto pi_nn = w.pi(nat, nat);
        auto leaf  = w.mut_lam(pi_nn);
        auto mid   = w.mut_lam(pi_nn)->set(false, w.app(leaf, w.lit_nat(0)));
        auto root1 = w.mut_lam(pi_nn)->set(false, w.app(mid, w.lit_nat(0)));
        auto root2 = w.mut_lam(pi_nn)->set(false, w.app(mid, w.lit_nat(0)));
        leaf->set(false, pnat());
        CHECK(!root1->has_poison());
        CHECK(World::has_reachable_poison({root1}));
        CHECK(Check::alpha(root1, root2));
        CHECK(root1->repr() != root2->repr());
    }
}

TEST_CASE_FIXTURE(RecoveryFixture, "Recovery: World edge cases") {
    auto _ = w.recover();

    SUBCASE("declared sigma sort") {
        auto fields = DefVec{w.type(), nat};
        CHECK(w.mut_sigma(w.type_pending(), 2)->set(fields)->type() == w.type<1>());
        {
            auto _nr = fe::Restore(w.state().pod.recovering, false);
            CHECK_THROWS_AS(w.mut_sigma(w.type(), 2)->set(fields), Error::Bail);
        }
        auto sig = w.mut_sigma(w.type(), 2)->set(fields);
        CHECK(sig->type() == p());
        CHECK(sig->has_poison());
        expect_errors({"declared sort of sigma"});
    }

    SUBCASE("rule matching and pe-fuel") {
        auto rho  = w.rho(nat, b);
        auto rule = w.mut_rule(rho);
        rule->set_meta(nat);
        rule->set(nat, rule->var(), tt, tt);
        CHECK(rule->fire(w.lit_nat(3)) == tt);
        CHECK(rule->fire(pnat()) == nullptr);
        CHECK(w.fire(p(), one) == p());
        CHECK(w.fire(w.poison(rho), one) == pbool());
        CHECK(w.fire(rule, pnat()) == pbool());
        CHECK(w.fire(pnat(), one) == p());
        expect_errors({"callee is not a rewrite rule"});
        CHECK(w.fire(rule, pbool()) == pbool());
        expect_errors({"argument is not assignable to the rule's domain"});

        auto kind = w.type<1>();
        auto id   = w.mut_rule(w.rho(kind, kind))->set_meta(kind);
        id->set_lhs(id->var())->set_guard(tt)->set_rhs(id->var());
        CHECK(w.fire(id, w.type()) == w.type());
        CHECK(id->fire(lvl) == nullptr);

        auto _fuel = fe::Restore(w.flags().pe_fuel, u32(4));
        auto step  = w.axm(w.pi(nat, nat));
        auto loop  = w.mut_lam(w.pi(nat, nat));
        loop->set(true, w.app(loop, w.app(step, loop->var())));
        CHECK(w.app(loop, one) == pnat());
        expect_errors({"ran out of fuel"});

        auto pi_nn   = w.pi(nat, nat);
        auto leaf    = w.mut_lam(pi_nn);
        auto mid     = w.mut_lam(pi_nn)->set(false, w.app(leaf, w.lit_nat(0)));
        auto root    = w.mut_lam(pi_nn);
        auto dep_rho = w.mut_rho(w.type());
        dep_rho->set_dom(nat);
        dep_rho->set_codom(w.type_idx(w.app(root, dep_rho->var())));
        root->set(true, w.app(mid, root->var()));
        leaf->set(false, pnat());
        REQUIRE_FALSE(dep_rho->has_poison());
        auto r = w.mut_pi(w.type())->set_dom(dep_rho)->var();
        CHECK(w.fire(r, one) == w.poison(w.type_idx(pnat())));
    }

    SUBCASE("tuple with poison type, check_tuple, and lenient mode") {
        CHECK(w.tuple(p(), {}) == w.poison(w.sigma()));
        CHECK(w.tuple(p(), {one}) == pnat());
        CHECK(w.tuple(p(), {w.type<0>()}) == w.poison(w.type<1>()));
        CHECK(w.tuple(p(), {w.type<0>(), one}) == w.poison(w.sigma({w.type<1>(), nat})));
        CHECK(w.tuple(p(), {one, two}) == w.poison(w.arr(two, nat)));

        auto pp = w.tuple({p(), p()});
        CHECK(pp->isa<Tuple>());
        CHECK(pp->type() == w.sigma({p(), p()}));
        CHECK(pp->arity() == two);
        CHECK(Check::coerce(nat, pp) == nullptr);
        CHECK(w.extract(pp, i0_2) == p());

        auto sig     = w.sigma({nat, b});
        auto ok_tup  = w.tuple(sig, {one, tt});
        auto bad_tup = w.tuple(sig, {tt, one});
        CHECK(bad_tup == w.poison(sig));
        expect_errors({"tuple element is not assignable", "tuple element is not assignable"});

        static bool norm_called = false;
        norm_called             = false;
        auto norm               = [](const Def*, const Def*, const Def* arg) -> const Def* {
            norm_called = true;
            return arg->world().lit_nat(42);
        };
        auto axm = w.axm(norm, 1, 0, w.pi(sig, nat));
        CHECK(w.app(axm, bad_tup) == pnat());
        CHECK_FALSE(norm_called);
        CHECK(w.app(axm, ok_tup) == w.lit_nat(42));
        CHECK(norm_called);

        CHECK(w.tuple(sig, {one, tt, one}) == w.poison(sig));
        expect_errors({"tuple has 3 elements"});

        auto dep_idx_sig = w.mut_sigma(w.type(), 2);
        dep_idx_sig->set(0, nat);
        dep_idx_sig->set(1, w.type_idx(dep_idx_sig->var()->proj(2, 0)));
        CHECK(w.tuple(dep_idx_sig, {tt, i0_2}) == w.poison(dep_idx_sig));
        expect_errors({"tuple element is not assignable"});

        {
            auto _l  = w.lenient();
            auto len = w.tuple(sig, {tt, one});
            CHECK(len->isa<Tuple>());
        }

        auto T = w.mut_pi(w.type())->set(p(), nat)->var();
        auto x = w.mut_pi(w.type())->set(T, nat)->var();
        auto y = w.mut_pi(w.type())->set(T, nat)->var();
        CHECK(w.tuple({x, y}) == p());
    }

    SUBCASE("freeze and unset mutables in extract and insert") {
        auto i_dyn   = w.mut_pi(w.type())->set_dom(ty_i2)->var();
        auto i_fresh = w.mut_pi(w.type())->set_dom(ty_i2)->var();
        auto dep_sig = w.mut_sigma(w.type<1>(), 2);
        dep_sig->set(0, w.type());
        dep_sig->set(1, dep_sig->var()->proj(2, 0));
        auto t_dep    = w.mut_pi(w.type())->set_dom(dep_sig)->var();
        auto ok_sig   = w.sigma({nat, b});
        auto t_ok     = w.mut_pi(w.type())->set_dom(ok_sig)->var();
        auto elem     = w.extract(w.tuple({nat, b}), i_dyn);
        auto value    = w.mut_pi(w.type())->set_dom(elem)->var();
        auto nest_sig = w.sigma({w.arr(w.lit_nat(3), nat), b});
        auto t_nest   = w.mut_pi(w.type())->set_dom(nest_sig)->var();
        auto psig     = w.poison(ok_sig);
        auto nested_i = w.tuple({i0_2, i1_3});
        REQUIRE(w.extract(t_nest, i0_2));
        {
            auto _f = w.freeze();
            CHECK(w.extract(psig, i_fresh) == nullptr);
            CHECK(w.extract(t_dep, i_fresh) == nullptr);
            CHECK(w.insert(t_ok, i_fresh, value) == nullptr);
            CHECK(w.insert(t_dep, i_fresh, one) == nullptr);
            CHECK(w.insert(t_nest, nested_i, one) == nullptr);
        }

        auto unset_arr = w.mut_arr(w.type());
        unset_arr->set_shape(two);
        CHECK(w.extract(w.poison(unset_arr), i0_2) == p());
        CHECK(w.insert(w.poison(unset_arr), i0_2, one) == w.poison(unset_arr));

        auto unset_arr_23 = w.mut_arr(w.type());
        unset_arr_23->set_shape(w.tuple({two, w.lit_nat(3)}));
        CHECK(w.insert(w.poison(unset_arr_23), w.tuple({i0_2, i1_3}), one) == w.poison(unset_arr_23));

        auto unset_arr_232 = w.mut_arr(w.type());
        unset_arr_232->set_shape(w.tuple({two, w.lit_nat(3), two}));
        CHECK(w.insert(w.poison(unset_arr_232), w.tuple({i0_2, i1_3}), one) == w.poison(unset_arr_232));

        auto r             = w.mut_pi(w.type())->set_dom(nat)->var();
        auto s             = w.mut_pi(w.type())->set_dom(w.arr(r, nat))->var();
        auto valid_dyn_idx = w.mut_pi(w.type())->set_dom(w.type_indices(s))->var();
        auto unset_arr_dyn = w.mut_arr(w.type());
        unset_arr_dyn->set_shape(s);
        CHECK(w.extract(w.poison(unset_arr_dyn), valid_dyn_idx) == p());

        auto unset_sig = w.mut_sigma(w.type(), 2);
        auto p_unset   = w.poison(unset_sig);
        CHECK(w.insert(p_unset, i0_2, one) == p_unset);
        CHECK(w.insert(p_unset, i_dyn, one) == p_unset);
        unset_sig->var();
        CHECK(w.extract(p_unset, i0_2) == p());
        CHECK(w.extract(p_unset, i_dyn) == p());
        CHECK(w.insert(p_unset, i_dyn, one) == p_unset);
        unset_sig->set(0, nat);
        CHECK(w.insert(p_unset, i0_2, tt) == p_unset);
        expect_errors({"value is not assignable to element type"});

        auto p_empty = w.poison(w.sigma());
        CHECK(w.extract(p_empty, w.lit_idx(0, 0)) == p());
        CHECK(w.insert(p_empty, w.lit_idx(0, 0), one) == p_empty);

        {
            Driver fresh;
            World& fw    = fresh.world();
            auto empty_s = fw.sigma();
            auto empty_v = fw.mut_pi(fw.type())->set_dom(empty_s)->var();
            CHECK(fw.insert(empty_v, fw.lit_idx(0, 0), fw.lit_nat(1)) == fw.tuple());
            CHECK(!fw.has_poison());
            CHECK(fw.error().ok());

            auto fw_unset = fw.mut_sigma(fw.type(), 2);
            auto fw_v     = fw.mut_pi(fw.type())->set_dom(fw_unset)->var();
            auto fw_dyn   = fw.mut_pi(fw.type())->set_dom(fw.type_idx(2))->var();
            CHECK_THROWS_AS(fw.insert(fw_v, fw.lit_idx(2, 0), fw.lit_nat(1)), Error::Bail);
            CHECK_THROWS_AS(fw.insert(fw_v, fw_dyn, fw.lit_nat(1)), Error::Bail);
        }

        auto unset_sig2 = w.mut_sigma(w.type(), 2);
        auto unset_v    = w.mut_pi(w.type())->set_dom(unset_sig2)->var();
        CHECK(w.insert(unset_v, i0_2, one) == w.poison(unset_sig2));
        CHECK(w.insert(unset_v, i_dyn, one) == w.poison(unset_sig2));
        expect_errors({"cannot insert into an incomplete tuple type", "cannot insert into an incomplete tuple type"});

        auto dep_ok = w.mut_sigma(w.type(), 2);
        dep_ok->set(0, nat);
        dep_ok->set(1, w.type_idx(dep_ok->var()->proj(2, 0)));
        auto dep_res = w.extract(w.poison(dep_ok), i_dyn);
        CHECK(dep_res->isa<Poison>());
        CHECK(!Poison::isa_untyped(dep_res));
        CHECK(w.insert(w.poison(dep_ok), i_dyn, p()) == w.poison(dep_ok));
        CHECK(w.insert(w.poison(dep_ok), i_dyn, one) == w.poison(dep_ok));
        expect_errors({"value is not assignable to element type"});

        auto arr_t   = w.arr(two, nat);
        auto arr_val = w.pack(two, w.lit_nat_0());
        auto p_idx1  = w.poison(w.type_idx(1));
        CHECK(w.extract(arr_val, p_idx1) == w.poison(arr_t));
        CHECK(w.insert(arr_val, p_idx1, tt) == w.poison(arr_t));
        expect_errors({"value is not assignable to element type"});

        auto axm_idx  = w.axm(w.pi(w.pi(nat, nat), ty_i2));
        auto m        = w.mut_lam(w.pi(nat, nat));
        auto late_idx = w.app(axm_idx, m);
        m->set(false, pnat());
        REQUIRE(late_idx->has_poison());
        REQUIRE_FALSE(late_idx->isa<Poison>());
        CHECK(w.extract(t_ok, late_idx) == p());
        CHECK(w.insert(t_ok, late_idx, one) == w.poison(ok_sig));
        CHECK(w.insert(w.mut_pi(w.type())->set_dom(unset_arr)->var(), late_idx, one) == w.poison(unset_arr));
    }

    SUBCASE("dependent literal rewrite, match, nominal, and singleton") {
        auto pi = w.mut_pi(w.type<1>())->set_dom(w.type());
        pi->set_codom(w.single(w.lit(pi->var(), 0)));
        CHECK(w.app(w.mut_lam(pi), one) == p());
        expect_errors({"argument is not assignable to callee's domain"});

        auto var     = w.variant({nat, b});
        auto nom_var = w.nom(2, var);
        CHECK(w.inj(var, 0, pnat())->type() == var);
        CHECK(w.inj(nom_var, 0, pbool()) == w.poison(nom_var));
        expect_errors({"value is not assignable to case 0"});

        auto nom = w.nom(1, nat);
        CHECK(w.nom(99, lvl) == p());
        expect_errors({"`Level` cannot be wrapped"});
        CHECK(w.struc(w.poison(nom)) == pnat());
        CHECK(w.unwrap(w.poison(w.single(one))) == one);

        auto arm_nat        = w.mut_lam(w.pi(nat, nat))->set(false, one);
        auto arm_bool_codom = w.mut_lam(w.pi(b, b))->set(false, tt);
        auto scrut_var      = w.mut_lam(w.pi(var, nat))->var();
        CHECK(w.match({scrut_var, pnat(), pbool()}) == p());
        expect_errors({"arm of a match expression does not have a function type",
                       "arm of a match expression does not have a function type"});
        CHECK(w.match({scrut_var, arm_nat, arm_bool_codom}) == pnat());
        expect_errors({"codomain `Bool` of match-expression arm differs from `Nat`"});

        CHECK(w.checked_lit(ty_i2, 5) == w.poison(ty_i2));
        expect_errors({"index `5` does not fit within arity `2`"});

        auto p_idx_ty = w.type_idx(pnat());
        CHECK(w.checked_lit(p_idx_ty, 1) == w.poison(p_idx_ty));

        CHECK(w.pack(two, w.lit_level_0()) == p());
        expect_errors({"`Level` has no type and cannot be an array body"});

        auto h_dom = w.mut_hole_type();
        auto p_var = w.mut_pi(w.type())->set_dom(h_dom)->var();
        h_dom->set(p());
        CHECK(w.pack(two, p_var) == p());

        auto bot_tup = w.bot(w.sigma({nat, p()}));
        CHECK(bot_tup->isa<Tuple>());
        CHECK(bot_tup->op(0) == w.bot(nat));
        CHECK(bot_tup->op(1) == p());
        CHECK(w.top(w.arr(two, p())) == p());
    }

    SUBCASE("level solving and level hole resolving to poison") {
        auto l0 = w.lit_level_0();
        CHECK(w.level({w.poison(w.type()), nat}) == l0);
        CHECK(w.level({w.poison(w.type<1>()), nat}) == w.lit_level_1());
        CHECK(w.level({p(), nat}) == p());

        auto partial_sig = w.sigma({nat, p()});
        CHECK(partial_sig->type() == p());
        CHECK(Check::coerce(w.type<1>(), partial_sig) == partial_sig);

        auto hole = w.mut_hole_level();
        auto t    = w.type(hole);
        hole->set(w.poison(lvl));
        CHECK(t->zonk() == p());
        CHECK(Check::coerce(w.type<2>(), t->zonk()) == w.poison(w.type<2>()));

        auto h_amb1 = w.mut_hole_level();
        auto h_amb2 = w.mut_hole_level();
        auto h_bad  = w.mut_hole_level();
        auto h_ok1  = w.mut_hole_level();
        auto h_ok2  = w.mut_hole_level();
        w.postpone(w.lmax({h_bad, w.lit_level(2)})->as<LMax>(), w.lit_level(1));
        w.postpone(w.lmax({h_amb1, h_amb2})->as<LMax>(), w.lit_level(1));
        w.postpone(w.lmax({h_ok1, h_ok2})->as<LMax>(), l0);
        w.solve_levels();
        CHECK(h_bad->zonk() == w.poison(lvl));
        CHECK(h_amb1->zonk() == w.poison(lvl));
        CHECK(h_amb2->zonk() == w.poison(lvl));
        CHECK(h_ok1->zonk() == l0);
        CHECK(h_ok2->zonk() == l0);
        expect_errors({"universe level", "ambiguous universe levels"});
    }
}

TEST_CASE_FIXTURE(RecoveryFixture, "Recovery: declaration and annex tables") {
    SUBCASE("omits a missing annex alias while keeping its local type") {
        emit_demo(R"(
            anx let bad: Nat = tt;
            anx other = bad;
            let wrong: Bool = other;
        )",
                  {"value bound to `bad` is not assignable", "value bound to `wrong` is not assignable"});

        CHECK(local("bad") == pnat());
        CHECK(local("other") == local("bad"));
        check_missing_annex("bad");
        CHECK_FALSE(w.annexes().sym2flags().contains(w.sym("demo.bad.other")));
        CHECK_FALSE(w.annex(w.sym("demo.bad.other")));
    }

    SUBCASE("diagnoses a second external name after a bad first annotation") {
        emit_demo(
            R"(
            lam original (x: Nat): Nat = x;
            extern let first: Bool = original;
            extern let second = original;
        )",
            {"value bound to `first` is not assignable", "`first` is external already and cannot take a second name"});

        CHECK(local("first") == pbool());
        CHECK(local("second") == local("original"));
    }

    SUBCASE("diagnoses a second external name when its annotation fails") {
        emit_demo(
            R"(
            extern lam first (x: Nat): Nat = x;
            extern let second: Bool = first;
        )",
            {"value bound to `second` is not assignable", "`first` is external already and cannot take a second name"});

        CHECK(local("second") == pbool());
        CHECK(w.externals()[w.sym("first")] == local("first"));
    }

    SUBCASE("retains unrelated externals, annexes and aliases") {
        emit_demo(R"(
            let unknown = 1 2;
            extern lam valid (x: Nat): Nat = x;
            anx let good = 42;
            anx alias_good = good;
        )",
                  {"callee is not of function type"});

        CHECK(w.externals()[w.sym("valid")] == local("valid"));
        CHECK(w.annex(w.sym("demo.good")) == w.lit_nat(42));
        CHECK(w.annex(w.sym("demo.good.alias_good")) == w.lit_nat(42));
    }

    SUBCASE("rejects a non-type parameter with one diagnostic") {
        emit_demo(R"(
            extern lam f (x: 5) @ff: Nat = 1;
        )",
                  {"`5` is not a type"});

        CHECK_FALSE(w.externals()[w.sym("f")]);
        CHECK(w.externals().muts().empty());
    }

    SUBCASE("annex attach returns nullptr when skipped") {
        REQUIRE(driver.load("demo"));
        auto _        = w.recover();
        auto& annexes = w.annexes();
        auto plugin   = *Annex::mangle("demo");
        auto unloaded = *Annex::mangle("unloaded");
        auto valid    = w.mut_lam(nat, nat)->set("valid")->set(false, w.lit_nat(42));
        auto dup      = w.mut_lam(nat, nat)->set("dup")->set(false, w.lit_nat(7));

        REQUIRE(annexes.attach(plugin, 0, 0, w.sym("demo.valid"), valid) == valid);
        CHECK(annexes.attach(unloaded, 0, 0, w.sym("unloaded.x"), valid) == nullptr);

        w.fail(w.error().e({}, "boom"));
        CHECK(annexes.attach(unloaded, 0, 0, w.sym("unloaded.x"), valid) == nullptr);
        CHECK(annexes.attach(plugin, 0, 0, w.sym("demo.other"), dup) == nullptr);
        CHECK(annexes.attach(plugin, 1, 0, w.sym("demo.valid"), dup) == nullptr);
        CHECK_FALSE(dup->is_annex());
        CHECK(annexes.size() == 1);
        CHECK(w.annex(w.sym("demo.valid")) == valid);
        expect_errors({"boom"});
    }
}
