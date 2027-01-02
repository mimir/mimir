#include <filesystem>
#include <fstream>
#include <sstream>

#include <doctest/doctest.h>

#include <mim/ast/ast.h>
#include <mim/ast/parser.h>

using namespace mim;

namespace {

using Nodes = fe::Vector<const ast::Node*>;

const ast::LetDecl* find_let(const ast::File* f, std::string_view name) {
    for (auto decl : f->decls())
        if (auto let = decl->isa<ast::LetDecl>(); let && let->ptrn()->dbg().sym().view() == name) return let;
    FAIL("missing let ", name);
    return nullptr;
}

struct AstTest {
    Driver driver;
    ast::AST ast{driver.world()};
    ast::Info info;
    const ast::File* file = nullptr;

    void parse(std::string_view src) {
        auto input = std::istringstream(std::string(src));
        file       = ast::Parser(ast).import(input, "test.mim");
        REQUIRE(file);
    }

    void bind(std::string_view src) {
        parse(src);
        file->bind(ast, info);
        REQUIRE(ast.error().ok());
    }

    void emit() {
        file->emit(ast, info);
        REQUIRE(ast.error().ok());
    }

    const ast::LetDecl* find_let(std::string_view name) const { return ::find_let(file, name); }

    const ast::Expr* val(std::string_view name) const { return find_let(name)->value(); }

    Nodes nodes(const Def* def, std::string_view name) { return info.src_nodes(def, ast.sym(name)); }

    void check_args(const ast::Expr* expr, Defs expected, bool holes) const {
        auto args = info.implicit_args(expr);
        REQUIRE(args.size() == expected.size());
        for (size_t i = 0; i != expected.size(); ++i) {
            CHECK(bool(args[i]->isa<Hole>()) == holes);
            CHECK(args[i]->zonk() == expected[i]);
        }
    }
};

} // namespace

TEST_CASE_FIXTURE(AstTest, "AST: path segments survive binding errors") {
    parse(R"(
        mod m
            pub let x = 1;
            priv let y = 2;
        end
        let a = (m.x, m.missing, m., m.y, unknown, unknown, unknown.x);
    )");
    REQUIRE(file->loc().src);
    CHECK(ast.file_of(file->loc().src) == file);
    const fe::Src unparsed("unparsed.mim", "");
    CHECK_FALSE(ast.file_of(&unparsed));
    CHECK(ast.files().size() == 1);
    CHECK_FALSE(ast.error().ok());
    ast.error().clear();

    file->bind(ast, info);
    CHECK_FALSE(ast.error().ok());
    ast.error().clear();
    auto tuple = val("a")->as<ast::TupleExpr>();
    auto path  = [&](size_t i) { return tuple->elem(i)->as<ast::PathExpr>()->path(); };
    auto mod   = file->decls()[0]->as<ast::ModDecl>();
    CHECK(info.path_decl(path(0), 0) == mod);
    CHECK(info.path_decl(path(0), 1) == mod->decls()[0]->as<ast::LetDecl>()->ptrn());
    CHECK(info.path_decl(path(0), 1) == path(0)->decl());
    CHECK_FALSE(info.path_decl(path(0), 2));
    for (size_t i = 1; i <= 3; ++i) {
        CHECK(info.path_decl(path(i), 0) == mod);
        CHECK_FALSE(path(i)->decl());
        CHECK_FALSE(info.path_decl(path(i), 1));
    }
    for (size_t i = 4; i <= 6; ++i) {
        CHECK_FALSE(path(i)->decl());
        CHECK_FALSE(info.path_decl(path(i), 0));
    }
    CHECK_FALSE(info.path_decl(path(6), 1));
}

