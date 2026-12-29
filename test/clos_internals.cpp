#include <algorithm>

#include <doctest/doctest.h>

#include <mim/capture.h>
#include <mim/driver.h>

#include <mim/ast/ast.h>

#include <mim/plug/clos/fv.h>
#include <mim/plug/clos/phase/hoist_up.h>
#include <mim/plug/core/autogen.h>
#include <mim/plug/core/core.h>
#include <mim/plug/mem/mem.h>

using namespace std::literals;
using namespace mim;
using namespace mim::plug;

// a simple to test the very basics
TEST_CASE("clos.fvanalysis-simple") {
    Driver driver;
    auto& w = driver.world();
    ast::load_plugin(w, "core");

    // lam foo (a,b,c,d : I32) : I32 = bar a
    // where lam bar (x:I32) = core::wrap::add core::Mode::none x c
    auto foo          = w.mut_lam(w.arr(4, w.type_i32()), w.type_i32());
    auto [a, b, c, d] = foo->vars<4>();
    auto bar          = w.mut_lam(w.type_i32(), w.type_i32());
    auto x            = bar->var();
    bar->set(false, w.call(core::wrap::add, core::Mode::none, Defs{x, c}));
    foo->set(false, w.app(bar, a));

    clos::FVAnalysis ana{};

    auto fv = ana.free_vars(foo->body());
    CHECK(fv.size() == 2);
    CHECK(fv.contains(a));
    CHECK(fv.contains(c));

    fv = ana.free_vars(foo);
    CHECK(fv.size() == 0);

    fv = ana.free_vars(bar);
    CHECK(fv.size() == 1);
    CHECK(fv.contains(c));

    fv = ana.free_vars(bar->body());
    CHECK(fv.size() == 2);
    CHECK(fv.contains(x));
    CHECK(fv.contains(c));
}

// simple test to check if the extractions of a var will be unpeeled into including the var if the union of free vars
// included all extractions of it
TEST_CASE("clos.internals_simple_peel_off") {
    Driver driver;
    auto& w = driver.world();
    ast::load_plugin(w, "core");

    auto foo    = w.mut_lam(w.arr(2, w.type_i32()), w.type_i32());
    auto [a, b] = foo->vars<2>();
    auto bar    = w.mut_lam(w.type_i32(), w.type_i32());
    auto x      = bar->var();
    bar->set(false, w.call(core::wrap::add, core::Mode::none, Defs{x, b}));
    foo->set(false, w.app(bar, a));

    clos::FVAnalysis ana{};

    auto fv = ana.free_vars(foo->body());
    CHECK(fv.size() == 1);
    CHECK(fv.contains(foo->var()));

    fv = ana.free_vars(foo);
    CHECK(fv.size() == 0);

    fv = ana.free_vars(bar);
    CHECK(fv.size() == 1);
    CHECK(fv.contains(b));

    fv = ana.free_vars(bar->body());
    CHECK(fv.size() == 2);
    CHECK(fv.contains(x));
    CHECK(fv.contains(b));
}

// test if dangling extractions get removed correctly
TEST_CASE("clos.internals_trans_peel_off") {
    Driver driver;
    auto& w = driver.world();
    ast::load_plugin(w, "core");

    auto foo = w.mut_lam({w.type_bool(), w.arr(2, w.sigma({w.type_i32(), w.type_i32(), w.type_nat()}))}, w.type_i32());
    auto [a, b]    = foo->var(2, 1)->projs<2>();
    auto [u, v, q] = a->projs<3>();
    auto [x, y, z] = b->projs<3>();

    auto sum2 = w.mut_lam({w.type_i32(), w.type_i32()}, w.type_i32());
    {
        auto [x, y] = sum2->vars<2>();
        sum2->set(false, w.call(core::wrap::add, core::Mode::none, Defs{x, y}));
    }

    auto sum3 = w.mut_lam(w.arr(3, w.type_i32()), w.type_i32());
    {
        auto [x, y, z] = sum3->vars<3>();
        sum3->set(false, w.app(sum2, {w.app(sum2, {x, y}), z}));
    }

    auto f1 = w.app(sum3, {x, y, w.app(sum2, {u, w.call<core::bitcast>(w.type_i32(), z)})}); // FV is {b,u}
    auto f2 = w.app(sum3, {u, v, w.call<core::bitcast>(w.type_i32(), q)});                   // FV is {a}
    auto f3 = w.app(sum2, {f1, f2}); // FV is {foo->var(2,1)} I dont want `u` to be included!

    foo->set(false, f3);

    clos::FVAnalysis ana{};

    auto fv = ana.free_vars(f1);
    CHECK(fv.size() == 2);
    CHECK(fv.contains(b));
    CHECK(fv.contains(u));

    fv = ana.free_vars(f2);
    CHECK(fv.size() == 1);
    CHECK(fv.contains(a));

    fv = ana.free_vars(f3);
    CHECK(fv.size() == 1);
    CHECK(fv.contains(foo->var(2, 1)));
}

