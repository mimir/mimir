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

struct DeclRecovery {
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

TEST_CASE_FIXTURE(DeclRecovery, "Recover: decl omits a missing annex alias while keeping its local type") {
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

TEST_CASE_FIXTURE(DeclRecovery, "Recover: decl diagnoses a second external name after a bad first annotation") {
    emit(R"(
        lam original (x: Nat): Nat = x;
        extern let first: Bool = original;
        extern let second = original;
    )",
         {"value bound to `first` is not assignable", "`first` is external already and cannot take a second name"});

    CHECK(local("first") == w.poison(w.type_bool()));
    CHECK(local("second") == local("original"));
}

TEST_CASE_FIXTURE(DeclRecovery, "Recover: decl diagnoses a second external name when its annotation fails") {
    emit(R"(
        extern lam first (x: Nat): Nat = x;
        extern let second: Bool = first;
    )",
         {"value bound to `second` is not assignable", "`first` is external already and cannot take a second name"});

    CHECK(local("second") == w.poison(w.type_bool()));
    CHECK(w.externals()[w.sym("first")] == local("first"));
}

TEST_CASE_FIXTURE(DeclRecovery, "Recover: decl retains unrelated externals, annexes and aliases") {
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

TEST_CASE_FIXTURE(DeclRecovery, "Recover: decl rejects a non-type parameter with one diagnostic") {
    emit(R"(
        extern lam f (x: 5) @ff: Nat = 1;
    )",
         {"`5` is not a type"});

    CHECK_FALSE(w.externals()[w.sym("f")]);
    CHECK(w.externals().muts().empty());
}

TEST_CASE("Recover: decl annex attach returns nullptr when skipped") {
    Driver driver;
    REQUIRE(driver.load("demo"));
    auto& w       = driver.world();
    auto _        = w.recover();
    auto nat      = w.type_nat();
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
    CHECK_THROWS_AS(w.error().ack(), Error::Bail);
}