TEST_CASE_FIXTURE(AstTest, "AST: extract kinds and earlier results survive emission errors") {
    using ast::ExtractKind;
    bind(R"(
        let P = [x: Nat, y: Nat];
        let p: P = (2, 3);
        let x = 1_2;
        let field = p#x;
        let index = p#(x);
        let V = | A | B;
        let A = 1;
        let ctor = V#A;
        let i = 0;
        let by_index = V#i;
        nom Maybe {T: *} = | Nothing | Just: T;
        let none = Maybe#Nothing;
        let bad = p#missing;
        let later = p#y;
    )");
    auto ex    = [&](std::string_view name) { return val(name)->as<ast::InfixExpr>(); };
    auto bound = [&](std::string_view name) { return info.path_decl(ex(name)->rhs()->as<ast::PathExpr>()->path(), 0); };
    CHECK(info.extract_kind(ex("field")) == ExtractKind::Unknown);
    REQUIRE_THROWS_AS(file->emit(ast, info), Error::Bail);
    ast.error().clear();
    REQUIRE(info.def(ex("field")));
    CHECK(info.def(ex("field")) == find_let("field")->def());
    CHECK_FALSE(info.def(ex("bad")));
    CHECK_FALSE(info.def(ex("later")));

    CHECK(bound("field") == find_let("x")->ptrn());
    CHECK(bound("ctor") == find_let("A")->ptrn());
    CHECK(info.extract_kind(ex("field")) == ExtractKind::Field);
    CHECK(info.extract_kind(ex("index")) == ExtractKind::Index);
    CHECK(info.extract_kind(ex("ctor")) == ExtractKind::Constructor);
    CHECK(info.extract_kind(ex("by_index")) == ExtractKind::Index);
    CHECK(info.extract_kind(ex("none")) == ExtractKind::Constructor);
    CHECK(info.extract_kind(ex("bad")) == ExtractKind::Unknown);
    CHECK(info.extract_kind(ex("later")) == ExtractKind::Unknown);
}

TEST_CASE_FIXTURE(AstTest, "AST: index extract kind survives failure to emit the index") {
    bind("mod m end let p = (2, 3); let bad = p#m;");
    auto ex = val("bad")->as<ast::InfixExpr>();
    REQUIRE_THROWS_AS(file->emit(ast, info), Error::Bail);
    ast.error().clear();
    CHECK_FALSE(info.def(ex->rhs()));
    CHECK_FALSE(info.def(ex));
    CHECK(info.extract_kind(ex) == ast::ExtractKind::Index);
}

TEST_CASE_FIXTURE(AstTest, "AST: nominal names and source nodes after emission") {
    bind(R"(
        nom Pt (T: *) = [x: T, y: T];
        nom Box (T: *) = [x: T, z: T];
        nom Opt (T: *) = | None | Some: T;
        nom Wrap (T: *) (U: *) = [inner: [a: T, b: T], tag: U];
        let Raw = [a: Nat, b: Nat];
        let P   = Pt Nat;
        let B   = Box Bool;
        let bx  = ((tt, ff) inj B)#x;
        let Q   = Pt Bool;
        let qx  = ((tt, ff) inj Q)#x;
        let O   = Opt Nat;
        let os  = O#Some 3;
        let W1  = Wrap I32 Bool;
        let W2  = Wrap I32 Nat;
        let v1  = ((0I32, 1I32), tt) inj W1;
        let u1  = v1#inner#a <- 9I32;
        let w2  = (((0I32, 1I32), 3) inj W2)#inner#a;
    )");
    emit();

    auto point = info.def(val("P"))->as<Nom>();
    auto decl  = info.nom_def(point);
    REQUIRE(decl);
    auto syntax   = file->decls()[0]->as<ast::LamDecl>()->rec_sugar();
    auto pt_ptrn  = syntax->body()->as<ast::SigmaExpr>()->ptrn();
    auto box_ptrn = file->decls()[1]->as<ast::LamDecl>()->rec_sugar()->body()->as<ast::SigmaExpr>()->ptrn();
    CHECK(info.nom_decl(point) == syntax);
    CHECK(info.def(syntax->body()) == decl->op());
    CHECK(nodes(decl->op(), "x") == Nodes{pt_ptrn});
    REQUIRE(info.field_and_ctor_indices(point->op()));
    CHECK(info.field_and_ctor_indices(point->op())->contains(ast.sym("a")));
    CHECK_FALSE(info.field_and_ctor_indices(point->op())->contains(ast.sym("x")));

    auto other = info.def(val("Q"))->as<Nom>();
    auto box   = info.def(val("B"))->as<Nom>();
    CHECK(nodes(other->op(), "x") == Nodes{pt_ptrn, box_ptrn});
    CHECK(nodes(info.nom_def(other)->op(), "x") == Nodes{pt_ptrn});
    CHECK(nodes(info.nom_def(box)->op(), "x") == Nodes{box_ptrn});

    auto option = info.def(val("O"))->as<Nom>();
    REQUIRE(info.nom_decl(option));
    CHECK(nodes(option->op(), "Some") == Nodes{info.nom_decl(option)->body()});
    CHECK(info.ctor_names(option->op()->as<Variant>(), 1) == fe::Vector<std::string>{"Some"});

    auto w1 = info.def(val("W1"))->as<Nom>();
    auto w2 = info.def(val("W2"))->as<Nom>();
    REQUIRE(w1 != w2);
    REQUIRE(w1->op()->op(0) == w2->op()->op(0));
    auto inner_nodes = nodes(info.nom_def(w1)->op()->op(0), "a");
    REQUIRE(inner_nodes.size() == 1);
    CHECK(nodes(w1->op()->op(0), "a") == inner_nodes);

    auto upd_outer = val("u1")->as<ast::InfixExpr>()->lhs()->as<ast::InfixExpr>();
    auto upd_inner = upd_outer->lhs()->as<ast::InfixExpr>();
    CHECK(info.extract_kind(upd_inner) == ast::ExtractKind::Field);
    CHECK(info.extract_kind(upd_outer) == ast::ExtractKind::Field);
    REQUIRE(info.def(upd_inner));
    CHECK(info.def(upd_inner)->type() == w1->op()->op(0));
    REQUIRE(info.def(upd_outer));
    CHECK(info.def(upd_outer)->type() == driver.world().type_i32());
}