// tests that it doesn't unpeel if it is not extracting directly from a Var with an arity higher or equal to the
// scalarize_threshold
TEST_CASE("clos.internals_threshold1") {
    Driver driver;
    auto& w = driver.world();
    ast::load_plugin(w, "core");

    auto foo = w.mut_lam(w.arr(w.flags().scalarize_threshold, w.sigma({w.type_bool(), w.type_nat()})), w.type_bool());
    auto v1  = foo->var(w.flags().scalarize_threshold, 0)->proj(2, 0);
    auto v2  = foo->var(w.flags().scalarize_threshold, 1)->proj(2, 0);
    auto b   = w.call(core::bit2::xor_, core::Mode::none, Defs{v1, v2});
    for (size_t i = 2; i < w.flags().scalarize_threshold; i++) {
        v1 = b;
        v2 = foo->var(w.flags().scalarize_threshold, i)->proj(2, 0);
        b  = w.call(core::bit2::xor_, core::Mode::none, Defs{v1, v2});
    }
    foo->set(false, b);

    clos::FVAnalysis ana;
    auto fvs = ana.free_vars(foo->body());
    CHECK(fvs.size() == w.flags().scalarize_threshold);
    for (size_t i = 0; i < w.flags().scalarize_threshold; i++)
        CHECK(fvs.contains(foo->var(w.flags().scalarize_threshold, i)->proj(2, 0)));
}

// tests if it unpeels if extracting from a var which has an arity higher or equal to the scalarize_threshold
TEST_CASE("clos.internals_threshold2") {
    Driver driver;
    auto& w = driver.world();
    ast::load_plugin(w, "core");
    auto foo      = w.mut_lam(w.arr(w.flags().scalarize_threshold, w.arr(2, w.type_bool())), w.type_bool());
    auto [v1, v2] = foo->var(w.flags().scalarize_threshold, 7)->projs<2>();
    foo->set(false, w.call(core::bit2::xor_, core::Mode::none, Defs{v1, v2}));

    clos::FVAnalysis ana;
    auto fvs = ana.free_vars(foo->body());

    CHECK(fvs.size() == 1);
    CHECK(fvs.contains(foo->var()));
}

// a dynamic index is used, too
// lam foo (xs: «4; I32», i: Idx 4, ps: «4; [I32, Nat]», _: Nat) = ...
TEST_CASE("clos.internals_dynamic_index") {
    Driver driver;
    auto& w = driver.world();
    ast::load_plugin(w, "core");

    auto i32 = w.type_i32();
    auto foo = w.mut_con({w.arr(4, i32), w.type_idx(4), w.arr(4, w.sigma({i32, w.type_nat()})), w.type_nat()});
    auto [xs, i, ps, _] = foo->vars<4>();
    auto x              = w.extract(xs, i);
    auto pi             = w.extract(ps, i);
    auto [p, q]         = pi->projs<2>();

    clos::FVAnalysis ana;
    CHECK(ana.free_vars(x) == DefSet{xs, i});
    CHECK(ana.free_vars(w.tuple({x, xs->proj(4, 0)})) == DefSet{xs, i});
    CHECK(ana.free_vars(p) == DefSet{p});
    CHECK(ana.free_vars(w.tuple({q, p})) == DefSet{pi});
    CHECK(ana.free_vars(w.tuple({p, w.call<core::bitcast>(i32, ps)}))
          == DefSet{p, ps}); // not covered by ps, as i is missing
}

// two tuples at dynamic indices do not complete the array of two that they come from
// lam foo (ps: «2; [I32, Nat]», i j: Idx 2) = ...
TEST_CASE("clos.internals_dynamic_indices") {
    Driver driver;
    auto& w = driver.world();
    ast::load_plugin(w, "core");

    auto pair       = w.sigma({w.type_i32(), w.type_nat()});
    auto foo        = w.mut_con({w.arr(2, pair), w.type_idx(2), w.type_idx(2)});
    auto [ps, i, j] = foo->vars<3>();
    auto pi = w.extract(ps, i), pj = w.extract(ps, j);

    auto root = w.tuple({pi->proj(2, 0), pi->proj(2, 1), pj->proj(2, 0), pj->proj(2, 1)});
    clos::FVAnalysis ana;
    CHECK(ana.free_vars(root) == DefSet{pi, pj});
    CHECK(ana.sorted_free_vars(root).size() == 2);
}

