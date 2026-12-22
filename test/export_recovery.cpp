#include <initializer_list>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>

#include <doctest/doctest.h>

#include <mim/driver.h>

#include <mim/ast/ast.h>
#include <mim/ast/parser.h>

using namespace mim;

namespace {

struct ExportRecovery {
    Driver driver;
    World& w = driver.world();
    ast::AST ast{w};
    const ast::File* file = nullptr;

    void emit(std::string code, std::initializer_list<std::string_view> errors) {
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
        CHECK(w.error().num_errors() == errors.size());
        auto msg = w.error().msgs().begin();
        for (auto expected : errors) {
            if (msg == w.error().msgs().end()) break;
            CHECK_MESSAGE(msg->str.contains(expected), msg->str);
            ++msg;
        }
        for (; msg != w.error().msgs().end(); ++msg)
            FAIL_CHECK("unexpected diagnostic: ", msg->str);
        CHECK_THROWS_AS(w.error().ack(), Error::Bail);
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
};

} // namespace

TEST_CASE_FIXTURE(ExportRecovery, "Recover: exports exclude a mutual function that reaches a failed body") {
    emit(R"(
        mutual
            extern lam root (x: Nat) @ff: Nat = middle x;
            lam middle (x: Nat) @ff: Nat = leaf x;
            lam leaf (x: Nat) @ff: Nat = tt;
        end
    )",
         {"function body is not assignable to its declared codomain"});

    for (auto name : {"root", "middle", "leaf"}) {
        auto lam = local(name)->as<Lam>();
        CHECK(lam->dom() == w.type_nat());
        CHECK(lam->codom() == w.type_nat());
    }
    CHECK(local("leaf")->as<Lam>()->body() == w.poison(w.type_nat()));
    CHECK_FALSE(w.externals()[w.sym("root")]);
    CHECK(w.externals().muts().empty());

    auto root = local("root")->as_mut<Lam>();
    root->externalize();
    CHECK_FALSE(root->is_external());
    CHECK_FALSE(w.externals()[w.sym("root")]);
}

TEST_CASE_FIXTURE(ExportRecovery, "Recover: exports exclude an external after a type hole solves to poison") {
    emit(R"(
        extern lam unresolved (x: ?) @ff = x;
        let unknown = 1 2;
        let solved = unresolved unknown;
    )",
         {"callee is not of function type"});

    CHECK(Hole::find(local("unresolved")->as<Lam>()->dom()) == w.poison());
    CHECK(local("solved")->isa<Poison>());
    CHECK_FALSE(w.externals()[w.sym("unresolved")]);
    CHECK(w.externals().begin() == w.externals().end());
}

TEST_CASE_FIXTURE(ExportRecovery,
                  "Recover: exports exclude an annex and its alias after a type hole solves to poison") {
    emit(R"(
        lam unresolved (x: ?) @ff = x;
        anx let stored = unresolved;
        anx saved = stored;
        let unknown = 1 2;
        let solved = unresolved unknown;
    )",
         {"callee is not of function type"});

    auto lam = local("unresolved")->as<Lam>();
    CHECK(Hole::find(lam->dom()) == w.poison());
    CHECK(local("stored") == lam);
    CHECK(local("saved") == lam);
    CHECK(local("solved")->isa<Poison>());
    check_missing_annex("stored");
    CHECK_FALSE(w.annex(w.sym("demo.stored.saved")));
}

TEST_CASE_FIXTURE(ExportRecovery, "Recover: exports exclude a partial tuple but keep its fields locally") {
    emit(R"(
        let unknown = 1 2;
        anx let partial = (42, unknown);
    )",
         {"callee is not of function type"});

    auto [first, second] = local("partial")->as<Tuple>()->projs<2>();
    CHECK(first == w.lit_nat(42));
    CHECK(second == w.poison());
    check_missing_annex("partial");
}

TEST_CASE_FIXTURE(ExportRecovery, "Recover: exports omit a missing annex alias but keep its local type") {
    emit(R"(
        anx let bad: Nat = tt;
        anx other = bad;
        let wrong: Bool = other;
    )",
         {"value bound to `bad` is not assignable", "value bound to `wrong` is not assignable"});

    CHECK(local("bad") == w.poison(w.type_nat()));
    CHECK(local("other") == local("bad"));
    check_missing_annex("bad");
    CHECK_FALSE(w.annexes().sym2flags().contains(w.sym("demo.bad.other")));
    CHECK_FALSE(w.annex(w.sym("demo.bad.other")));
}

TEST_CASE_FIXTURE(ExportRecovery, "Recover: exports diagnose a second name after a bad first annotation") {
    emit(R"(
        lam original (x: Nat): Nat = x;
        extern let first: Bool = original;
        extern let second = original;
    )",
         {"value bound to `first` is not assignable", "`first` is external already and cannot take a second name"});

    CHECK(local("first") == w.poison(w.type_bool()));
    CHECK(local("second") == local("original"));
}

TEST_CASE_FIXTURE(ExportRecovery, "Recover: exports diagnose a second name when its annotation fails") {
    emit(R"(
        extern lam first (x: Nat): Nat = x;
        extern let second: Bool = first;
    )",
         {"value bound to `second` is not assignable", "`first` is external already and cannot take a second name"});

    CHECK(local("second") == w.poison(w.type_bool()));
    CHECK(w.externals()[w.sym("first")] == local("first"));
}

