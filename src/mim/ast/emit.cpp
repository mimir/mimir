#include <charconv>

#include "mim/def.h"
#include "mim/rewrite.h"

#include "mim/ast/ast.h"

#include "family.h"
#include "implicits.h"

using namespace std::literals;

namespace mim::ast {

using Tag = Tok::Tag;

class Emitter {
public:
    Emitter(AST& ast, Info& info, bool record)
        : ast_(ast)
        , info_(info)
        , record_(record) {}

    bool recording() const { return record_; }

    void record_extract_kind(const InfixExpr* ex, ExtractKind kind) {
        if (record_) info_.extract_kinds_[ex] = kind;
    }

    void add_implicit(const Expr* expr, const Def* arg) {
        assert(expr);
        info_.expr2implicit_args_[expr].emplace_back(arg);
    }

    void clear_implicits(const Expr* expr) {
        assert(expr);
        info_.expr2implicit_args_.erase(expr);
    }

    const Def* implicit_holes(const Expr* expr, const Def* callee) {
        if (!record_) return world().implicit_holes(callee);
        while (auto type = callee->unfold_type()) {
            auto pi = Pi::isa_implicit(type->zonk());
            if (!pi) break;
            auto hole = world().mut_hole(pi->dom());
            add_implicit(expr, hole);
            callee = world().app(callee, hole);
        }
        return callee;
    }

    const Def* record_implicit_holes(const Expr* expr, const Def* callee) {
        if (record_) clear_implicits(expr);
        return implicit_holes(expr, callee);
    }

    const Def* implicit_app(const Expr* app, const Def* callee, const Def* arg) {
        if (!app) return world().implicit_app(callee, arg);
        return record(app, world().app(implicit_holes(app, callee), arg));
    }

    const Def* record(const Expr* expr, const Def* def) {
        assert(expr);
        if (record_) info_.expr2def_[expr] = def;
        return def;
    }

    void add_source(const Def* def, const Node* node) {
        assert(def && node);
        info_.def2ast_nodes_[def].insert(node);
    }

    AST& ast() const { return ast_; }
    World& world() { return ast().world(); }
    Driver& driver() { return world().driver(); }
    fe::Error& error() { return driver().error(); }

    /// Registers @p def as the annex that @p decl declares, if any.
    /// We must take the name from the declaration rather than from Def::sym, since hash-consing can make several
    /// annexes share a single Def (e.g. `mod foo anx let bar = 23; anx let baz = 23; end`).
    void attach(const Decl* decl, const Def* def) {
        if (auto [annex, sub] = decl->annex_sub(); annex)
            world().annexes().attach(annex->base() + sub, annex->qualified(driver(), decl->dbg().sym()), def);
    }

    /// @name Names
    /// Field and constructor names live on the Def, so same-shaped types share one table.
    ///@{
    void add_names(const Def* def, const Info::FieldAndCtorIndices& sym2idx) {
        assert(def);
        if (sym2idx.empty()) return;
        auto& names = info_.field_and_ctor_indices_[def];
        for (const auto& [sym, i] : sym2idx) {
            auto [it, inserted] = names.emplace(sym, i);
            if (!inserted && it->second != i) it->second = std::nullopt;
        }
    }

    void add_names(const Def* def, const Info::FieldAndCtorIndices& sym2idx, const Node* source) {
        assert(def && source);
        if (sym2idx.empty()) return;
        if (record_) add_source(def, source);
        add_names(def, sym2idx);
    }

    /// Copies the names of @p nom's declaration onto the corresponding parts of @p nom - an instance of it.
    void adopt_names(const Nom* nom) {
        auto decl = nom_scope(nom).decl;
        if (decl == nom || !adopted_.emplace(nom).second) return;
        auto visited = DefSet();
        adopt_names(decl->op(), nom->op(), visited);
    }

    /// A declared @p variant prints under its name; an anonymous one spells out its cases, named as source does.
    /// Streams lazily, as only Diag::render knows how to name a Def.
    auto variant_str(const Variant* variant) {
        auto names = fe::Vector<std::string>();
        for (auto i : std::views::iota(size_t(0), variant->num_ops())) {
            auto syms = info_.ctor_names(variant, i);
            names.emplace_back(syms.empty() ? std::format("_{}", i) : syms.front());
        }
        return fe::StreamFn{[variant, names = std::move(names)](std::ostream& os) -> std::ostream& {
            if (auto sym = variant->sym(); sym && sym != '_') return std::print(os, "{}", variant), os;
            if (names.empty()) return os << "(|)";
            os << '(';
            for (auto sep = ""; auto i : std::views::iota(size_t(0), names.size())) {
                std::print(os, "{}| {}", sep, names[i]);
                if (auto op = variant->op(i); op != variant->world().sigma()) std::print(os, ": {}", op);
                sep = " ";
            }
            return os << ')';
        }};
    }

    std::optional<size_t> find_name(const Def* def, Dbg dbg) {
        auto sym2idx = info_.field_and_ctor_indices(def);
        auto i       = sym2idx ? fe::lookup(*sym2idx, dbg.sym()) : nullptr;
        if (!i) return {};
        if (*i) return *i;
        if (auto variant = def->isa<Variant>())
            error()
                .e(dbg.loc(), "constructor `{}` is ambiguous in variant `{}`", dbg, variant_str(variant))
                .n("variants of the same shape name it at different positions")
                .n("select the case by index instead, as in `T#0`")
                .bail();
        error()
            .e(dbg.loc(), "field `{}` is ambiguous in `{}`", dbg, def)
            .n("sigmas of the same shape name it at different positions")
            .n("select the field by index instead, as in `t#0_2`")
            .bail();
    }

    void add_ctors(const Def* variant, const VariantExpr* expr) {
        auto sym2idx = Info::FieldAndCtorIndices();
        for (size_t i = 0, n = expr->num_ctors(); i != n; ++i) {
            auto dbg = expr->ctor(i)->dbg();
            if (!sym2idx.emplace(dbg.sym(), i).second) error().e(dbg.loc(), "constructor `{}` declared twice", dbg);
        }
        add_names(variant, sym2idx, expr);
    }

    /// Also `_i` - how the dumper spells case `i` - selects that case even if the variant names it otherwise.
    std::optional<size_t> find_ctor(const Variant* variant, Dbg dbg) {
        if (auto i = find_name(variant, dbg)) return i;
        auto sym  = dbg.sym();
        auto name = sym.view();
        if (name.size() < 2 || name[0] != '_' || (name.size() > 2 && name[1] == '0')) return {};
        size_t i       = 0;
        auto [end, ec] = std::from_chars(name.data() + 1, name.data() + name.size(), i);
        if (ec != std::errc() || end != name.data() + name.size() || i >= variant->num_ops()) return {};
        return i;
    }

