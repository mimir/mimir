#include <bit>
#include <ostream>

#include "mim/ast/ast.h"
#include "mim/ast/lexer.h"

namespace mim::ast {

using Tag = Tok::Tag;

struct S {
    S(fe::Tab& tab, const Node* node)
        : tab(tab)
        , node(node) {}

    fe::Tab& tab;
    const Node* node;

    friend std::ostream& operator<<(std::ostream& os, const S& s) { return s.node->stream(s.tab, os), os; }
};

} // namespace mim::ast

#ifndef DOXYGEN
template<>
struct std::formatter<mim::ast::S> : fe::ostream_formatter {};
#endif

namespace mim::ast {

template<class T>
struct R {
    R(fe::Tab& tab, fe::View<Ptr<T>> range, std::string_view sep = ", ")
        : tab(tab)
        , range(range)
        , sep(sep) {}

    fe::Tab& tab;
    fe::View<Ptr<T>> range;
    std::string_view sep;

    friend std::ostream& operator<<(std::ostream& os, const R& r) {
        for (std::string_view curr_sep{}; const auto& ptr : r.range) {
            os << curr_sep;
            ptr->stream(r.tab, os);
            curr_sep = r.sep;
        }
        return os;
    }
};

} // namespace mim::ast

#ifndef DOXYGEN
template<class T>
struct std::formatter<mim::ast::R<T>> : fe::ostream_formatter {};
#endif

namespace mim::ast {

/// @p nl ends the last of @p decls with a newline as well.
static void stream_decls(fe::Tab& tab, std::ostream& os, fe::View<Ptr<ValDecl>> decls, bool nl = true);

/// Does @p expr span several statements and hence deserve an indented block of its own?
static bool is_block(const Expr* expr) {
    if (auto decl = expr->isa<DeclExpr>()) return !decl->is_where();
    return expr->isa<RetExpr>();
}

/// Streams @p expr after @p sep - or, if it is a block, on lines of its own, since layout aligns them with its first.
struct B {
    fe::Tab& tab;
    const Expr* expr;
    std::string_view sep = " ";

    friend std::ostream& operator<<(std::ostream& os, const B& b) {
        if (!is_block(b.expr)) return os << b.sep << S(b.tab, b.expr);
        ++b.tab;
        os << '\n' << b.tab << S(b.tab, b.expr);
        --b.tab;
        return os;
    }
};

} // namespace mim::ast

#ifndef DOXYGEN
template<>
struct std::formatter<mim::ast::B> : fe::ostream_formatter {};
#endif

