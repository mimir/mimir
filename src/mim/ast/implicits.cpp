#include "mim/ast/ast.h"

using namespace std::literals;

namespace mim::ast {

namespace {

/// Finds a path through the types of an axiom's explicit arguments to each of its implicit ones.
class Implicits {
public:
    explicit Implicits(const Expr* type) {
        while (type) {
            if (auto pi = type->isa<PiExpr>(); pi && pi->dom() && !pi->dom()->ret_type() && pi->tag() != Tok::Tag::K_Cn
                                               && pi->tag() != Tok::Tag::K_Fn) {
                groups_.emplace_back(pi->dom()->ptrn(), nullptr);
                type = pi->codom();
            } else if (auto arrow = InfixExpr::isa_op(Tok::Tag::T_arrow_r, type)) {
                groups_.emplace_back(nullptr, arrow->lhs());
                type = arrow->rhs();
            } else {
                break;
            }
        }
    }

    /// Streams the specialization of mim::Implicits for the annex enum @p id, if each implicit argument has a path.
    void stream(std::ostream& os, std::string_view id) {
        size_t k = 0;
        for (const auto& [ptrn, expr] : groups_)
            if (ptrn && ptrn->is_implicit())
                want(ptrn);
            else if (ptrn)
                visit(ptrn, std::format("infer::type(a[{}])", k++));
            else
                visit(expr, std::format("infer::type(a[{}])", k++));

        auto solutions = fe::Vector<std::string>();
        for (const auto& [ptrn, _] : groups_)
            if (ptrn && ptrn->is_implicit()) {
                auto s = solution(ptrn);
                if (s.empty()) return;
                solutions.emplace_back(std::move(s));
            }
        if (solutions.empty()) return;

        // The number of explicit arguments that the solutions read.
        size_t num_args = 0;
        for (size_t i = 0; i != k; ++i)
            for (const auto& s : solutions)
                if (s.contains(std::format("(a[{}])", i))) num_args = i + 1;

        std::println(os, "template<> struct Implicits<{}> {{", id);
        std::println(os, "    static constexpr size_t Num_Args = {}, Num_Implicits = {};", num_args, solutions.size());
        std::print(os, "    static constexpr std::array<bool, {}> Groups = {{", groups_.size());
        for (auto sep = ""; const auto& [ptrn, _] : groups_)
            std::print(os, "{}{}", std::exchange(sep, ", "), ptrn && ptrn->is_implicit());
        std::println(os, "}};");
        std::println(os, "    static bool solve(const Def* const* a, const Def** i) {{");
        std::print(os, "        return ");
        for (size_t i = 0; i != solutions.size(); ++i)
            std::print(os, "{}(i[{}] = {})", i == 0 ? "" : " && ", i, solutions[i]);
        std::println(os, ";\n    }}\n}};");
    }

private:
    void want(const Ptrn* ptrn) {
        if (ptrn->dbg()) paths_[ptrn];
        if (auto alias = ptrn->isa<AliasPtrn>()) want(alias->ptrn());
        if (auto tuple = ptrn->isa<TuplePtrn>())
            for (const auto& p : tuple->ptrns())
                want(p.get());
    }

    std::string solution(const Ptrn* ptrn) const {
        if (auto path = fe::lookup(paths_, ptrn); path && !path->empty()) return *path;
        if (auto alias = ptrn->isa<AliasPtrn>()) return solution(alias->ptrn());
        auto tuple = ptrn->isa<TuplePtrn>();
        if (!tuple || tuple->num_ptrns() == 0) return {};
        if (tuple->num_ptrns() == 1) return solution(tuple->ptrn(0));
        auto res = "infer::tuple({"s;
        for (auto sep = ""; const auto& p : tuple->ptrns()) {
            auto s = solution(p.get());
            if (s.empty()) return {};
            res += std::exchange(sep, ", ") + s;
        }
        return res + "})";
    }

    /// A path through an arity goes last, since it fails for a single lane and for several axes.
    void found(const Decl* decl, const std::string& path) {
        auto i = paths_.find(decl);
        if (i == paths_.end()) return;
        if (i->second.empty() || (i->second.contains("infer::arity") && !path.contains("infer::arity")))
            i->second = path;
    }

