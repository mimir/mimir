#include "implicits.h"

using namespace std::literals;

namespace mim::ast {

/// The declaration that @p expr names, behind aliases.
static const Decl* isa_decl(const Expr* expr) {
    auto id  = expr->isa<PathExpr>();
    auto res = id ? id->decl() : nullptr;
    while (auto alias = res ? res->isa<AliasDecl>() : nullptr)
        res = alias->path()->decl();
    return res;
}

Implicits::Implicits(const AxmDecl* axm, bool bootstrap)
    : bootstrap_(bootstrap) {
    auto type = axm->type();
    while (type) {
        if (auto pi = type->isa<PiExpr>();
            pi && pi->dom() && !pi->dom()->ret_type() && pi->tag() != Tok::Tag::K_Cn && pi->tag() != Tok::Tag::K_Fn) {
            groups_.emplace_back(pi->dom()->ptrn(), nullptr);
            type = pi->codom();
        } else if (auto arrow = InfixExpr::isa_op(Tok::Tag::T_arrow_r, type)) {
            groups_.emplace_back(nullptr, arrow->lhs());
            type = arrow->rhs();
        } else {
            break;
        }
    }
    search();
}

Implicits::Implicits(const LamDecl* lam) {
    for (const auto& dom : lam->doms()) {
        if (dom->ret()) break; // its domain also has the return continuation
        groups_.emplace_back(dom->ptrn(), nullptr);
    }
    search();
}

/*
 * search
 */

void Implicits::search() {
    size_t k = 0;
    for (const auto& group : groups_)
        if (group.is_implicit())
            want(group.ptrn);
        else if (group.ptrn)
            visit(group.ptrn, Path{k++, {}});
        else
            visit(group.expr, Path{k++, {}});

    for (const auto& group : groups_)
        solutions_.emplace_back(group.is_implicit() ? solution(group.ptrn) : std::nullopt);
}

void Implicits::want(const Ptrn* ptrn) {
    if (ptrn->dbg()) paths_[ptrn];
    if (auto alias = ptrn->isa<AliasPtrn>()) want(alias->ptrn());
    if (auto tuple = ptrn->isa<TuplePtrn>())
        for (const auto& p : tuple->ptrns())
            want(p.get());
}

std::optional<Implicits::Solution> Implicits::solution(const Ptrn* ptrn) const {
    if (auto i = paths_.find(ptrn); i != paths_.end() && i->second) return Solution{i->second, {}};
    if (auto alias = ptrn->isa<AliasPtrn>()) return solution(alias->ptrn());
    auto tuple = ptrn->isa<TuplePtrn>();
    if (!tuple || tuple->num_ptrns() == 0) return {};
    if (tuple->num_ptrns() == 1) return solution(tuple->ptrn(0));
    auto res = Solution();
    for (const auto& p : tuple->ptrns()) {
        auto s = solution(p.get());
        if (!s) return {};
        res.elems.emplace_back(std::move(*s));
    }
    return res;
}

/// A path through an arity goes last, since it fails for a single lane and for several axes.
void Implicits::found(const Decl* decl, const Path& path) {
    auto i = paths_.find(decl);
    if (i == paths_.end()) return;
    if (!i->second || (i->second->has_arity() && !path.has_arity())) i->second = path;
}

void Implicits::visit(const Ptrn* ptrn, const Path& path) {
    if (auto id = ptrn->isa<IdPtrn>()) {
        if (id->type()) visit(id->type(), path);
    } else if (auto grp = ptrn->isa<GrpPtrn>()) {
        visit(grp->id(), path);
    } else if (auto alias = ptrn->isa<AliasPtrn>()) {
        visit(alias->ptrn(), path);
    } else if (auto tuple = ptrn->isa<TuplePtrn>()) {
        auto n = tuple->num_ptrns();
        for (size_t i = 0; i != n; ++i)
            visit(tuple->ptrn(i), n == 1 ? path : path + Step{Step::Component, 0, n, i});
    }
}

/// @p path is a type that @p expr describes.
void Implicits::visit(const Expr* expr, const Path& path) {
    if (auto id = expr->isa<PathExpr>()) {
        if (!id->decl()) return;
        auto res = path;
        for (auto& step : res.steps)
            if (step.op == Step::Lanes) step.op = Step::Lane; // the same in each lane
        found(id->decl(), res);
    } else if (auto extract = InfixExpr::isa_op(Tok::Tag::T_extract, expr)) {
        if (index_ && isa_decl(extract->rhs()) == index_ && isa_decl(extract->lhs()))
            found(isa_decl(extract->lhs()), path);
    } else if (auto sigma = expr->isa<SigmaExpr>()) {
        visit(sigma->ptrn(), path);
    } else if (auto arrow = InfixExpr::isa_op(Tok::Tag::T_arrow_r, expr)) {
        visit(arrow->lhs(), path + Step{Step::Dom});
        visit(arrow->rhs(), path + Step{Step::Codom});
    } else if (auto seq = expr->isa<SeqExpr>(); seq && !seq->is_pack()) {
        visit(seq->shape(), path + Step{Step::Arity});
        auto elem = InfixExpr::isa_op(Tok::Tag::T_extract, seq->body());
        if (!seq->index() || !seq->index()->dbg())
            visit(seq->body(), path + Step{Step::Elem});
        else if (elem && isa_decl(elem->lhs()) && isa_decl(elem->rhs()) == seq->index())
            found(isa_decl(elem->lhs()), path + Step{Step::Elems});
        else if (!bootstrap_ && !index_) {
            index_ = seq->index();
            visit(seq->body(), path + Step{Step::Lanes});
            index_ = nullptr;
        }
    } else if (expr->isa<AppExpr>()) {
        visit_app(expr, path);
    }
}

void Implicits::visit_app(const Expr* expr, const Path& path) {
    auto args = fe::Vector<const Expr*>();
    for (auto app = expr->isa<AppExpr>(); app; app = expr->isa<AppExpr>()) {
        args.emplace_back(app->arg());
        expr = app->callee();
    }
    if (auto prim = expr->isa<PrimaryExpr>(); prim && prim->tag() == Tok::Tag::K_Idx) {
        visit_arg(args.front(), path + Step{Step::Idx});
    } else if (auto axm = isa_decl(expr) ? isa_decl(expr)->isa<AxmDecl::Name>() : nullptr) {
        // A normalizer may turn the application into anything.
        auto [annex, sub] = axm->annex_sub();
        if (!annex || annex->normalizer) return;
        for (size_t i = 0; i != args.size(); ++i)
            visit_arg(args[i], path + Step{Step::Arg, annex->base() | sub, i});
    } else if (auto lam = isa_decl(expr) ? isa_decl(expr)->isa<LamDecl>() : nullptr;
               lam && lam->rec_sugar() && !bootstrap_) {
        for (size_t i = 0; i != args.size(); ++i)
            visit_arg(args[i], path + Step{Step::DeclArg, 0, i, 0, lam});
    }
}

/// As visit() but @p path is the value @p expr.
void Implicits::visit_arg(const Expr* expr, const Path& path) {
    if (auto tuple = expr->isa<TupleExpr>()) {
        auto n = tuple->elems().size();
        for (size_t i = 0; i != n; ++i)
            visit_arg(tuple->elem(i), n == 1 ? path : path + Step{Step::Proj, 0, n, i});
    } else {
        visit(expr, path);
    }
}

/*
 * solve
 */

/// `n` of `«n; T»`, which is `T` for a single lane.
/// Only without an enclosing array, as `«4; Nat»` is both `«4, 1; Nat»` and `«1, 4; Nat»`.
static const Def* arity(const Def* type, bool in_array) {
    bool is_single = !in_array && (type->isa<App>() || type->isa<Pi>() || type->isa<Nat>());
    return is_single ? type->world().lit_nat_1() : infer::arity(type);
}

const Def* Implicits::Path::eval(fe::View<Step> steps, const Def* res, bool in_array) {
    for (size_t i = 0; i != steps.size(); ++i) {
        if (!res) return nullptr;
        const auto& [op, flags, a, b, decl] = steps[i];

        auto type = res;
        switch (op) {
            case Step::Idx: res = infer::idx(res); break;
            case Step::Arg: res = infer::arg(res, flags_t(flags), a); break;
            case Step::Arity: res = ast::arity(res, in_array); break;
            case Step::Elem: res = infer::elem(res); break;
            case Step::Elems: res = infer::elems(res); break;
            case Step::Dom: res = infer::dom(res); break;
            case Step::Codom: res = infer::codom(res); break;
            case Step::Component: res = infer::component(res, a, b); break;
            case Step::Proj: res = infer::proj(res, a, b); break;
            case Step::DeclArg: res = infer::arg(res, decl->def(), a); break;
            case Step::Lane:
                if (auto sigma = res->isa_imm<Sigma>())
                    res = sigma->num_ops() != 0 ? sigma->op(0) : nullptr;
                else if (res->isa<Arr>())
                    res = infer::elem(res);
                break;
            case Step::Lanes: {
                auto rest  = steps.subspan(i + 1);
                auto arity = ast::arity(res, in_array);
                if (!arity) return nullptr;
                if (res->isa<Arr>()) {
                    auto elem = eval(rest, infer::elem(res), true);
                    return elem ? res->world().pack(arity, elem) : nullptr;
                }
                auto sigma = res->isa<Sigma>();
                if (!sigma) return eval(rest, res, in_array);
                auto ops = DefVec();
                for (auto op : sigma->ops())
                    if (auto lane = eval(rest, op, true))
                        ops.emplace_back(lane);
                    else
                        return nullptr;
                return res->world().tuple(ops);
            }
        }
        in_array |= (op == Step::Elem || op == Step::Lane) && (type->isa<Arr>() || type->isa<Sigma>());
    }
    return res;
}

const Def* Implicits::Solution::eval(Defs args) const {
    if (path) return path->eval(args);
    auto ops = DefVec();
    for (const auto& elem : elems)
        if (auto op = elem.eval(args))
            ops.emplace_back(op);
        else
            return nullptr;
    return ops.front()->world().tuple(ops);
}

/*
 * stream
 */

std::string Implicits::Path::str() const {
    auto res = std::format("infer::type(a[{}])", arg);
    for (const auto& [op, flags, a, b, _] : steps) {
        switch (op) {
            case Step::Idx: res = std::format("infer::idx({})", res); break;
            case Step::Arg: res = std::format("infer::arg({}, {:#x}_u128, {})", res, flags, a); break;
            case Step::Arity: res = std::format("infer::arity({})", res); break;
            case Step::Elem: res = std::format("infer::elem({})", res); break;
            case Step::Elems: res = std::format("infer::elems({})", res); break;
            case Step::Dom: res = std::format("infer::dom({})", res); break;
            case Step::Codom: res = std::format("infer::codom({})", res); break;
            case Step::Component: res = std::format("infer::component({}, {}, {})", res, a, b); break;
            case Step::Proj: res = std::format("infer::proj({}, {}, {})", res, a, b); break;
            default: std::unreachable();
        }
    }
    return res;
}

std::string Implicits::Solution::str() const {
    if (path) return path->str();
    auto res = "infer::tuple({"s;
    for (auto sep = ""; const auto& elem : elems)
        res += std::exchange(sep, ", ") + elem.str();
    return res + "})";
}

size_t Implicits::Solution::num_args() const {
    auto res = path ? path->arg + 1 : 0;
    for (const auto& elem : elems)
        res = std::max(res, elem.num_args());
    return res;
}

void Implicits::stream(std::ostream& os, std::string_view id) const {
    size_t max_args = 0, num_implicits = 0;
    for (size_t i = 0; i != num_groups(); ++i)
        if (is_implicit(i)) {
            if (!solutions_[i]) return;
            max_args = std::max(max_args, num_args(i));
            ++num_implicits;
        }
    if (num_implicits == 0) return;

    std::println(os, "template<> struct Implicits<{}> {{", id);
    std::println(os, "    static constexpr size_t Num_Args = {}, Num_Implicits = {};", max_args, num_implicits);
    std::print(os, "    static constexpr std::array<bool, {}> Groups = {{", num_groups());
    for (size_t i = 0; i != num_groups(); ++i)
        std::print(os, "{}{}", i == 0 ? "" : ", ", is_implicit(i));
    std::println(os, "}};");
    std::println(os, "    static bool solve(const Def* const* a, const Def** i) {{");
    std::print(os, "        return ");
    for (size_t i = 0; const auto& solution : solutions_)
        if (solution) {
            std::print(os, "{}(i[{}] = {})", i == 0 ? "" : " && ", i, solution->str());
            ++i;
        }
    std::println(os, ";\n    }}\n}};");
}

} // namespace mim::ast