// what an enclosing lam uses itself does not complete its var
// lam foo (a, b: I32) : I32 = a + bar b
// where lam bar (x: I32) : I32 = foo (x, b)
TEST_CASE("clos.internals_own_use") {
    Driver driver;
    auto& w = driver.world();
    ast::load_plugin(w, "core");

    auto foo    = w.mut_lam(w.arr(2, w.type_i32()), w.type_i32());
    auto [a, b] = foo->vars<2>();
    auto bar    = w.mut_lam(w.type_i32(), w.type_i32());
    bar->set(false, w.app(foo, {bar->var(), b}));
    foo->set(false, w.call(core::wrap::add, core::Mode::none, Defs{a, w.app(bar, b)}));

    CHECK(clos::FVAnalysis{}.free_vars(bar) == DefSet{b});
}

TEST_CASE("clos.internals_extract_from_lam") {
    Driver driver;
    auto& w = driver.world();
    ast::load_plugin(w, "core");

    auto foo   = w.mut_lam(w.type_i32(), w.type_i32());
    auto v     = foo->var();
    auto inner = w.mut_lam(w.type_i32(), w.arr(2, w.type_i32()));
    inner->set(false, w.tuple({v, v}));
    auto bar = w.app(inner, w.lit_i32(1));
    foo->set(false, bar->proj(bar->num_projs(), 1));

    clos::FVAnalysis ana;
    auto fvs = ana.free_vars(foo);
    CHECK(fvs.size() == 0);

    fvs = ana.free_vars(foo->body());
    CHECK(fvs.size() == 1);
    CHECK(fvs.contains(foo->var()));
}

// regression test: a free var that is only reachable around a cycle of mutables
// lam outer (a, b : I32) : I32 = up a
// where lam up (x : I32) : I32 = h (in x)
//       lam in (y : I32) : I32 = up y   <- cycle up -> in -> up
//       lam h  (z : I32) : I32 = z + b  <- b only reachable via a nested mutable of up
TEST_CASE("clos.internals_cyclic") {
    Driver driver;
    auto& w = driver.world();
    ast::load_plugin(w, "core");

    auto outer  = w.mut_lam(w.arr(2, w.type_i32()), w.type_i32());
    auto [a, b] = outer->vars<2>();
    auto in     = w.mut_lam(w.type_i32(), w.type_i32()); // created first so it is visited before h
    auto h      = w.mut_lam(w.type_i32(), w.type_i32());
    auto up     = w.mut_lam(w.type_i32(), w.type_i32());
    h->set(false, w.call(core::wrap::add, core::Mode::none, Defs{h->var(), b}));
    up->set(false, w.app(h, w.app(in, up->var())));
    in->set(false, w.app(up, in->var()));
    outer->set(false, w.app(up, a));

    clos::FVAnalysis ana;
    auto fvs = ana.free_vars(in);
    CHECK(fvs.size() == 1);
    CHECK(fvs.contains(b));
    CHECK(!fvs.contains(up->var()));

    fvs = ana.free_vars(up);
    CHECK(fvs.size() == 1);
    CHECK(fvs.contains(b));

    fvs = ana.free_vars(outer);
    CHECK(fvs.size() == 0);
}

// regression test: a common ancestor that reaches *both* members of a cycle directly.
// The existing cyclic test enters the cycle through a single member, which always worked:
// the entry point of a traversal is exact. Here `outer` asks for `e` and for `o`, and the
// one that was not the entry point must not be served from a half computed result.
// lam outer (a, b : I32) : I32 = e a + o a
// where lam e (x : I32) : I32 = o x + b
//       lam o (y : I32) : I32 = e y + b   <- cycle e -> o -> e, both reachable from outer
TEST_CASE("clos.internals_mutual_siblings") {
    Driver driver;
    auto& w = driver.world();
    ast::load_plugin(w, "core");

    auto outer  = w.mut_lam(w.arr(2, w.type_i32()), w.type_i32());
    auto [a, b] = outer->vars<2>();
    auto e      = w.mut_lam(w.type_i32(), w.type_i32());
    auto o      = w.mut_lam(w.type_i32(), w.type_i32());
    e->set(false, w.call(core::wrap::add, core::Mode::none, Defs{w.app(o, e->var()), b}));
    o->set(false, w.call(core::wrap::add, core::Mode::none, Defs{w.app(e, o->var()), b}));
    outer->set(false, w.call(core::wrap::add, core::Mode::none, Defs{w.app(e, a), w.app(o, a)}));

    clos::FVAnalysis ana;

    auto fvs = ana.free_vars(outer);
    CHECK(fvs.size() == 0);
    CHECK(!fvs.contains(e->var()));
    CHECK(!fvs.contains(o->var()));

    fvs = ana.free_vars(e);
    CHECK(fvs.size() == 1);
    CHECK(fvs.contains(b));

    fvs = ana.free_vars(o);
    CHECK(fvs.size() == 1);
    CHECK(fvs.contains(b));
}