    void visit(const Ptrn* ptrn, const std::string& path) {
        if (auto id = ptrn->isa<IdPtrn>()) {
            if (id->type()) visit(id->type(), path);
        } else if (auto grp = ptrn->isa<GrpPtrn>()) {
            visit(grp->id(), path);
        } else if (auto alias = ptrn->isa<AliasPtrn>()) {
            visit(alias->ptrn(), path);
        } else if (auto tuple = ptrn->isa<TuplePtrn>()) {
            auto n = tuple->num_ptrns();
            for (size_t i = 0; i != n; ++i)
                visit(tuple->ptrn(i), n == 1 ? path : std::format("infer::component({}, {}, {})", path, n, i));
        }
    }

    /// @p path is a type that @p expr describes.
    void visit(const Expr* expr, const std::string& path) {
        if (auto id = expr->isa<PathExpr>()) {
            if (id->decl()) found(id->decl(), path);
        } else if (auto sigma = expr->isa<SigmaExpr>()) {
            visit(sigma->ptrn(), path);
        } else if (auto arrow = InfixExpr::isa_op(Tok::Tag::T_arrow_r, expr)) {
            visit(arrow->lhs(), std::format("infer::dom({})", path));
            visit(arrow->rhs(), std::format("infer::codom({})", path));
        } else if (auto seq = expr->isa<SeqExpr>(); seq && !seq->is_pack()) {
            visit(seq->shape(), std::format("infer::arity({})", path));
            auto elem = InfixExpr::isa_op(Tok::Tag::T_extract, seq->body());
            if (!seq->index() || !seq->index()->dbg())
                visit(seq->body(), std::format("infer::elem({})", path));
            else if (elem && decl(elem->lhs()) && decl(elem->rhs()) == seq->index())
                found(decl(elem->lhs()), std::format("infer::elems({})", path));
        } else if (expr->isa<AppExpr>()) {
            visit_app(expr, path);
        }
    }

    void visit_app(const Expr* expr, const std::string& path) {
        auto args = fe::Vector<const Expr*>();
        for (auto app = expr->isa<AppExpr>(); app; app = expr->isa<AppExpr>()) {
            args.emplace_back(app->arg());
            expr = app->callee();
        }
        if (auto prim = expr->isa<PrimaryExpr>(); prim && prim->tag() == Tok::Tag::K_Idx) {
            visit_arg(args.front(), std::format("infer::idx({})", path));
        } else if (auto axm = decl(expr) ? decl(expr)->isa<AxmDecl::Name>() : nullptr) {
            // A normalizer may turn the application into anything.
            auto [annex, sub] = axm->annex_sub();
            if (!annex || annex->normalizer) return;
            for (size_t i = 0; i != args.size(); ++i)
                visit_arg(args[i], std::format("infer::arg({}, {:#x}_u128, {})", path, annex->base() | sub, i));
        }
    }

    /// As visit() but @p path is the value @p expr.
    void visit_arg(const Expr* expr, const std::string& path) {
        if (auto tuple = expr->isa<TupleExpr>()) {
            auto n = tuple->elems().size();
            for (size_t i = 0; i != n; ++i)
                visit_arg(tuple->elem(i), n == 1 ? path : std::format("infer::proj({}, {}, {})", path, n, i));
        } else {
            visit(expr, path);
        }
    }

    /// The declaration that @p expr names, behind aliases.
    static const Decl* decl(const Expr* expr) {
        auto id  = expr->isa<PathExpr>();
        auto res = id ? id->decl() : nullptr;
        while (auto alias = res ? res->isa<AliasDecl>() : nullptr)
            res = alias->path()->decl();
        return res;
    }

    fe::Vector<std::pair<const Ptrn*, const Expr*>> groups_;
    ankerl::unordered_dense::map<const Decl*, std::string> paths_;
};

} // namespace

void stream_implicits(std::ostream& os, const AxmDecl* axm, std::string_view id) {
    Implicits(axm->type()).stream(os, id);
}

} // namespace mim::ast