namespace mim::ast {

void Node::dump() const {
    auto tab = fe::Tab::spaces();
    stream(tab, std::cout);
    std::cout << std::endl;
}

/*
 * File
 */

// The output parses back into the same AST: every paren of the input is a TupleExpr, so none is added here.
void File::stream(fe::Tab& tab, std::ostream& os) const { stream_decls(tab, os, decls()); }

/*
 * Ptrn
 */

void ErrorPtrn::stream(fe::Tab&, std::ostream& os) const { os << "<error pattern>"; }
void AliasPtrn::stream(fe::Tab& tab, std::ostream& os) const { std::print(os, "{} as {}", S(tab, ptrn()), dbg()); }
void GrpPtrn::stream(fe::Tab& tab, std::ostream& os) const { std::print(os, "{}: {}", dbg(), S(tab, id()->type())); }

void IdPtrn::stream(fe::Tab& tab, std::ostream& os) const {
    // clang-format off
    if ( dbg() &&  type()) { std::print(os, "{}: {}", dbg(), S(tab, type())); return; }
    if ( dbg() && !type()) { std::print(os, "{}", dbg()); return; }
    if (!dbg() &&  type()) { std::print(os, "{}", S(tab, type())); return; }
    // clang-format on
    os << "<invalid identifier pattern>";
}

void IdDecl::stream(fe::Tab&, std::ostream& os) const { os << dbg(); }

void TuplePtrn::stream(fe::Tab& tab, std::ostream& os) const {
    os << delim_l();
    for (size_t i = 0, n = num_ptrns(); i != n; ++i)
        if (i + 1 != n && ptrn(i + 1)->isa<GrpPtrn>())
            std::print(os, "{} ", ptrn(i)->dbg());
        else
            std::print(os, "{}{}", S(tab, ptrn(i)), i + 1 != n ? ", " : "");
    os << delim_r();
}

/*
 * Expr
 */

void Path::stream(fe::Tab&, std::ostream& os) const { std::print(os, "{}", fe::Join(dbgs(), ".")); }

void PathExpr::stream(fe::Tab& tab, std::ostream& os) const { path()->stream(tab, os); }
void ErrorExpr::stream(fe::Tab&, std::ostream& os) const { os << "<error expression>"; }
void HoleExpr::stream(fe::Tab&, std::ostream& os) const { os << "?"; }
void PrimaryExpr::stream(fe::Tab&, std::ostream& os) const { std::print(os, "{}", tag()); }

static std::string escape_char(char8_t c) { return c == '\'' ? "\\'" : Lexer::escape(std::string(1, char(c))); }

void LitExpr::stream(fe::Tab& tab, std::ostream& os) const {
    switch (tag()) {
        case Tag::L_i: {
            auto [size, val] = tok().lit_i();
            if (size > 1 && fe::has_single_bit(size))
                std::print(os, "{}I{}", val, Idx::size2bitwidth(size));
            else
                std::print(os, "{}_{}", val, size);
            break;
        }
        case Tag::L_s: {
            auto u = tok().lit_u();
            if (u >> 127 != 0)
                std::print(os, "-{}", -u);
            else
                std::print(os, "{}", u);
            break;
        }
        case Tag::L_u: std::print(os, "{}", tok().lit_u()); break;
        case Tag::L_f: {
            auto str = std::format("{}", tok().lit_f());
            // The shortest round-tripping spelling may lack both `.` and exponent, which would lex as an integer.
            if (str.find_first_of(".ein") == std::string::npos) str += ".0";
            os << str;
            break;
        }
        case Tag::L_c: std::print(os, "'{}'", escape_char(tok().lit_c())); break;
        case Tag::L_str: std::print(os, "\"{}\"", Lexer::escape(tok().sym().view())); break;
        case Tag::T_bot:
        case Tag::T_top: os << tag(); break;
        default: std::unreachable();
    }
    if (type()) std::print(os, ":{}", S(tab, type()));
}

void DeclExpr::stream(fe::Tab& tab, std::ostream& os) const {
    if (is_where()) {
        std::println(os, "{} where", S(tab, expr()));
        ++tab;
        stream_decls(tab, os, decls(), false);
        --tab;
    } else {
        for (auto decl : decls())
            std::print(os, "{}\n{}", S(tab, decl.get()), tab);
        std::print(os, "{}", S(tab, expr()));
    }
}

void TypeExpr::stream(fe::Tab& tab, std::ostream& os) const { std::print(os, "Type {}", S(tab, level())); }
void RuleExpr::stream(fe::Tab& tab, std::ostream& os) const {
    std::print(os, "{}", Tag::K_rl);
    if (!meta()) std::print(os, " ()");
    stream_body(tab, os);
}

void RuleExpr::stream_body(fe::Tab& tab, std::ostream& os) const {
    if (meta()) std::print(os, " {}", S(tab, meta()));
    std::print(os, ": {}", S(tab, lhs()));
    if (auto tt = guard()->isa<PrimaryExpr>(); !tt || tt->tag() != Tag::K_tt)
        std::print(os, " when {}", S(tab, guard()));
    std::print(os, " => {}", S(tab, rhs()));
}

void PrefixExpr::stream(fe::Tab& tab, std::ostream& os) const {
    std::print(os, "{}{}", Tok::tag2str(op().tag()), S(tab, rhs()));
}

void InfixExpr::stream(fe::Tab& tab, std::ostream& os) const {
    auto op = Tok::tag2str(this->op().tag());
    if (this->op().isa(Tag::T_extract)) return std::print(os, "{}{}{}", S(tab, lhs()), op, S(tab, rhs()));
    std::print(os, "{} {} {}", S(tab, lhs()), op, S(tab, rhs()));
}

void MatchExpr::Arm::stream(fe::Tab& tab, std::ostream& os) const {
    if (index()) std::print(os, "{} ", *index());
    if (ctor_) std::print(os, "{} ", ctor_);
    if (ptrn()) std::print(os, "{} ", S(tab, ptrn()));
    std::print(os, "=>{}", B(tab, body()));
}

void VariantExpr::Ctor::stream(fe::Tab& tab, std::ostream& os) const {
    if (type()) return std::print(os, "{}: {}", dbg(), S(tab, type()));
    std::print(os, "{}", dbg());
}

void VariantExpr::stream(fe::Tab& tab, std::ostream& os) const {
    if (num_ctors() == 0) return std::print(os, "|");
    for (auto sep = ""; auto ctor : ctors()) {
        std::print(os, "{}| {}", sep, S(tab, ctor.get()));
        sep = " ";
    }
}

void MatchExpr::stream(fe::Tab& tab, std::ostream& os) const {
    std::print(os, "match {} with", S(tab, scrutinee()));
    ++tab;
    for (auto arm : arms())
        std::print(os, "\n{}| {}", tab, S(tab, arm.get()));
    --tab;
}

void PiExpr::Dom::stream(fe::Tab& tab, std::ostream& os) const {
    std::print(os, "{}", S(tab, ptrn()));
    if (ret_type()) std::print(os, " {} {}", Tag::T_arrow_r, S(tab, ret_type()));
}

void PiExpr::stream(fe::Tab& tab, std::ostream& os) const {
    if (tag() == Tag::K_Cn || tag() == Tag::K_Fn) std::print(os, "{} ", tag());
    std::print(os, "{}", S(tab, dom()));
    if (codom()) std::print(os, " {} {}", Tag::T_arrow_r, S(tab, codom()));
}

void LamExpr::stream(fe::Tab& tab, std::ostream& os) const { lam()->stream_(tab, os); }

void AppExpr::stream(fe::Tab& tab, std::ostream& os) const { std::print(os, "{} {}", S(tab, callee()), S(tab, arg())); }

void RetExpr::stream(fe::Tab& tab, std::ostream& os) const {
    std::println(os, "ret {} = {} $ {}", S(tab, ptrn()), S(tab, callee()), S(tab, arg()));
    std::print(os, "{}{}", tab, S(tab, body()));
}

void SigmaExpr::stream(fe::Tab& tab, std::ostream& os) const { ptrn()->stream(tab, os); }
void TupleExpr::stream(fe::Tab& tab, std::ostream& os) const {
    os << '(';
    for (auto sep = ""; auto elem : elems()) {
        std::print(os, "{}{}", sep, B(tab, elem.get(), *sep ? " " : ""));
        sep = ",";
    }
    os << ')';
}

void SeqExpr::stream(fe::Tab& tab, std::ostream& os) const {
    os << (is_pack() ? "‹" : "«");
    if (index()->dbg()) std::print(os, "{}: ", S(tab, index()));
    std::print(os, "{}; {}{}", S(tab, shape()), S(tab, body()), is_pack() ? "›" : "»");
}

void SingleExpr::stream(fe::Tab& tab, std::ostream& os) const {
    std::print(os, "{}{}{}", is_wrap() ? "‹" : "«", S(tab, body()), is_wrap() ? "›" : "»");
}

/*
 * Decl
 */

static std::string_view vis2str(Vis vis) {
    switch (vis) {
        case Vis::Priv: return "priv";
        case Vis::Pub: return "pub";
    }
    std::unreachable();
}

/// Prints `vis`/`extern`/`anx`, skipping `vis` if it's the modifier-nudged Mods::default_vis.
static std::ostream& operator<<(std::ostream& os, const Mods& mods) {
    if (auto vis = mods.resolved_vis(); vis != mods.default_vis()) std::print(os, "{} ", vis2str(vis));
    if (mods.is_extern) std::print(os, "extern ");
    if (mods.is_anx) std::print(os, "anx ");
    return os;
}

} // namespace mim::ast