// a three member cycle where only the last member mentions the free var, so every other member
// can only learn about it by going around the cycle. `outer` asks for all three, so two of them
// are recomputed as traversal roots after having been discarded.
// lam outer (a, b : I32) : I32 = f a + (g a + h a)
// where lam f (x : I32) : I32 = g x
//       lam g (x : I32) : I32 = h x
//       lam h (x : I32) : I32 = f x + b   <- only h mentions b
TEST_CASE("clos.internals_cycle3_shared_ancestor") {
    Driver driver;
    auto& w = driver.world();
    ast::load_plugin(w, "core");

    auto outer  = w.mut_lam(w.arr(2, w.type_i32()), w.type_i32());
    auto [a, b] = outer->vars<2>();
    auto f      = w.mut_lam(w.type_i32(), w.type_i32());
    auto g      = w.mut_lam(w.type_i32(), w.type_i32());
    auto h      = w.mut_lam(w.type_i32(), w.type_i32());
    f->set(false, w.app(g, f->var()));
    g->set(false, w.app(h, g->var()));
    h->set(false, w.call(core::wrap::add, core::Mode::none, Defs{w.app(f, h->var()), b}));
    outer->set(false,
               w.call(core::wrap::add, core::Mode::none,
                      Defs{w.app(f, a), w.call(core::wrap::add, core::Mode::none, Defs{w.app(g, a), w.app(h, a)})}));

    clos::FVAnalysis ana;

    auto fvs = ana.free_vars(outer);
    CHECK(fvs.size() == 0);

    for (auto mut : {f, g, h}) {
        fvs = ana.free_vars(mut);
        CHECK(fvs.size() == 1);
        CHECK(fvs.contains(b)); // reachable only around the cycle for f and g
        CHECK(!fvs.contains(f->var()));
        CHECK(!fvs.contains(g->var()));
        CHECK(!fvs.contains(h->var()));
    }
}

// the atoms clos.hoist_up uses: results of memory operations are captured as a whole
using clos::is_memop_res;

// lam outer (m: M) : [M, I32] = body m1
// where (m1, ptr) = mem.alloc (I32, 0) m
//       lam body (m2: M) : [M, I32] = mem.load m2 ptr
TEST_CASE("clos.internals_atom_memop_res") {
    Driver driver;
    auto& w = driver.world();
    ast::load_plugins(w, {"core"s, "mem"s});

    auto mem_t     = w.call<mem::M>(0);
    auto res_t     = w.sigma({mem_t, w.type_i32()});
    auto outer     = w.mut_lam(mem_t, res_t);
    auto m         = outer->var();
    auto [m1, ptr] = w.call<mem::alloc>(Defs{w.type_i32(), w.lit_nat_0()}, m)->projs<2>();
    auto body      = w.mut_lam(mem_t, res_t);
    body->set(false, w.call<mem::load>(body->var(), ptr));
    outer->set(false, w.app(body, m1));

    // without atoms ptr is captured by what it is computed from, which is the memory
    auto fvs = clos::FVAnalysis{}.free_vars(body);
    CHECK(fvs.size() == 1);
    CHECK(fvs.contains(m));

    fvs = clos::FVAnalysis{is_memop_res}.free_vars(body);
    CHECK(fvs.size() == 1);
    CHECK(fvs.contains(ptr));
}

// an atom computed from the var of the analyzed mutable is bound, so it is replaced by what it is computed from
// lam outer (m: M, x: I32) : [M, I32] = body m1
// where (m1, ptr) = mem.alloc (I32, 0) m
//       lam body (m2: M) : [M, I32] = let (m3, v) = mem.load m2 ptr; (m3, v + x)
TEST_CASE("clos.internals_atom_bound") {
    Driver driver;
    auto& w = driver.world();
    ast::load_plugins(w, {"core"s, "mem"s});

    auto mem_t     = w.call<mem::M>(0);
    auto res_t     = w.sigma({mem_t, w.type_i32()});
    auto outer     = w.mut_lam({mem_t, w.type_i32()}, res_t);
    auto [m, x]    = outer->vars<2>();
    auto [m1, ptr] = w.call<mem::alloc>(Defs{w.type_i32(), w.lit_nat_0()}, m)->projs<2>();
    auto body      = w.mut_lam(mem_t, res_t);
    auto [m3, v]   = w.call<mem::load>(body->var(), ptr)->projs<2>();
    auto res       = w.tuple({m3, w.call(core::wrap::add, core::Mode::none, Defs{v, x})});
    body->set(false, res);
    outer->set(false, w.app(body, m1));

    // parameters of a lam that takes a memory are no memop results
    CHECK(!is_memop_res(m));
    CHECK(!is_memop_res(x));
    CHECK(!is_memop_res(body->var()));
    CHECK(is_memop_res(ptr));
    CHECK(is_memop_res(m3));
    CHECK(is_memop_res(v));

    clos::FVAnalysis ana{is_memop_res};

    // an immutable binds nothing, so the results of the load are free atoms of it
    auto fvs = ana.free_vars(res);
    CHECK(fvs.size() == 3);
    CHECK(fvs.contains(m3));
    CHECK(fvs.contains(v));
    CHECK(fvs.contains(x));

    fvs = ana.free_vars(body);
    CHECK(fvs.size() == 2);
    CHECK(fvs.contains(ptr));
    CHECK(fvs.contains(x));
    CHECK(!fvs.contains(m));
    CHECK(!fvs.contains(body->var()));
    CHECK(!fvs.contains(outer->var())); // the m behind ptr must not complete outer's var
}

