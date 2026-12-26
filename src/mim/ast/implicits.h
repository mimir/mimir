#pragma once

#include "mim/infer.h"

#include "mim/ast/ast.h"

namespace mim::ast {

/// Finds a path through the types of the explicit arguments of an axiom or a function to each of its implicit ones.
/// Bootstrapping streams the paths as C++, whereas the Emitter takes them right away.
class Implicits {
public:
    /// For @p axm; stream() only knows the paths of mim::infer, so @p bootstrap leaves out all others.
    Implicits(const AxmDecl* axm, bool bootstrap);
    explicit Implicits(const LamDecl*);

    /// Streams the specialization of mim::Implicits for the annex enum @p id, if all implicit arguments have a path.
    void stream(std::ostream&, std::string_view id) const;

    size_t num_groups() const { return groups_.size(); }
    bool is_implicit(size_t group) const { return groups_[group].is_implicit(); }
    /// The number of explicit arguments that solve() reads for @p group, or 0 if it has no path.
    size_t num_args(size_t group) const { return solutions_[group] ? solutions_[group]->num_args() : 0; }
    /// The implicit argument @p group for the explicit @p args, or `nullptr` if its path does not match.
    const Def* solve(size_t group, Defs args) const { return solutions_[group]->eval(args); }

private:
    /// One accessor of mim::infer, or one of those that only eval() knows.
    struct Step {
        enum Op {
            Idx,
            Arg,
            Arity,
            Elem,
            Elems,
            Dom,
            Codom,
            Component,
            Proj,
            DeclArg, ///< As `Arg` but of the type constructor `decl`.
            Lane,    ///< The type of the first lane.
            Lanes,   ///< Takes the remaining steps for each lane and yields the tuple of their results.
        } op;
        fe::UInt128 flags = 0; // a native u128 would align a Step to 16, which fe::Vector cannot hold on wasm32
        size_t a = 0, b = 0;
        const Decl* decl = nullptr;
    };

    /// `steps` from the type of the explicit argument `arg`.
    struct Path {
        size_t arg;
        fe::Vector<Step> steps;

        Path operator+(Step step) const {
            auto res = *this;
            res.steps.emplace_back(step);
            return res;
        }
        bool has_arity() const {
            return std::ranges::any_of(steps, [](const auto& s) { return s.op == Step::Arity; });
        }
        const Def* eval(Defs args) const { return eval(steps, infer::type(args[arg]->zonk())); }
        static const Def* eval(fe::View<Step> steps, const Def*, bool in_array = false);
        std::string str() const;
    };

    /// A Path or, if there is none, the tuple of `elems`.
    struct Solution {
        std::optional<Path> path;
        std::vector<Solution> elems;

        const Def* eval(Defs args) const;
        std::string str() const;
        size_t num_args() const;
    };

    struct Group {
        const Ptrn* ptrn;
        const Expr* expr;

        bool is_implicit() const { return ptrn && ptrn->is_implicit(); }
    };

    void search();
    void want(const Ptrn*);
    std::optional<Solution> solution(const Ptrn*) const;
    void found(const Decl*, const Path&);
    void visit(const Ptrn*, const Path&);
    void visit(const Expr*, const Path&);
    void visit_app(const AppExpr*, const Path&);
    void visit_arg(const Expr*, const Path&);

    fe::Vector<Group> groups_;
    ankerl::unordered_dense::map<const Decl*, std::optional<Path>> paths_;
    std::vector<std::optional<Solution>> solutions_; ///< One per Group.
    const Decl* index_ = nullptr;                    ///< Of the `«i: n; T»` whose Step::Lanes is on the current path.
    bool bootstrap_    = false;
};

} // namespace mim::ast