#ifndef DOXYGEN
template<>
struct std::formatter<mim::ast::Mods> : fe::ostream_formatter {};
#endif

namespace mim::ast {

static void stream_decls(fe::Tab& tab, std::ostream& os, fe::View<Ptr<ValDecl>> decls, bool nl) {
    auto grouped = [](const ValDecl* prev, const ValDecl* curr) {
        return (prev->isa<UseDecl>() && curr->isa<UseDecl>()) || (prev->isa<LetDecl>() && curr->isa<LetDecl>());
    };

    for (size_t i = 0; i != decls.size(); ++i) {
        if (i != 0 && !grouped(decls[i - 1].get(), decls[i].get())) os << '\n';
        std::print(os, "{}{}{}", tab, S(tab, decls[i].get()), nl || i + 1 != decls.size() ? "\n" : "");
    }
}

void AxmDecl::Name::stream(fe::Tab&, std::ostream& os) const { os << fe::Join(names(), " = "); }

/// `axm` is always anx, so only `priv` is ever printed.
void AxmDecl::stream(fe::Tab& tab, std::ostream& os) const {
    if (vis() == Vis::Priv) os << "priv ";
    os << "axm ";
    if (mod_) std::print(os, "{}.", mod_);
    if (is_family())
        std::print(os, "({})", R(tab, names()));
    else
        std::print(os, "{}", S(tab, names().front().get()));
    std::print(os, ": {}", S(tab, type()));
    if (normalizer()) std::print(os, ", {}", normalizer());
    if (curry()) std::print(os, ", {}", curry().lit_u());
    if (trip()) std::print(os, ", {}", trip().lit_u());
}

void AliasDecl::stream(fe::Tab& tab, std::ostream& os) const {
    if (vis() == Vis::Priv) std::print(os, "priv ");
    std::print(os, "anx {} = {}", dbg(), S(tab, path()));
}

void ModDecl::stream(fe::Tab& tab, std::ostream& os) const {
    std::println(os, "{}mod {}", mods(), dbg());
    ++tab;
    stream_decls(tab, os, decls(), false);
    --tab;
}

void UseDecl::stream(fe::Tab& tab, std::ostream& os) const {
    if (is_file_path())
        std::print(os, "{}{} \"{}\"", mods(), tag(), Lexer::escape(file_path().view()));
    else
        std::print(os, "{}{} {}", mods(), tag(), S(tab, path()));
    if (alias()) std::print(os, " as {}", alias());
    if (is_splice() && is_import()) std::print(os, " as {}", Tag::T_star);
}

/// `rule I (dom)* (meta): r` is sugar for `anx lam I (dom)* = rl (meta): r`, so `anx` goes without saying.
static void
stream_rule(fe::Tab& tab, std::ostream& os, const Mods& mods, Dbg dbg, const auto& doms, const RuleExpr* rule) {
    if (mods.resolved_vis() == Vis::Priv) std::print(os, "{} ", vis2str(Vis::Priv));
    std::print(os, "{} {}", rule->is_norm() ? Tag::K_norm : Tag::K_rule, dbg);
    for (auto dom : doms)
        std::print(os, " {}", S(tab, dom.get()));
    rule->stream_body(tab, os);
}

void LetDecl::stream(fe::Tab& tab, std::ostream& os) const {
    if (auto rule = value()->isa<RuleExpr>(); rule && is_anx())
        if (auto id = ptrn()->isa<IdPtrn>(); id && !id->type())
            return stream_rule(tab, os, mods(), id->dbg(), fe::View<Ptr<LamDecl::Dom>>(), rule);
    std::print(os, "{}let {} ={}", mods(), S(tab, ptrn()), B(tab, value()));
}

void RecDecl::stream(fe::Tab& tab, std::ostream& os) const {
    if (auto lam = isa<LamDecl>(); lam && lam->tag() == Tag::K_lam && is_anx() && !lam->codom() && lam->body())
        if (auto rule = lam->body()->isa<RuleExpr>()) return stream_rule(tab, os, mods(), dbg(), lam->doms(), rule);
    std::print(os, "{}", mods());
    stream_(tab, os);
}

void RecDecl::stream_(fe::Tab& tab, std::ostream& os) const { std::print(os, "rec {} ={}", dbg(), B(tab, body())); }
void NomDecl::stream_(fe::Tab& tab, std::ostream& os) const { std::print(os, "nom {} ={}", dbg(), B(tab, body())); }

void MutualDecl::stream(fe::Tab& tab, std::ostream& os) const {
    os << "mutual";
    ++tab;
    for (std::string_view sep = "\n"; auto decl : decls()) {
        std::print(os, "{}{}{}", sep, tab, S(tab, decl.get()));
        sep = "\n\n";
    }
    --tab;
}

void LamDecl::Dom::stream(fe::Tab& tab, std::ostream& os) const {
    std::print(os, "{}", S(tab, ptrn()));
    if (filter()) std::print(os, "@{}", S(tab, filter()));
    // Parser::parse_lam_decl fills in an omitted codomain of a `fun`/`fn` as a hole.
    if (ret_type() && !ret_type()->isa<HoleExpr>()) std::print(os, ": {}", S(tab, ret_type()));
}

void LamDecl::stream_(fe::Tab& tab, std::ostream& os) const {
    if (auto rec = rec_sugar()) {
        std::print(os, "{} {}", rec->isa<NomDecl>() ? "nom" : "rec", dbg());
        for (auto dom : doms())
            std::print(os, " {}", S(tab, dom.get()));
        std::print(os, " ={}", B(tab, rec->body()));
        return;
    }
    std::print(os, "{}", tag());
    if (dbg()) std::print(os, " {}", dbg());
    for (auto dom : doms())
        std::print(os, " {}", S(tab, dom.get()));
    if (codom()) std::print(os, ": {}", S(tab, codom()));
    if (body()) std::print(os, " ={}", B(tab, body()));
}

} // namespace mim::ast