// an atom brings the free vars of its type along
// lam outer (m: M, n: Nat) = ...
// where (m1, ptr) = mem.alloc («n; I32», 0) m
//       lam body (m2: M) : [M, Ptr0 «n; I32»] = (m2, ptr)
TEST_CASE("clos.internals_atom_type") {
    Driver driver;
    auto& w = driver.world();
    ast::load_plugins(w, {"core"s, "mem"s});

    auto mem_t     = w.call<mem::M>(0);
    auto outer     = w.mut_lam({mem_t, w.type_nat()}, mem_t);
    auto [m, n]    = outer->vars<2>();
    auto arr_t     = w.arr(n, w.type_i32());
    auto [m1, ptr] = w.call<mem::alloc>(Defs{arr_t, w.lit_nat_0()}, m)->projs<2>();
    auto body      = w.mut_lam(mem_t, w.sigma({mem_t, w.call<mem::Ptr0>(arr_t)}));
    body->set(false, w.tuple({body->var(), ptr}));

    auto fvs = clos::FVAnalysis{is_memop_res}.free_vars(body);
    CHECK(fvs.size() == 2);
    CHECK(fvs.contains(ptr));
    CHECK(fvs.contains(n));
    CHECK(!fvs.contains(m));
}

// an atom bound by an outer mutable is still free in a nested one
// lam outer (m: M, x: I32) : [M, I32] = body m1
// where (m1, ptr) = mem.alloc (I32, 0) m
//       lam body (m2: M) : [M, I32] = let (m3, v) = mem.load m2 ptr; (m3, inner x)
//       lam inner (y: I32) : I32 = y + v
TEST_CASE("clos.internals_atom_nested") {
    Driver driver;
    auto& w = driver.world();
    ast::load_plugins(w, {"core"s, "mem"s});

    auto mem_t     = w.call<mem::M>(0);
    auto res_t     = w.sigma({mem_t, w.type_i32()});
    auto outer     = w.mut_lam({mem_t, w.type_i32()}, res_t);
    auto [m, x]    = outer->vars<2>();
    auto [m1, ptr] = w.call<mem::alloc>(Defs{w.type_i32(), w.lit_nat_0()}, m)->projs<2>();
    auto body      = w.mut_lam(mem_t, res_t);
    auto [m3, v]   = w.call<mem::load>(body->var(), ptr)->projs<2>();
    auto inner     = w.mut_lam(w.type_i32(), w.type_i32());
    inner->set(false, w.call(core::wrap::add, core::Mode::none, Defs{inner->var(), v}));
    body->set(false, w.tuple({m3, w.app(inner, x)}));
    outer->set(false, w.app(body, m1));

    clos::FVAnalysis ana{is_memop_res};

    auto fvs = ana.free_vars(body);
    CHECK(fvs.size() == 2);
    CHECK(fvs.contains(ptr));
    CHECK(fvs.contains(x));
    CHECK(!fvs.contains(v));

    fvs = ana.free_vars(inner);
    CHECK(fvs.size() == 1);
    CHECK(fvs.contains(v));
}

// an atom hides everything it is computed from, nested mutables included, and a closed def is never an atom
// lam outer (a: Nat, b: I32, c: Nat) : I32 = bar b
// where lam g (z: Nat) : Nat = z + c
//       lam k (z: Nat) : Nat = z
//       t = core.bitcast @ I32 (g a)
//       lam bar (y: I32) : I32 = (y + t) + core.bitcast @ I32 (k 1)
TEST_CASE("clos.internals_atom_custom") {
    Driver driver;
    auto& w = driver.world();
    ast::load_plugin(w, "core");

    auto outer     = w.mut_lam({w.type_nat(), w.type_i32(), w.type_nat()}, w.type_i32());
    auto [a, b, c] = outer->vars<3>();
    auto g         = w.mut_lam(w.type_nat(), w.type_nat());
    g->set(false, w.call(core::nat::add, Defs{g->var(), c}));
    auto k = w.mut_lam(w.type_nat(), w.type_nat());
    k->set(false, k->var());
    auto t      = w.call<core::bitcast>(w.type_i32(), w.app(g, a));
    auto closed = w.call<core::bitcast>(w.type_i32(), w.app(k, w.lit_nat(1)));
    auto bar    = w.mut_lam(w.type_i32(), w.type_i32());
    auto sum    = w.call(core::wrap::add, core::Mode::none, Defs{bar->var(), t});
    bar->set(false, w.call(core::wrap::add, core::Mode::none, Defs{sum, closed}));
    outer->set(false, w.app(bar, b));

    auto is_bitcast = [](const Def* def) { return Axm::isa<core::bitcast>(def) != nullptr; };

    auto fvs = clos::FVAnalysis{}.free_vars(bar);
    CHECK(fvs.size() == 2);
    CHECK(fvs.contains(a));
    CHECK(fvs.contains(c));

    fvs = clos::FVAnalysis{is_bitcast}.free_vars(bar);
    CHECK(fvs.size() == 1);
    CHECK(fvs.contains(t));
    CHECK(!fvs.contains(closed));
}