TEST_CASE_FIXTURE(ExportRecovery, "Recover: exports retain unrelated functions, annexes and aliases") {
    emit(R"(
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

TEST_CASE_FIXTURE(ExportRecovery, "Recover: exports exclude a non-type parameter with one diagnostic") {
    emit(R"(
        extern lam f (x: 5) @ff: Nat = 1;
    )",
         {"`5` is not a type"});

    CHECK_FALSE(w.externals()[w.sym("f")]);
    CHECK(w.externals().muts().empty());
}

TEST_CASE("Recover: prune_exports removes entries poisoned after registration") {
    Driver driver;
    REQUIRE(driver.load("demo"));
    auto& w         = driver.world();
    auto _          = w.recover();
    auto nat        = w.type_nat();
    auto hole       = w.mut_hole(nat);
    auto pending    = w.mut_lam(nat, nat)->set("pending")->set(false, hole);
    auto valid      = w.mut_lam(nat, nat)->set("valid")->set(false, w.lit_nat(42));
    auto& externals = w.externals();
    auto& annexes   = w.annexes();
    auto plugin     = *Annex::mangle("demo");
    externals.externalize(pending);
    externals.externalize(valid);
    REQUIRE(annexes.attach(plugin, 0, 0, w.sym("demo.pending"), pending));
    REQUIRE(annexes.attach(plugin, 1, 0, w.sym("demo.valid"), valid));
    annexes.attach_alias(plugin, 0, 0, w.sym("demo.saved"));
    const auto& entries = annexes.flags2entry();
    const auto& names   = annexes.sym2flags();
    REQUIRE(externals[pending->sym()] == pending);
    REQUIRE(w.annex(w.sym("demo.pending")) == pending);
    REQUIRE(w.annex(w.sym("demo.saved")) == pending);

    hole->set(w.poison(nat));
    w.prune_exports();
    CHECK_FALSE(entries.contains(Annex::flags(plugin, 0)));
    CHECK_FALSE(names.contains(w.sym("demo.pending")));
    CHECK_FALSE(names.contains(w.sym("demo.saved")));
    CHECK_FALSE(pending->is_external());
    CHECK_FALSE(pending->is_annex());
    CHECK_FALSE(externals[pending->sym()]);
    CHECK_FALSE(annexes.flags(pending));
    CHECK(externals.size() == 1);
    CHECK(annexes.size() == 1);
    CHECK(externals[valid->sym()] == valid);
    CHECK(w.annex(Annex::flags(plugin, 1)) == valid);

    auto next = w.mut_hole(nat);
    auto late = w.mut_lam(nat, nat)->set("late")->set(false, next);
    externals.externalize(late);
    REQUIRE(annexes.attach(plugin, 2, 0, w.sym("demo.late"), late));
    auto solution = w.mut_hole(nat);
    next->set(solution);
    REQUIRE(externals[late->sym()] == late);
    REQUIRE(w.annex(w.sym("demo.late")) == late);
    solution->set(w.poison(nat));
    w.prune_exports();
    CHECK_FALSE(externals[late->sym()]);
    CHECK_FALSE(w.annex(w.sym("demo.late")));
    CHECK(externals.size() == 1);
    CHECK(annexes.size() == 1);
}

TEST_CASE_FIXTURE(ExportRecovery, "Recover: prune_exports runs when a normalizer bails mid-emission") {
    REQUIRE(driver.load("demo"));
    auto parser = ast::Parser(ast);
    auto input  = std::istringstream(R"(
        plugin refly;

        extern lam valid (x: Nat) @ff: Nat = x;
        anx let good = 42;
        anx alias_good = good;

        mutual
            extern lam root (x: Nat) @ff: Nat = leaf x;
            lam leaf (x: Nat) @ff: Nat = tt;
        end

        lam unresolved (x: ?) @ff = x;
        anx let stored = unresolved;
        anx saved = stored;
        let unknown = 1 2;
        let solved = unresolved unknown;

        let fail = refly.check_bot 7;
    )");
    file        = parser.import(input, "demo.mim");
    REQUIRE(file);
    file->bind(ast);
    w.error().ack();

    bool bailed = false;
    try {
        auto _ = w.recover();
        file->emit(ast);
    } catch (const Error::Bail& bail) {
        bailed = true;
        CHECK(bail.num_errors() == 3);
        auto what = std::string_view(bail.what());
        CHECK_MESSAGE(what.contains("function body is not assignable"), what);
        CHECK_MESSAGE(what.contains("callee is not of function type"), what);
        CHECK_MESSAGE(what.contains("'7' is not bottom"), what);
    }
    REQUIRE(bailed);

    auto root = local("root");
    CHECK_FALSE(root->is_external());
    CHECK_FALSE(w.externals()[w.sym("root")]);
    CHECK(w.externals()[w.sym("valid")] == local("valid"));
    CHECK(w.externals().size() == 1);

    auto stored       = local("stored");
    auto [annex, sub] = decl("stored")->annex_sub();
    REQUIRE(annex);
    auto flags = Annex::flags(annex->plugin_id(), annex->id.tag, sub);
    CHECK_FALSE(stored->is_annex());
    CHECK_FALSE(w.annexes().flags(stored));
    CHECK_FALSE(w.annexes().flags2entry().contains(flags));
    CHECK_FALSE(w.annexes().sym2flags().contains(w.sym("demo.stored")));
    CHECK_FALSE(w.annexes().sym2flags().contains(w.sym("demo.stored.saved")));
    CHECK_FALSE(w.annex(w.sym("demo.stored")));
    CHECK_FALSE(w.annex(w.sym("demo.stored.saved")));

    CHECK(w.annex(w.sym("demo.good")) == w.lit_nat(42));
    CHECK(w.annex(w.sym("demo.good.alias_good")) == w.lit_nat(42));
}