    size_t ctor(const Variant* variant, Dbg dbg) {
        if (auto i = find_ctor(variant, dbg)) return *i;
        error().e(dbg.loc(), "variant `{}` has no constructor `{}`", variant_str(variant), dbg).bail();
    }

    /// Every name case @p i goes by, sorted for a deterministic diagnostic; its index if it has none.
    std::string ctor_names(const Variant* variant, size_t i) {
        auto names = info_.ctor_names(variant, i);
        if (names.empty()) return std::format("`{}`", i);
        for (auto& name : names)
            name = std::format("`{}`", name);
        return std::format("{}", fe::Join(names, " / "));
    }
    ///@}

    /// @name Nominal scope
    /// Only the `mod` declaring a private `nom` - or one nested in it - may access its representation.
    ///@{
    void push_mod(const ModDecl* mod) { mods_.emplace_back(mod); }
    void pop_mod() { mods_.pop_back(); }
    /// An imported file is emitted from within its importer's mods, but it is not nested in them.
    [[nodiscard]] auto enter_file(const File* file) { return fe::Restore(mods_, fe::Vector<const ModDecl*>{file}); }

    struct NomScope {
        const Nom* decl;
        const ModDecl* owner;
    };

    void add_nom(const Nom* nom, const NomDecl* decl) {
        if (record_) info_.nominals_[nom->key()] = {nom, decl};
        key2nom_scope_[nom->key()] = {nom, decl->rep_vis() == Vis::Priv ? mods_.back() : nullptr};
    }

    /// The declared `nom` that @p nom instantiates and, if its representation is private, the `mod` owning it.
    NomScope nom_scope(const Nom* nom) const {
        auto i = key2nom_scope_.find(nom->key());
        return i != key2nom_scope_.end() ? i->second : NomScope{nom, nullptr};
    }

    bool within(const ModDecl* mod) const { return std::ranges::find(mods_, mod) != mods_.end(); }
    ///@}

    /// @name Implicits
    ///@{
    void add_implicits(const Def* head, const AxmDecl* axm) { head2implicits_.emplace(head, axm); }
    void add_implicits(const Def* head, const LamDecl* lam) {
        if (std::ranges::any_of(lam->doms(), [](const auto& dom) { return dom->is_implicit(); }))
            head2implicits_.emplace(head, lam);
    }

    /// How to find the implicit arguments of @p head without any Hole, or `nullptr`.
    const Implicits* isa_implicits(const Def* head) {
        if (driver().flags().no_fast_infer) return nullptr;
        auto i = head2implicits_.find(head);
        if (i == head2implicits_.end()) return nullptr;
        auto& res = decl2implicits_[i->second];
        if (res) return res.get();
        if (auto lam = i->second->isa<LamDecl>())
            res = std::make_unique<Implicits>(lam);
        else
            res = std::make_unique<Implicits>(i->second->as<AxmDecl>(), /*bootstrap=*/false);
        return res.get();
    }
    ///@}

private:
    /// Walks @p decl and @p inst in lockstep; a `Sigma` may have normalized to an `Arr` in @p inst.
    void adopt_names(const Def* decl, const Def* inst, DefSet& visited) {
        if (decl == inst || decl->isa<Nom>() || inst->isa<Nom>() || !visited.emplace(decl).second) return;
        if (auto i = info_.field_and_ctor_indices(decl)) {
            auto sym2idx = *i; // add_names may rehash the table
            add_names(inst, sym2idx);
            if (record_) {
                auto sources = info_.def2ast_nodes_.at(decl);
                for (auto node : sources)
                    add_source(inst, node);
            }
        }
        if (decl->node() == inst->node() && decl->num_ops() == inst->num_ops()) {
            for (size_t k = 0, n = decl->num_ops(); k != n; ++k)
                adopt_names(decl->op(k), inst->op(k), visited);
        } else if (auto sigma = decl->isa<Sigma>()) {
            if (auto n = sigma->num_ops(); Lit::isa(inst->arity()) == n)
                for (size_t k = 0; k != n; ++k)
                    adopt_names(sigma->op(k), inst->proj(n, k), visited);
        }
    }