// a predicate can never turn a Var or a Var extraction into an atom, so extractions still complete their Var
// lam outer (m: M, x: I32, k: Cn [M, I32]) = ...
// where lam all (y: I32) : [I32, M, Cn [M, I32]] = (x, m, k)
//       lam ret (y: I32) : Cn [M, I32] = k
TEST_CASE("clos.internals_atom_never_var") {
    Driver driver;
    auto& w = driver.world();
    ast::load_plugins(w, {"core"s, "mem"s});

    auto mem_t     = w.call<mem::M>(0);
    auto k_t       = w.cn({mem_t, w.type_i32()});
    auto outer     = w.mut_lam({mem_t, w.type_i32(), k_t}, w.type_i32());
    auto [m, x, k] = outer->vars<3>();
    auto all       = w.mut_lam(w.type_i32(), w.sigma({w.type_i32(), mem_t, k_t}));
    all->set(false, w.tuple({x, m, k})); // not in var order, or the tuple would normalize to outer's var
    auto ret = w.mut_lam(w.type_i32(), k_t);
    ret->set(false, k);

    // claims every extraction of a tuple with a memory, which includes the parameters of outer
    auto broad = [](const Def* def) {
        auto ex = def->isa<Extract>();
        return ex && mem::has_mem_ty(ex->tuple()->type());
    };

    for (auto pred : {clos::IsAtom{}, clos::IsAtom{broad}, clos::IsAtom{is_memop_res}}) {
        clos::FVAnalysis ana{pred};
        auto fvs = ana.free_vars(all);
        CHECK(fvs.size() == 1);
        CHECK(fvs.contains(outer->var()));

        fvs = ana.free_vars(ret);
        CHECK(fvs.size() == 1);
        CHECK(fvs.contains(k));
    }
}

// expanding a bound atom can uncover further bound atoms
// lam outer (m: M) = ...
// where (m1, pp) = mem.alloc (Ptr0 I32, 0) m
//       lam body (m2: M) : [M, I32] = let (m3, p) = mem.load m2 pp; mem.load m3 p
TEST_CASE("clos.internals_atom_chain") {
    Driver driver;
    auto& w = driver.world();
    ast::load_plugins(w, {"core"s, "mem"s});

    auto mem_t    = w.call<mem::M>(0);
    auto outer    = w.mut_lam(mem_t, mem_t);
    auto [m1, pp] = w.call<mem::alloc>(Defs{w.call<mem::Ptr0>(w.type_i32()), w.lit_nat_0()}, outer->var())->projs<2>();
    auto body     = w.mut_lam(mem_t, mem_t);
    auto [m3, p]  = w.call<mem::load>(body->var(), pp)->projs<2>();
    auto res      = w.call<mem::store>(m3, Defs{p, w.lit_i32(1)});
    body->set(false, res);

    clos::FVAnalysis ana{is_memop_res};

    // the outer load is no extraction, so it is no atom, but its operands are
    auto fvs = ana.free_vars(res);
    CHECK(fvs.size() == 2);
    CHECK(fvs.contains(m3));
    CHECK(fvs.contains(p));

    fvs = ana.free_vars(body);
    CHECK(fvs.size() == 1);
    CHECK(fvs.contains(pp));
}

// bound atoms in a cycle: inner uses an atom bound by body and calls body
// lam outer (m: M) = ...
// where (m1, ptr) = mem.alloc (I32, 0) m
//       lam body (m2: M) : I32 = let (m3, v) = mem.load m2 ptr; inner m3
//       lam inner (m4: M) : I32 = v + body m4
TEST_CASE("clos.internals_atom_cycle") {
    Driver driver;
    auto& w = driver.world();
    ast::load_plugins(w, {"core"s, "mem"s});

    auto mem_t     = w.call<mem::M>(0);
    auto outer     = w.mut_lam(mem_t, mem_t);
    auto [m1, ptr] = w.call<mem::alloc>(Defs{w.type_i32(), w.lit_nat_0()}, outer->var())->projs<2>();
    auto body      = w.mut_lam(mem_t, w.type_i32());
    auto inner     = w.mut_lam(mem_t, w.type_i32());
    auto [m3, v]   = w.call<mem::load>(body->var(), ptr)->projs<2>();
    body->set(false, w.app(inner, m3));
    inner->set(false, w.call(core::wrap::add, core::Mode::none, Defs{v, w.app(body, inner->var())}));

    clos::FVAnalysis ana{is_memop_res};

    auto fvs = ana.free_vars(body);
    CHECK(fvs.size() == 1);
    CHECK(fvs.contains(ptr));

    fvs = ana.free_vars(inner);
    CHECK(fvs.size() == 2);
    CHECK(fvs.contains(v));
    CHECK(fvs.contains(ptr));
}