TEST_CASE_FIXTURE(AstTest, "AST: shared types resolve fields and constructors by name") {
    bind(R"(
        let P   = [x: Nat, y: Nat];
        let Q   = [a: Nat, y: Nat];
        lam f (x: Nat, y: Nat): Nat = x;
        let W   = | Red | Blue;
        let V   = | Left | Right;
        let U   = | Red | Right;
        let Z   = | Blue | Yellow;
    )");
    emit();

    auto p_ptrn = val("P")->as<ast::SigmaExpr>()->ptrn();
    auto q_ptrn = val("Q")->as<ast::SigmaExpr>()->ptrn();
    auto f_ptrn = file->decls()[2]->as<ast::LamDecl>()->dom(0)->ptrn();
    auto pair   = info.def(val("P"));
    REQUIRE(pair == info.def(val("Q")));
    CHECK(nodes(pair, "x") == Nodes{p_ptrn, f_ptrn});
    CHECK(nodes(pair, "a") == Nodes{q_ptrn});
    CHECK(nodes(pair, "y") == Nodes{p_ptrn, q_ptrn, f_ptrn});
    CHECK(nodes(pair, "missing").empty());

    auto variant = info.def(val("V"))->as<Variant>();
    REQUIRE(variant == info.def(val("W")));
    CHECK(nodes(variant, "Left") == Nodes{val("V")});
    CHECK(nodes(variant, "Yellow") == Nodes{val("Z")});
    CHECK(nodes(variant, "Red") == Nodes{val("W"), val("U")});
    CHECK(nodes(variant, "Blue").empty());
    REQUIRE(info.field_and_ctor_indices(variant));
    CHECK(info.field_and_ctor_indices(variant)->contains(ast.sym("Blue")));
    CHECK_FALSE(info.field_and_ctor_indices(variant)->at(ast.sym("Blue")).has_value());
    CHECK(info.ctor_names(variant, 0) == fe::Vector<std::string>{"Left", "Red"});
}