    AST& ast_;
    Info& info_;
    bool record_;
    fe::Vector<const ModDecl*> mods_;
    ankerl::unordered_dense::map<flags_t, NomScope> key2nom_scope_;
    DefSet adopted_;
    DefMap<const Decl*> head2implicits_;
    ankerl::unordered_dense::map<const Decl*, std::unique_ptr<Implicits>> decl2implicits_;
};

/*
 * File
 */

void File::emit(AST& ast) const {
    // Emission needs field and constructor names even when the caller discards them.
    Info local;
    auto emitter = Emitter(ast, local, /*record=*/false);
    emit(emitter);
}

void File::emit(AST& ast, Info& info) const {
    assert(!emitted_);
    auto emitter = Emitter(ast, info, /*record=*/true);
    emit(emitter);
}

void File::emit(Emitter& e) const {
    if (emitted_) return;
    emitted_ = true;

    auto mods = e.enter_file(this);
    auto _    = e.world().push(loc());
    for (auto import : implicit_imports())
        import->emit(e);
    emit_decls(e);
}

void UseDecl::emit(Emitter& e) const {
    if (file()) file()->emit(e);
}

/*
 * Ptrn::emit_value
 */

/// A wildcard binds nothing, so the Def it would name need not exist - and a dump would then have to name it.
static bool is_wildcard(const Ptrn* ptrn) {
    if (auto id = ptrn->isa<IdPtrn>()) return id->dbg().is_anon();
    if (auto tuple = ptrn->isa<TuplePtrn>())
        return std::ranges::all_of(tuple->ptrns(), [](auto p) { return is_wildcard(p.get()); });
    return false;
}

const Def* ErrorPtrn::emit_value(Emitter&, const Def* def) const { return def; }

static const Def* assign(Emitter& e, const Ptrn* ptrn, const Def* type, const Def* def) {
    if (auto res = Check::coerce(type, def)) return res->set(ptrn->dbg());

    e.error()
        .e(ptrn->loc(), "value bound to `{}` is not assignable to its annotated type", ptrn->dbg().sym())
        .n("expected `{}`, got `{}`", type, type_of(def))
        .bail();
}

const Def* IdPtrn::emit_value(Emitter& e, const Def* def) const {
    return def_ = type() ? assign(e, this, emit_type(e), def) : def->set(dbg());
}

const Def* IdDecl::emit(const Def* def) const { return def_ = def->set(dbg()); }

const Def* GrpPtrn::emit_value(Emitter& e, const Def* def) const { return def_ = assign(e, this, emit_type(e), def); }

const Def* AliasPtrn::emit_value(Emitter& e, const Def* def) const {
    return def_ = ptrn()->emit_value(e, def)->set(dbg());
}

const Def* Ptrn::emit_proj(Emitter& e, const Def* def, size_t n, size_t i) const {
    auto _ = e.world().push(loc());
    if (is_wildcard(this)) return emit_type(e), nullptr;
    return emit_value(e, def->proj(n, i));
}

/// Binds @p ptrn to the Var of @p mut - which a wildcard does not create.
static void emit_var(Emitter& e, const Ptrn* ptrn, Def* mut) {
    if (is_wildcard(ptrn))
        ptrn->emit_type(e);
    else
        ptrn->emit_value(e, mut->var());
}

const Def* TuplePtrn::emit_value(Emitter& e, const Def* def) const {
    auto _ = e.world().push(loc());
    emit_type(e);
    auto n = num_ptrns();
    // An unset Hole type has arity 1 until inference resolves it, so only a known arity may be rejected.
    if (auto t = def->type()->zonk(); n != 1 && !Hole::isa_unset(t))
        if (auto a = Lit::isa(t->arity()); a && *a != n)
            e.error().e(loc(), "pattern has {} components, but a value of type `{}` has {}", n, t, *a).bail();
    for (size_t i = 0; i != n; ++i)
        ptrn(i)->emit_proj(e, def, n, i);
    return def_ = def;
}

/*
 * Ptrn::emit_Type
 */

const Def* ErrorPtrn::emit_type(Emitter&) const { std::unreachable(); }

const Def* IdPtrn::emit_type(Emitter& e) const {
    auto _               = e.world().push(loc());
    return emitted_type_ = type() ? type()->emit(e) : e.world().mut_hole_type();
}

const Def* AliasPtrn::emit_type(Emitter& e) const { return ptrn()->emit_type(e); }

// The leading IdPtrn has just emitted the group's type.
const Def* GrpPtrn::emit_type(Emitter&) const { return id()->emitted_type_; }

const Def* TuplePtrn::emit_type(Emitter& e) const { return emit_body(e, {}); }

const Def* TuplePtrn::emit_body(Emitter& e, const Def* decl) const {
    auto _ = e.world().push(loc());
    auto n = num_ptrns();
    Sigma* sigma;
    if (decl)
        sigma = decl->as_mut<Sigma>();
    else
        sigma = e.world().mut_sigma(e.world().type_pending(), n);
    auto var     = sigma->var();
    auto sym2idx = Info::FieldAndCtorIndices();

    for (size_t i = 0; i != n; ++i) {
        sigma->set(i, ptrn(i)->emit_type(e));
        ptrn(i)->emit_proj(e, var, n, i);
        if (auto sym = field(i)) sym2idx[sym] = i;
    }

    e.add_names(sigma, sym2idx, this);
    auto imm = sigma->immutabilize();
    // A 1-Sigma collapses to its field's type, which must not inherit the name.
    if (imm && n > 1) e.add_names(imm, sym2idx, this);
    return imm ? imm : sigma;
}

/*
 * Expr
 */

const Def* Expr::emit(Emitter& e) const {
    auto _ = e.world().push(loc());
    return e.record(this, emit_(e));
}

const Def* Expr::emit_decl(Emitter& e, const Def* type) const {
    auto _ = e.world().push(loc());
    return e.record(this, emit_decl_(e, type));
}

void Expr::emit_body(Emitter& e, const Def* decl) const {
    auto _ = e.world().push(loc());
    emit_body_(e, decl);
}

const Def* ErrorExpr::emit_(Emitter&) const { std::unreachable(); }
const Def* HoleExpr::emit_(Emitter& e) const { return e.world().mut_hole(e.world().mut_hole_type()); }

const Def* PathExpr::emit_(Emitter& e) const {
    assert(decl());
    if (auto def = decl()->def()) return def;
    if (auto nom = decl()->isa<NomDecl>()) {
        if (auto def = nom->emit_ahead(e)) return def;
        e.error()
            .e(loc(), "nominal type `{}` refers to itself", dbg().sym())
            .n("a `nom` can only refer to itself through a sigma, a variant, or a function type")
            .bail();
    }
    e.error().e(loc(), "`{}` is a module and not a value", dbg().sym()).bail();
}

const Def* TypeExpr::emit_(Emitter& e) const {
    auto l = level()->emit(e);
    return e.world().type(l);
}

const Def* RuleExpr::emit_(Emitter& e) const {
    auto& w   = e.world();
    auto rule = w.mut_rule(w.rho(w.mut_hole_type(), w.mut_hole_type()));
    rule->set(name());
    rule->set_meta(meta() ? meta()->emit_type(e) : w.sigma());
    if (meta()) emit_var(e, meta(), rule);
    rule->set_lhs(lhs()->emit(e));
    rule->set_guard(guard()->emit(e));
    rule->set_rhs(rhs()->emit(e));
    if (auto var = rule->has_var(); var && rule->type()->has_free_var(var))
        e.error()
            .e(loc(), "the type of a rule must not depend on its meta variables")
            .n("its type is `{}`; make what it depends on a parameter of the family", rule->type()->zonk())
            .bail();
    if (auto rho = rule->type(); is_norm() && !Check::alpha(rho->dom(), rho->codom()))
        e.error()
            .e(loc(), "a normalizing rule must not change the type")
            .n("its left-hand side has type `{}` but its right-hand side has type `{}`", rho->dom(), rho->codom())
            .bail();
    return rule;
}

const Def* PrimaryExpr::emit_(Emitter& e) const {
    // clang-format off
    switch (tag()) {
        case Tag::K_Level: return e.world().type_level();
        case Tag::K_Nat:  return e.world().type_nat();
        case Tag::K_Idx:  return e.world().type_idx();
        case Tag::K_Bool: return e.world().type_bool();
        case Tag::K_ff:   return e.world().lit_ff();
        case Tag::K_tt:   return e.world().lit_tt();
        case Tag::K_i1:   return e.world().lit_i1();
        case Tag::K_i2:   return e.world().lit_i2();
        case Tag::K_i4:   return e.world().lit_i4();
        case Tag::K_i8:   return e.world().lit_i8();
        case Tag::K_i16:  return e.world().lit_i16();
        case Tag::K_i32:  return e.world().lit_i32();
        case Tag::K_i64:  return e.world().lit_i64();
        case Tag::K_I1:   return e.world().type_i1();
        case Tag::K_I2:   return e.world().type_i2();
        case Tag::K_I4:   return e.world().type_i4();
        case Tag::K_I8:   return e.world().type_i8();
        case Tag::K_I16:  return e.world().type_i16();
        case Tag::K_I32:  return e.world().type_i32();
        case Tag::K_I64:  return e.world().type_i64();
        case Tag::T_star: return e.world().type<0>();
        case Tag::T_box:  return e.world().type<1>();
        default: std::unreachable();
    }
    // clang-format on
}

/// If @p type is a `math.F` type of known precision/exponent, yields its bit width.
/// Note that libmim must not depend on the generated math plugin header, so lookup the Axm at runtime instead.
static std::optional<nat_t> isa_math_f(Emitter& e, const Def* type) {
    auto math_f = e.world().annex(e.world().sym("math.F"));
    if (auto app = type->zonk()->isa<App>(); math_f && app && app->callee() == math_f) {
        if (auto [p, ex] = app->arg()->projs<2>([](auto op) { return Lit::isa(op); }); p && ex) {
            if (*p == 10 && *ex == 5) return 16;
            if (*p == 23 && *ex == 8) return 32;
            if (*p == 52 && *ex == 11) return 64;
        }
    }
    return {};
}

/// A float Tok stores its value as mim::f64 bits; re-encode them for the width of the annotated type @p t.
static u64 encode_f(Emitter& e, [[maybe_unused]] Loc loc, const Def* t, u64 bits) {
    if (auto width = isa_math_f(e, t)) {
        auto val = std::bit_cast<f64>(bits);
        switch (size_t(*width)) {
#if defined(__STDCPP_FLOAT16_T__)
            case 16: return std::bit_cast<u16>(f16(val));
#else
            case 16: e.error().e(loc, "16-bit floating-point literals are not supported on this platform").bail();
#endif
            case 32: return std::bit_cast<u32>(f32(val));
            default: break;
        }
    }
    return bits;
}

const Def* LitExpr::emit_(Emitter& e) const {
    auto t = type() ? type()->emit(e) : nullptr;
    // clang-format off
    switch (tag()) {
        case Tag::L_f:   return t ? e.world().lit(t, encode_f(e, loc(), t, std::bit_cast<u64>(tok().lit_f()))) : e.world().lit_nat(std::bit_cast<u64>(tok().lit_f()));
        case Tag::L_s:
            if (auto size = t ? Idx::isa_lit(t) : std::nullopt; size && *size != 0) {
                auto mag = -tok().lit_u();
                return e.world().lit(t, (*size - mag % *size) % *size);
            }
            [[fallthrough]];
        case Tag::L_u:   return t ? e.world().lit(t, tok().lit_u()) : e.world().lit_nat(tok().lit_u());
        case Tag::L_i:   { auto [size, val] = tok().lit_i(); return e.world().lit_idx(size, val); }
        case Tag::L_c:   return e.world().lit_i8(tok().lit_c());
        case Tag::L_str: return e.world().tuple(tok().sym());
        case Tag::T_bot: return t ? e.world().bot(t) : e.world().type_bot();
        case Tag::T_top: return t ? e.world().top(t) : e.world().type_top();
        default: std::unreachable();
    }
    // clang-format on
}

const Def* DeclExpr::emit_(Emitter& e) const {
    if (is_where())
        for (auto decl : decls() | std::views::reverse)
            decl->emit(e);
    else
        for (auto decl : decls())
            decl->emit(e);
    return expr()->emit(e);
}

const Def* InfixExpr::emit_decl_(Emitter& e, const Def* type) const {
    assert(op().isa(Tag::T_arrow_r));
    return e.world().mut_pi(type, false);
}

void InfixExpr::emit_body_(Emitter& e, const Def* decl) const {
    auto pi = decl->as_mut<Pi>();
    pi->set_dom(lhs()->emit(e));
    pi->set_codom(rhs()->emit(e)); // TODO try to immutabilize
}

const Def* InfixExpr::emit_index(Emitter& e, const Def* tup) const {
    auto& w = e.world();
    // A simple path names a field of tup's Sigma before anything the binder resolved it to.
    if (auto path = rhs()->isa<PathExpr>(); path && path->path()->dbgs().size() == 1) {
        auto dbg = path->dbg();
        if (auto i = e.find_name(tup->type(), dbg)) {
            e.record_extract_kind(this, ExtractKind::Field);
            if (auto decl = path->decl())
                e.error()
                    .w(dbg.loc(), "`{}` names both field {} of `{}` and a declaration in scope; using the field", dbg,
                       *i, tup->type())
                    .n(decl->loc(), "declaration here")
                    .n("parenthesize it, as in `#({})`, to extract by the declaration instead", dbg);
            return w.lit(w.type_idx(tup->type()->arity()), *i);
        }
        if (!path->decl()) e.error().e(dbg.loc(), "cannot resolve field `{}` for extraction", dbg).bail();
    }
    e.record_extract_kind(this, ExtractKind::Index);
    return rhs()->emit(e);
}

/// A private `nom`'s representation is confined to the `mod` that declared it; the type itself is not.
static void check_nom_scope(Emitter& e, Loc loc, const Nom* nom) {
    auto [decl, owner] = e.nom_scope(nom);
    if (!owner || e.within(owner)) return;
    auto where = owner->isa<File>() ? fe::format_cite("file `{}`", owner->loc().src->path().filename().string())
                                    : fe::format_cite("module `{}`", owner->dbg());
    e.error()
        .e(loc, "the representation of private nominal type `{}` is only accessible within {}", nom, where)
        .n(decl->loc(), "declared here")
        .bail();
}

/// Checks and prepares access to @p nom's representation.
static void open_nom(Emitter& e, Loc loc, const Nom* nom) {
    check_nom_scope(e, loc, nom);
    e.adopt_names(nom);
}

/// Unwraps @p tup if it is a value of a `nom` and @p ex names one of its fields; `nullptr` otherwise.
static const Def* unwrap_field(Emitter& e, const InfixExpr* ex, const Def* tup) {
    auto nom  = tup->isa_type<Nom>();
    auto path = ex->rhs()->isa<PathExpr>();
    if (!nom || !path || path->path()->dbgs().size() != 1) return nullptr;
    e.adopt_names(nom);
    if (!e.find_name(nom->op(), path->dbg())) return nullptr;
    open_nom(e, ex->loc(), nom);
    return e.world().struc(tup);
}

const Def* PrefixExpr::emit_(Emitter& e) const {
    auto def = rhs()->emit(e);
    switch (op().tag()) {
        case Tag::T_extract:
            if (auto nom = def->isa_type<Nom>()) {
                open_nom(e, loc(), nom);
                return e.world().struc(def);
            }
            if (!def->zonk()->isa_type<Single>()) {
                auto& err = e.error().e(
                    loc(), "operand of prefix `#` is of type `{}` but must be of nominal or singleton type",
                    type_of(def));
                if (def->zonk()->isa<Nom>()) err.n("`{}` is a nominal type itself; `#` unwraps a value of it", def);
                err.bail();
            }
            return e.world().unwrap(def);
        default: std::unreachable();
    }
}

/// `T#C` or `T#i` selects case `C` or `i` of the Variant `T`: a constructor function - or its value for a `[]` payload.
/// If @p nom is given, `T` is its body and the constructor yields @p nom.
static const Def* emit_ctor(Emitter& e, const Variant* variant, const InfixExpr* ex, const Nom* nom = nullptr) {
    auto index = ex->rhs();
    auto& w    = e.world();
    auto i     = std::optional<nat_t>();

    if (auto path = index->isa<PathExpr>(); path && path->path()->dbgs().size() == 1)
        i = path->decl() ? e.find_ctor(variant, path->dbg()) : e.ctor(variant, path->dbg());
    e.record_extract_kind(ex, i ? ExtractKind::Constructor : ExtractKind::Index);
    if (!i) i = Lit::isa(index->emit(e));
    if (!i) e.error().e(index->loc(), "a case of a variant must be selected by name or by literal index").bail();
    if (*i >= variant->num_ops())
        e.error()
            .e(index->loc(), "variant `{}` has {} cases but case {} was requested", e.variant_str(variant),
               variant->num_ops(), *i)
            .bail();

    auto type    = nom ? static_cast<const Def*>(nom) : variant;
    auto payload = variant->op(size_t(*i));
    if (payload == w.sigma()) return w.inj(type, *i, w.tuple());
    auto ctor = w.mut_lam(w.pi(payload, type));
    return ctor->set(true, w.inj(type, *i, ctor->var()));
}

/// Applies @p callee to the @p n arguments that @p emit_arg yields in order together with the Loc of their App.
/// Reads each implicit argument off the types of the explicit ones if possible, and leaves it to a Hole otherwise.
static const Def* emit_app(Emitter& e, const Def* callee, auto emit_arg, const auto& apps) {
    auto& w      = e.world();
    const auto n = apps.size();
    auto loc     = fe::Vector<Loc>();
    // All explicit arguments so far; `core.wrap.add mode` has some already.
    auto args = DefVec();
    callee    = callee->zonk();
    for (auto app = callee->isa<App>(); app; app = app->callee()->isa<App>())
        args.emplace_back(app->arg());
    std::ranges::reverse(args);

    const auto num = args.size();
    auto implicits = e.isa_implicits(App::uncurry_callee(callee));
    auto is_open   = [&](size_t group) { return implicits && group < implicits->num_groups(); };
    for (size_t group = 0; group != num && implicits; ++group)
        if (!is_open(group) || implicits->is_implicit(group)) implicits = nullptr;

    auto emit = [&] {
        auto [l, arg] = emit_arg(loc.size());
        loc.emplace_back(l);
        args.emplace_back(arg);
    };

    if (e.recording())
        for (auto app : apps)
            e.clear_implicits(app);

    for (size_t i = 0, group = num; i != n; ++group) {
        if (i == loc.size()) emit();
        auto app            = e.recording() ? apps[i] : nullptr;
        const Def* implicit = nullptr;
        if (is_open(group) && implicits->is_implicit(group)) {
            if (auto num_args = implicits->num_args(group); num_args != 0 && num_args <= num + n) {
                // An argument with a Hole must be applied before the next one is emitted, which may need its solution.
                while (args.size() < num_args && infer::type(args.back()->zonk()))
                    emit();
                if (args.size() >= num_args) implicit = implicits->solve(group, args);
            }
            auto _ = w.push(loc[i]);
            if (!implicit) implicit = w.mut_hole(callee->zonk()->isa_type<Pi>()->dom());
            if (app) e.add_implicit(app, implicit);
            callee = w.app(callee, implicit);
        } else {
            auto _ = w.push(loc[i]);
            callee = e.implicit_app(app, callee, args[num + i]);
            ++i;
        }
    }
    return callee;
}

const Def* InfixExpr::emit_(Emitter& e) const {
    auto& w = e.world();

    switch (op().tag()) {
        case Tag::T_extract: {
            auto tup = e.record_implicit_holes(this, lhs()->emit(e));
            if (auto variant = tup->isa<Variant>()) return emit_ctor(e, variant, this);
            if (auto nom = tup->isa<Nom>()) {
                if (auto variant = nom->op()->isa<Variant>()) {
                    open_nom(e, loc(), nom);
                    return emit_ctor(e, variant, this, nom);
                }
            }
            if (auto value = unwrap_field(e, this, tup)) tup = value;
            return w.extract(tup, emit_index(e, tup));
        }
        case Tag::T_arrow_l: {
            fe::Vector<const InfixExpr*> exs;
            auto base = lhs();
            while (auto ex = InfixExpr::isa_op(Tag::T_extract, base)) {
                exs.emplace_back(ex);
                base = ex->lhs();
            }

            if (exs.empty())
                e.error()
                    .e(lhs()->loc(), "expected `#` on the left-hand side of `{}`", Tok::tag2str(op().tag()))
                    .n("an update needs a component, as in `tuple#index {} value`", Tok::tag2str(op().tag()))
                    .bail();

            auto tup = base->emit(e);
            DefVec tups, idxs;
            fe::Vector<const Nom*> noms;
            for (auto ex : exs | std::views::reverse) {
                auto value = unwrap_field(e, ex, tup);
                noms.emplace_back(value ? tup->isa_type<Nom>() : nullptr);
                if (value) tup = value;
                auto idx = ex->emit_index(e, tup);
                tups.emplace_back(tup);
                idxs.emplace_back(idx);
                tup = e.record(ex, w.extract(tup, idx));
            }

            auto val = rhs()->emit(e);
            for (size_t i = tups.size(); i-- != 0;) {
                val = w.insert(tups[i], idxs[i], val);
                if (noms[i]) val = w.name(noms[i], val);
            }
            return val;
        }
        default: break;
    }

    auto c = callee() ? callee()->emit(e) : nullptr;
    auto l = lhs()->emit(e);
    auto r = rhs()->emit(e);

    switch (op().tag()) {
        case Tag::T_arrow_r: return w.pi(l, r);
        case Tag::T_leadsto: return w.rho(l, r);
        case Tag::T_fire: return w.fire(e.record_implicit_holes(this, l), r);
        case Tag::T_at: return w.app(l, r);
        case Tag::K_inj:
            r = e.record_implicit_holes(this, r);
            if (auto nom = r->isa<Nom>()) check_nom_scope(e, loc(), nom);
            return w.inj(r, l);
        default:
            return emit_app(
                e, c, [&](size_t) { return std::pair(loc(), w.tuple({l, r})); },
                std::array<const Expr*, 1>{this}); // MIM_INFIX_SUGAR
    }
}

Lam* MatchExpr::Arm::emit(Emitter& e, const Def* dom) const {
    auto _ = e.world().push(loc());
    if (ptrn()) {
        auto dom_t = ptrn()->emit_type(e);
        if (!Check::alpha(dom_t, dom))
            e.error()
                .e(ptrn()->loc(), "pattern of type `{}` does not match the constructor's payload `{}`", dom_t, dom)
                .bail();
    }
    auto lam = e.world().mut_lam(e.world().pi(dom, e.world().mut_hole_type()));
    if (ptrn()) ptrn()->emit_value(e, lam->var());
    return lam->set(true, body()->emit(e));
}

const Def* MatchExpr::emit_variant(Emitter& e, const Def* scrutinee, const Variant* variant) const {
    auto sel = DefVec(variant->num_ops());
    for (auto arm : arms()) {
        auto i = size_t();
        if (auto index = arm->index()) {
            if (*index >= variant->num_ops())
                e.error()
                    .e(arm->loc(), "variant `{}` has {} cases but case {} was requested", e.variant_str(variant),
                       variant->num_ops(), *index)
                    .bail();
            i = size_t(*index);
        } else if (auto ctor = arm->ctor()) {
            i = e.ctor(variant, ctor);
        } else if (auto id = arm->ptrn()->isa<IdPtrn>(); id && !id->type()) {
            i = e.ctor(variant, id->dbg());
        } else {
            e.error()
                .e(arm->ptrn()->loc(), "an arm of a match on variant `{}` must name a constructor",
                   e.variant_str(variant))
                .bail();
        }
        if (sel[i]) {
            e.error().w(arm->loc(), "this arm is unreachable: constructor {} is already handled",
                        e.ctor_names(variant, i));
            continue;
        }
        sel[i] = arm->emit(e, variant->op(i));
    }

    auto missing = fe::Vector<std::string>();
    for (size_t i = 0, n = sel.size(); i != n; ++i)
        if (!sel[i]) missing.emplace_back(e.ctor_names(variant, i));
    if (!missing.empty()) e.error().e(loc(), "match expression has no arm for {}", fe::Join(missing, ", ")).bail();

    auto ops = DefVec{scrutinee};
    ops.append_range(sel);
    return e.world().match(ops);
}

const Def* MatchExpr::emit_(Emitter& e) const {
    auto scrut = scrutinee()->emit(e);
    if (auto variant = scrut->isa_type<Variant>()) return emit_variant(e, scrut, variant);
    if (auto nom = scrut->isa_type<Nom>())
        if (auto variant = nom->op()->isa<Variant>()) {
            open_nom(e, loc(), nom);
            return emit_variant(e, e.world().struc(scrut), variant);
        }

    e.error()
        .e(scrutinee()->loc(), "scrutinee of a match expression must be of variant type")
        .n("but it has type `{}`", type_of(scrut))
        .bail();
}

void PiExpr::Dom::emit_type(Emitter& e) const {
    // Created before the push: the Pi belongs to the whole function type, not just to this Dom.
    pi_        = decl_ ? decl_ : e.world().mut_pi(e.world().type_pending(), is_implicit());
    auto _     = e.world().push(loc());
    auto dom_t = ptrn()->emit_type(e);

    if (ret_type()) {
        auto sigma = e.world().mut_sigma(e.world().type_pending(), 2);
        auto var   = sigma->var();
        sigma->set(0, dom_t);
        ptrn()->emit_proj(e, var, 2, 0);
        auto ret_t = e.world().cn(ret_type()->emit(e));
        sigma->set(1, ret_t);

        auto imm = sigma->immutabilize();
        pi_->set_dom(imm ? imm : sigma);
    } else {
        pi_->set_dom(dom_t);
        emit_var(e, ptrn(), pi_);
    }
}

const Def* PiExpr::emit_decl_(Emitter& e, const Def* type) const {
    return dom()->decl_ = e.world().mut_pi(type, dom()->is_implicit());
}

void PiExpr::emit_body_(Emitter& e, const Def*) const { emit_(e); }

const Def* PiExpr::emit_(Emitter& e) const {
    dom()->emit_type(e);
    auto cod = codom() ? codom()->emit(e) : e.world().type_bot();
    auto pi  = dom()->pi_->set_codom(cod);
    if (auto imm = pi->immutabilize()) return imm;
    return pi;
}

const Def* LamExpr::emit_decl_(Emitter& e, const Def*) const { return lam()->emit_decl(e), lam()->def(); }
void LamExpr::emit_body_(Emitter& e, const Def*) const { lam()->emit_body(e); }

const Def* LamExpr::emit_(Emitter& e) const {
    auto res = emit_decl(e, {});
    emit_body(e, {});
    return res;
}

const Def* AppExpr::emit_(Emitter& e) const {
    auto [base, apps] = uncurry();
    auto c            = base->emit(e);
    return emit_app(e, c, [&](size_t i) { return std::pair(apps[i]->loc(), apps[i]->arg()->emit(e)); }, apps);
}

const Def* RetExpr::emit_(Emitter& e) const {
    auto& w = e.world();
    auto c  = callee()->emit(e);
    if (auto pi = c->type()->isa<Pi>())
        if (auto cn = pi->ret_pi()) {
            auto a = arg()->emit(e);
            // A dependent domain's ret type refers to the other arguments, so instantiate it with them.
            if (auto sigma = pi->dom()->isa_mut<Sigma>()) {
                auto n    = sigma->num_ops();
                auto args = DefVec(n, [&](size_t i) {
                    return i + 1 == n ? w.bot(sigma->op(i)) : n == 2 ? a : a->proj(n - 1, i);
                });
                if (auto inst = sigma->reduce(w.tuple(args), n - 1)->isa<Pi>()) cn = inst;
            }
            auto con  = w.mut_lam(cn);
            auto pair = w.tuple({a, con});
            auto app  = w.app(c, pair);
            ptrn()->emit_value(e, con->var());
            con->set(false, body()->emit(e));
            return app;
        }

    e.error()
        .e(callee()->loc(), "callee of a `ret` expression must be a returning continuation, but `{}` has type `{}`", c,
           c->type())
        .bail();
}

const Def* SigmaExpr::emit_decl_(Emitter& e, const Def* type) const {
    return e.world().mut_sigma(type, ptrn()->num_ptrns());
}
void SigmaExpr::emit_body_(Emitter& e, const Def* decl) const { ptrn()->emit_body(e, decl); }
const Def* SigmaExpr::emit_(Emitter& e) const { return ptrn()->emit_type(e); }

DefVec VariantExpr::emit_payloads(Emitter& e) const {
    return DefVec(num_ctors(), [&](size_t i) -> const Def* {
        auto type = ctor(i)->type();
        return type ? type->emit(e) : e.world().sigma();
    });
}

const Def* VariantExpr::emit_(Emitter& e) const {
    auto variant = e.world().variant(emit_payloads(e));
    e.add_ctors(variant, this);
    return variant;
}

const Def* VariantExpr::emit_decl_(Emitter& e, const Def* type) const {
    return e.world().mut_variant(type, num_ctors());
}

void VariantExpr::emit_body_(Emitter& e, const Def* decl) const {
    auto variant = decl->as_mut<Variant>();
    variant->set(emit_payloads(e));
    e.add_ctors(variant, this);
}

const Def* TupleExpr::emit_(Emitter& e) const {
    DefVec elems(num_elems(), [&](size_t i) { return elem(i)->emit(e); });
    return e.world().tuple(elems);
}

const Def* SeqExpr::emit_(Emitter& e) const {
    auto s = shape()->emit(e);
    if (auto lit_s = Lit::isa(s); lit_s && *lit_s == 0) return e.world().prod(is_pack());

    if (index()->dbg().is_anon()) { // immutable
        auto b = body()->emit(e);
        return e.world().seq(is_pack(), s, b);
    }

    auto a = e.world().mut_arr(e.world().type_pending());
    a->set_shape(s);

    if (is_pack()) {
        auto p = e.world().mut_pack(a);
        p->set_shape(s);
        auto var = p->var();
        index()->emit(var);
        auto b = body()->emit(e);
        p->set_body(b);
        auto arr_b = b->type();
        if (auto pvar = var->isa<Var>())
            // Use array var in array body instead of pack var
            arr_b = VarRewriter(pvar, a->var()).rewrite(arr_b);
        a->set_body(arr_b);
        return e.world().fuse(p);
    } else {
        auto var = a->var();
        index()->emit(var);
        a->set_body(body()->emit(e));
        return e.world().fuse(a);
    }
}

const Def* SingleExpr::emit_(Emitter& e) const {
    auto def = body()->emit(e);
    return is_wrap() ? e.world().wrap(def) : e.world().single(def);
}

/*
 * Decl
 */

void AxmDecl::emit(Emitter& e) const {
    auto _                 = e.world().push(loc());
    auto type              = type_->emit(e);
    auto [n_curry, n_trip] = Axm::infer_curry_and_trip(type);
    // An Axm cannot be replaced by the inhabitant, which all other values of a singleton type collapse to.
    if (e.world().inhabitant(type))
        e.error().e(type_->loc(), "axiom of singleton type `{}` carries no information", type).bail();
    if (curry_) {
        if (curry_.lit_u() > n_curry)
            e.error().e(curry_.loc(), "curry counter cannot be greater than {}", n_curry).bail();
        else
            n_curry = u8(curry_.lit_u());
    }

    if (trip_) {
        if (trip_.lit_u() > n_curry)
            e.error().e(trip_.loc(), "trip counter cannot be greater than curry counter {}", (int)n_curry).bail();
        else
            n_trip = u8(trip_.lit_u());
    }

    for (auto name : names()) {
        auto [annex, sub] = name->annex_sub();
        if (!annex) continue; // binding failed
        auto flags = annex->base() + sub;
        auto axm   = e.world().axm(e.driver().normalizer(flags), n_curry, n_trip, type, flags);
        name->def_ = axm->set(annex->qualified(e.driver(), name->dbg().sym()));
        e.add_implicits(axm, this);
        e.attach(name.get(), axm);
        for (auto alias : name->aliases())
            e.world().annexes().attach_alias(flags, annex->qualified(e.driver(), alias.sym()));
    }
}

void AliasDecl::emit(Emitter& e) const {
    if (!annex_) return; // skip emit if binding failed
    def_ = path()->decl()->def();
    e.world().annexes().attach_alias(annex_->base() + sub_, qualified_);
}

void ModDecl::emit_decls(Emitter& e) const {
    for (auto decl : decls()) {
        decl->emit(e);
        e.world().solve_levels();
    }
}

void ModDecl::emit(Emitter& e) const {
    e.push_mod(this);
    emit_decls(e);
    e.pop_mod();
}

static void externalize(Emitter& e, Loc loc, Sym sym, Lam* lam) {
    if (!lam->is_closed())
        e.error()
            .e(loc,
               "external function `{}` is not closed: its inferred type escapes into the scope of `{}`. This "
               "usually means an unannotated parameter's type could only be inferred to depend on a variable bound "
               "in an inner/sibling scope; add an explicit type annotation to the offending parameter.",
               sym, lam->free_vars().min()->binder()->sym())
            .bail();
    if (auto prev = e.world().externals()[sym])
        e.error()
            .e(loc, "external function `{}` is already defined", sym)
            .n(prev->loc(), "previous definition here")
            .bail();
    lam->externalize();
}

void LetDecl::emit(Emitter& e) const {
    auto _ = e.world().push(loc());
    auto v = value()->emit(e);
    def_   = ptrn()->emit_value(e, v);
    if (auto id = ptrn()->isa<IdPtrn>()) {
        if (is_extern()) emit_external(e, id->dbg().sym(), v);
        e.attach(id, def_);
    }
}

void LetDecl::emit_external(Emitter& e, Sym name, const Def* value) const {
    auto lam = value->zonk()->isa_mut<Lam>();
    if (!lam || !lam->is_set())
        e.error().e(this->value()->loc(), "`extern let` names a function, not `{}`", value).bail();
    if (lam->is_external())
        e.error().e(this->value()->loc(), "`{}` is external already and cannot take a second name", lam).bail();
    lam->set<true>(name);
    externalize(e, loc(), name, lam);
}

void RecDecl::emit(Emitter& e) const {
    emit_decl(e);
    emit_body(e);
    emit_filter(e);
}

void MutualDecl::emit(Emitter& e) const {
    for (auto decl : decls())
        decl->emit_decl(e);
    for (auto decl : decls())
        decl->emit_body(e);
    for (auto decl : decls())
        decl->emit_filter(e);
}

void RecDecl::emit_decl(Emitter& e) const {
    auto _ = e.world().push(loc());
    def_   = body()->emit_decl(e, e.world().type_infer_level());
    def_->set(dbg().sym());
}

void RecDecl::emit_body(Emitter& e) const {
    auto _ = e.world().push(loc());
    body()->emit_body(e, def_);
    // TODO immutabilize?
    e.attach(this, def_);
}

void RecDecl::emit_sugar(Emitter& e, Lam* lam) const {
    emit_decl(e);
    lam->set_body(def_);
    emit_body(e);
}

void NomDecl::emit_decl(Emitter& e) const {
    if (!has_mut_body()) return;
    auto _ = e.world().push(loc());
    emit_nom(e, body()->emit_decl(e, e.world().type_infer_level()));
}

void NomDecl::emit_body(Emitter& e) const {
    auto _ = e.world().push(loc());
    if (has_mut_body()) {
        body()->emit_body(e, def_->as<Nom>()->op());
    } else {
        if (def_) return; // see emit_ahead
        emitting_ = true;
        emit_nom(e, body()->emit(e));
    }
    e.attach(this, def_);
}

const Def* NomDecl::emit_ahead(Emitter& e) const {
    if (!has_mut_body() && !emitting_) emit_body(e);
    return def_;
}

void NomDecl::emit_sugar(Emitter& e, Lam* lam) const {
    // `I dom` then resolves to this very instance as an application of a Lam to its own Var.
    emit_decl(e);
    lam->set_body(emit_ahead(e));
    emit_body(e);
}

void NomDecl::emit_nom(Emitter& e, const Def* body) const {
    // World::dump finds a file's annexes by their qualified sym.
    auto sym = annex_ ? annex_->qualified(e.driver(), dbg().sym()) : dbg().sym();
    auto nom = e.world().nom(e.world().next_gid(), body);
    nom->set(sym);
    e.add_nom(nom, this);
    def_ = nom;
}

Lam* LamDecl::Dom::emit_value(Emitter& e) const {
    // Created before the push: the Lam belongs to the whole declaration, not just to this Dom.
    lam_   = e.world().mut_lam(pi_);
    auto _ = e.world().push(loc());

    if (ret()) {
        auto var = lam_->var();
        ptrn()->emit_proj(e, var, 2, 0);
        ret()->emit(var->proj(2, 1));
    } else {
        emit_var(e, ptrn(), lam_);
    }

    return lam_;
}

void LamDecl::emit_decl(Emitter& e) const {
    auto _      = e.world().push(loc());
    bool is_cps = !ISA(tag_, C_DS);

    // Iterate over all doms: Build a Lam for curr dom, by first building a curried Pi for the remaining doms.
    for (size_t i = 0, n = num_doms(); i != n; ++i) {
        for (auto dom : doms() | std::views::drop(i))
            dom->emit_type(e);

        auto cod = codom() ? codom()->emit(e) : is_cps ? e.world().type_bot() : e.world().mut_hole_type();
        for (auto dom : doms() | std::views::drop(i) | std::views::reverse)
            cod = dom->pi_->set_codom(cod);

        auto cur = dom(i);
        auto lam = cur->emit_value(e);
        if (auto filter = cur->filter()) {
            auto _filter = e.world().push(filter->loc());
            lam->set_filter(filter->emit(e));
        } else if (i + 1 == n && rec_sugar()) {
            lam->set_filter(e.world().mut_hole(e.world().type_bool())); // see emit_filter
        } else {
            lam->set_filter(i + 1 == n && is_cps ? e.world().lit_ff() : e.world().lit_tt());
        }

        if (i == 0)
            e.add_implicits(def_ = lam->set(dbg().sym()), this);
        else
            dom(i - 1)->lam_->set_body(lam);
    }
}

void LamDecl::emit_filter(Emitter& e) const {
    // A regular type constructor unfolds; any other reference puts it on a cycle, whose copies would unfold in turn.
    auto lam = doms().back()->lam_;
    if (auto hole = Hole::isa_unset(lam->filter())) {
        hole->set(e.world().lit_bool(e.world().is_recursive(doms().front()->lam_) != true));
        lam->zonk_mut();
    }
}

void LamDecl::emit_body(Emitter& e) const {
    if (!body()) return; // extern forward declaration: the implementation lives in a native translation unit

    auto _ = e.world().push(loc());
    {
        auto _body = e.world().push(body()->loc());
        auto lam   = doms().back()->lam_;
        if (auto rec = rec_sugar())
            rec->emit_sugar(e, lam);
        else
            lam->set_body(body()->emit(e));
    }

    // rewrite holes
    for (size_t i = 0, n = num_doms(); i != n; ++i) {
        auto rw  = VarRewriter(e.world());
        auto lam = dom(i)->lam_;
        auto pi  = lam->type()->as_mut<Pi>();
        for (auto dom : doms() | std::views::drop(i)) {
            // A Lam's Var that was never created cannot occur in the codomain.
            if (auto var = pi->has_var())
                if (auto lam_var = dom->lam_->has_var()) rw.add(lam_var, var);
            auto cod = pi->codom();
            if (!cod || !cod->isa_mut<Pi>()) break;
            pi = cod->as_mut<Pi>();
        }

        if (auto cod = pi->codom(); cod && cod->has_hole()) pi->set(pi->dom(), rw.rewrite(cod));
    }

    for (auto dom : doms() | std::views::reverse) {
        if (auto imm = dom->pi_->immutabilize()) {
            auto f = dom->lam_->filter();
            auto b = dom->lam_->body();
            dom->lam_->unset()->set_type(imm)->as<Lam>()->set(f, b);
        }
    }

    if (is_extern()) externalize(e, loc(), dbg().sym(), doms().front()->lam_);
    e.attach(this, def_);
}

} // namespace mim::ast