// the free vars of a nested mutable can be extractions that only occur in the ops of an expanded atom
// lam outer (m: M, q: Ptr0 I32) = ...
// where lam check (m2: M) : I32 = (mem.load m2 q)#1
//       lam wrap (m3: M) : I32 = check m3
TEST_CASE("clos.internals_atom_nested_expansion") {
    Driver driver;
    auto& w = driver.world();
    ast::load_plugins(w, {"core"s, "mem"s});

    auto mem_t  = w.call<mem::M>(0);
    auto outer  = w.mut_lam({mem_t, w.call<mem::Ptr0>(w.type_i32())}, mem_t);
    auto [m, q] = outer->vars<2>();
    auto check  = w.mut_lam(mem_t, w.type_i32());
    check->set(false, w.call<mem::load>(check->var(), q)->proj(2, 1));
    auto wrap = w.mut_lam(mem_t, w.type_i32());
    wrap->set(false, w.app(check, wrap->var()));

    clos::FVAnalysis ana{is_memop_res};

    auto fvs = ana.free_vars(check);
    CHECK(fvs.size() == 1);
    CHECK(fvs.contains(q));

    fvs = ana.free_vars(wrap);
    CHECK(fvs.size() == 1);
    CHECK(fvs.contains(q));
}

TEST_CASE("clos.internals_shared_by_nested") {
    Driver driver;
    auto& w = driver.world();
    ast::load_plugin(w, "core");

    auto i32    = w.type_i32();
    auto add    = [&](const Def* a, const Def* b) { return w.call(core::wrap::add, core::Mode::none, Defs{a, b}); };
    auto foo    = w.mut_lam(w.arr(2, i32), i32);
    auto [a, b] = foo->vars<2>();
    auto shared = add(a, b);

    const Def* body = shared;
    for (size_t i = 0; i != 8; ++i) {
        auto lam = w.mut_lam(i32, i32);
        lam->set(false, add(lam->var(), body));
        body = w.app(lam, shared);
    }

    size_t num_expands = 0;
    auto res           = captures(
        body, [](const Def* def) { return def->isa<Var>(); },
        [&](const Def* def, auto& todo) {
            num_expands += def == shared;
            todo.push(def->deps());
        });

    CHECK(num_expands == 1);
    REQUIRE(res.size() == 1);
    CHECK(res.front() == foo->var());
}

// each free var comes after those its type mentions, although the body uses them the other way around
// lam outer (n: Nat, i: Idx n, ptr: Ptr0 «core.bitcast @ Nat i; I32», _: Nat) = ...
// where lam body (_: Nat) = (ptr, i, n)
TEST_CASE("clos.internals_sorted_type_order") {
    Driver driver;
    auto& w = driver.world();
    ast::load_plugins(w, {"core"s, "mem"s});

    auto dom = w.mut_sigma(4);
    dom->set(0, w.type_nat());
    dom->set(1, w.type_idx(dom->var(4, 0)));
    dom->set(2, w.call<mem::Ptr0>(w.arr(w.call<core::bitcast>(w.type_nat(), dom->var(4, 1)), w.type_i32())));
    dom->set(3, w.type_nat()); // never captured, which keeps the other projections from being merged into outer's var

    auto outer          = w.mut_con(dom);
    auto [n, i, ptr, _] = outer->vars<4>();
    auto res            = w.tuple({ptr, i, n});
    auto body           = w.mut_lam(w.type_nat(), res->type());
    body->set(false, res);

    clos::FVAnalysis ana;
    CHECK(std::ranges::equal(ana.sorted_free_vars(body), DefVec{n, i, ptr}));
}

// clos.lowering pairs the free vars of two instances of a type by position, so only their place in the type may matter
// lam outer (a b _: Nat) = ...
// where T x y = Cn [Idx x, Idx y, Idx x]
TEST_CASE("clos.internals_sorted_pairing") {
    Driver driver;
    auto& w = driver.world();

    auto outer     = w.mut_con(w.arr(3, w.type_nat()));
    auto [a, b, _] = outer->vars<3>();
    auto inst      = [&](const Def* x, const Def* y) { return w.cn({w.type_idx(x), w.type_idx(y), w.type_idx(x)}); };
    REQUIRE(a->gid() < b->gid());

    clos::FVAnalysis ana;
    CHECK(std::ranges::equal(ana.sorted_free_vars(inst(a, b)), DefVec{a, b}));
    CHECK(std::ranges::equal(ana.sorted_free_vars(inst(b, a)), DefVec{b, a}));
    CHECK(std::ranges::equal(ana.sorted_free_vars(inst(a, a)), DefVec{a}));
}