TEST_CASE_FIXTURE(AstTest, "AST: implicit arguments are recorded across call and infix sites") {
    SUBCASE("fast inference") { driver.flags().no_fast_infer = false; }
    SUBCASE("hole inference") { driver.flags().no_fast_infer = true; }
    auto& w = driver.world();
    bind(R"(
        lam pick {T: *} {U: *} (x: T, y: U) {V: *} (z: V): T = x;
        let r1: Nat = pick (1, tt) 2;
        lam wrap {T: *} = λ {U: *} (x: T) (y: U): T = x;
        let r2: Nat = wrap 1 tt;
        lam ty {T: *} (x: T): * = Nat;
        lam keep (x: Nat) (y: Nat): ty 1 = y;
        lam `+ {T: *} (x y: T): T = x;
        let s = 1 + 2;
        nom Maybe {T: *} = | Nothing | Just: T;
        let n: Maybe @ Nat = Maybe#Nothing;
        nom Box {T: *} = T;
        let b: Box @ Nat = 3 inj Box;
        rule id_ty {T: *} (x: T): x => T;
        lam c (a: Nat) (b: Nat): id_ty ▷ 1 = b;
    )");

    auto r1     = find_let("r1");
    auto outer1 = r1->value()->as<ast::AppExpr>();
    auto inner1 = outer1->callee()->as<ast::AppExpr>();
    CHECK_FALSE(info.def(inner1));
    emit();

    REQUIRE(info.def(inner1));
    CHECK(info.def(inner1)->zonk()->isa_type<Pi>());
    CHECK(info.def(outer1) == r1->def());
    CHECK(r1->ptrn()->as<ast::IdPtrn>()->emitted_type() == w.type_nat());

    auto holes = driver.flags().no_fast_infer;
    check_args(inner1, {w.type_nat(), w.type_bool()}, holes);
    check_args(outer1, {w.type_nat()}, holes);

    auto outer2 = val("r2")->as<ast::AppExpr>();
    auto inner2 = outer2->callee()->as<ast::AppExpr>();
    check_args(outer2, {}, true);
    check_args(inner2, {w.type_nat(), w.type_bool()}, true);

    check_args(file->decls()[5]->as<ast::LamDecl>()->codom(), {w.type_nat()}, holes);
    check_args(val("s"), {w.type_nat()}, holes);
    check_args(val("n"), {w.type_nat()}, true);
    check_args(val("b"), {w.type_nat()}, true);
    check_args(file->decls()[13]->as<ast::LamDecl>()->codom(), {w.type_nat()}, true);
}

TEST_CASE_FIXTURE(AstTest, "AST: recursive PiExpr keeps declaration def identity") {
    bind("rec G = [x: Nat] -> Nat;");
    emit();
    auto g = file->decls()[0]->as<ast::RecDecl>();
    CHECK(info.def(g->body()) == g->def());
}

TEST_CASE_FIXTURE(AstTest, "AST: multi-file diamond import preserves Info and Loc order") {
    // shortcut: fixed directory name, so concurrent runs would clobber each other.
    struct TempDir {
        fs::path path = fs::temp_directory_path() / "mimir_ast_info_test";
        TempDir() {
            fs::remove_all(path);
            fs::create_directories(path);
        }
        ~TempDir() {
            std::error_code ec;
            fs::remove_all(path, ec);
        }
        void write(std::string_view name, std::string_view content) const { std::ofstream(path / name) << content; }
    } tmp;

    tmp.write("shared.mim", "pub let P = [x: Nat, y: Nat];\n");
    tmp.write("left.mim", "import \"shared.mim\"; pub let p: shared.P = (1, 2);\n");
    tmp.write("right.mim", "import \"shared.mim\"; pub let q: shared.P = (3, 4);\n");
    tmp.write("main.mim", "import \"left.mim\"; import \"right.mim\";\n"
                          "let Q = [x: Nat, y: Nat]; let a: Q = left.p; let b: Q = right.q;\n");

    auto input = std::ifstream(tmp.path / "main.mim");
    auto main  = ast::Parser(ast).import(input, tmp.path / "main.mim");
    REQUIRE(main);
    REQUIRE(ast.error().ok());

    main->bind(ast, info);
    REQUIRE(ast.error().ok());
    main->emit(ast, info);
    REQUIRE(ast.error().ok());

    REQUIRE(ast.files().size() == 4);
    auto left_file  = main->decls()[0]->as<ast::UseDecl>()->file();
    auto right_file = main->decls()[1]->as<ast::UseDecl>()->file();
    REQUIRE(left_file);
    REQUIRE(right_file);
    auto shared_file = left_file->decls()[0]->as<ast::UseDecl>()->file();
    REQUIRE(shared_file);
    CHECK(shared_file == right_file->decls()[0]->as<ast::UseDecl>()->file());
    CHECK(ast.file_of(shared_file->loc().src) == shared_file);

    auto main_q   = ::find_let(main, "Q");
    auto shared_p = ::find_let(shared_file, "P");
    auto pair     = info.def(main_q->value());
    REQUIRE(pair == info.def(shared_p->value()));
    CHECK(nodes(pair, "x")
          == Nodes{main_q->value()->as<ast::SigmaExpr>()->ptrn(), shared_p->value()->as<ast::SigmaExpr>()->ptrn()});
}