// an atom comes after the free vars of its type, and what it is computed from stays hidden
// lam outer (m: M, n: Nat, x: I32) = ...
// where (m1, ptr) = mem.alloc («n; I32», 0) m
//       lam body (m2: M) = (m2, ptr, x)
TEST_CASE("clos.internals_sorted_atom") {
    Driver driver;
    auto& w = driver.world();
    ast::load_plugins(w, {"core"s, "mem"s});

    auto mem_t     = w.call<mem::M>(0);
    auto outer     = w.mut_con({mem_t, w.type_nat(), w.type_i32()});
    auto [m, n, x] = outer->vars<3>();
    auto [m1, ptr] = w.call<mem::alloc>(Defs{w.arr(n, w.type_i32()), w.lit_nat_0()}, m)->projs<2>();
    auto body      = w.mut_lam(mem_t, w.sigma({mem_t, ptr->type(), w.type_i32()}));
    body->set(false, w.tuple({body->var(), ptr, x}));

    clos::FVAnalysis ana{is_memop_res};
    CHECK(std::ranges::equal(ana.sorted_free_vars(body), DefVec{n, ptr, x}));
}

// the walk enters nested mutables, stops at cycles, and yields a var once if its projections are captured separately
// lam outer (b: I32, p: [I32, I32], _: I32) = ...
// where lam up (x : I32) : I32 = h (in x)
//       lam h  (z : I32) : I32 = z + p#1
//       lam in (y : I32) : I32 = up ((y + b) + p#0)   <- cycle up -> in -> up
TEST_CASE("clos.internals_sorted_cyclic") {
    Driver driver;
    auto& w = driver.world();
    ast::load_plugin(w, "core");

    auto i32       = w.type_i32();
    auto outer     = w.mut_con({i32, w.sigma({i32, i32}), i32});
    auto [b, p, _] = outer->vars<3>();
    auto up        = w.mut_lam(i32, i32);
    auto h         = w.mut_lam(i32, i32);
    auto in        = w.mut_lam(i32, i32);
    auto add       = [&](const Def* x, const Def* y) { return w.call(core::wrap::add, core::Mode::none, Defs{x, y}); };
    h->set(false, add(h->var(), p->proj(2, 1)));
    in->set(false, w.app(up, add(add(in->var(), b), p->proj(2, 0))));
    up->set(false, w.app(h, w.app(in, up->var())));

    clos::FVAnalysis ana;
    CHECK(std::ranges::equal(ana.sorted_free_vars(up), DefVec{p, b}));
}

// what `Implicits` read off the types is what the Holes would infer
TEST_CASE("World: implicits of annexes") {
    Driver driver;
    auto& w = driver.world();
    ast::load_plugins(w, {"core"s, "mem"s});

    auto i32 = w.type_i32();
    auto i8  = w.type_i8();
    auto ptr = [&](const Def* type) { return w.call<mem::Ptr>(Defs{type, w.lit_nat_0()}); };
    auto tup = w.sigma({i32, i8});
    auto lam = w.mut_con(
        {w.call<mem::M>(0), i32, i32, ptr(i32), ptr(w.arr(4, i8)), ptr(tup), w.type_idx(4), ptr(w.arr(1, i8))});
    auto [m, x, y, p, q, r, i, s] = lam->vars<8>();

    // World::call of a mere Def takes the Holes.
    auto same = [&]<class Id>(Id id, auto... args) {
        auto def = w.call(id, args...);
        CHECK(def == w.call(w.annex(id), args...));
        CHECK(!def->has_hole());
    };

    same(core::wrap::add, core::Mode::none, Defs{x, y});
    same(core::conv::u, core::Mode::none, 64_n, x);
    same(core::icmp::e, Defs{x, y});
    same(core::div::udiv, m, Defs{x, y});
    CHECK(w.call<mem::load>(m, p) == w.call(w.annex<mem::load>(), m, p));
    CHECK(w.call<mem::store>(m, Defs{p, x}) == w.call(w.annex<mem::store>(), m, Defs{p, x}));
    CHECK(w.call<mem::lea>(Defs{q, i}) == w.call(w.annex<mem::lea>(), Defs{q, i}));
    CHECK(w.call<mem::lea>(Defs{r, w.lit_ff()}) == w.call(w.annex<mem::lea>(), Defs{r, w.lit_ff()}));
    CHECK(w.call<mem::load>(m, s) == w.call(w.annex<mem::load>(), m, s));

    SUBCASE("too few arguments leave the inference to the Holes") {
        auto partial = w.call(core::wrap::add, core::Mode::none);
        CHECK(w.call(partial, Defs{x, y}) == w.call(core::wrap::add, core::Mode::none, Defs{x, y}));
    }
}
