#include "mim/rule.h"

#include "mim/rewrite.h"
#include "mim/world.h"

namespace mim {

namespace {

/// Matches a pattern against a term; the pattern's meta variables are the Var of its Rule.
class Matcher {
public:
    Matcher(World& world, const Var* meta)
        : world_(world)
        , meta_(meta) {}

    bool match(const Def* ptrn, const Def* term) {
        ptrn = ptrn->zonk();
        if (ptrn == term) return true;
        if (is_meta(ptrn)) {
            if (auto val = bound(ptrn)) return val == term;
            binds_[ptrn] = term;
            return match(ptrn->type(), term->type());
        }
        // Hash-consing makes a pattern without Var%s match only itself.
        if (ptrn->local_vars().empty()) return false;
        // Once its meta variables are bound, a pattern is a term like any other, which may normalize to another shape.
        if (determined(ptrn)) return Instantiator(*this).rewrite(ptrn) == term;

        // η: a tuple pattern matches any term of its type by its projections.
        if (auto tuple = ptrn->isa<Tuple>(); tuple && !term->isa<Tuple>()) {
            auto n = tuple->num_ops();
            if (Lit::isa(term->arity()) != n) return false;
            for (size_t i = 0; i != n; ++i)
                if (!match(tuple->op(i), term->proj(n, i))) return false;
            return match(ptrn->type(), term->type());
        }

        // Only the same node can match, and a Var or an Axm only itself.
        if (ptrn->isa_mut() || ptrn->isa<Var>() || ptrn->isa<Axm>() || ptrn->node() != term->node()
            || ptrn->flags() != term->flags() || ptrn->num_ops() != term->num_ops())
            return false;
        // Ops bind meta variables before the type, and an App's arg before its callee, whose implicit arguments it
        // determines.
        if (auto app = ptrn->isa<App>()) {
            if (!match(app->arg(), term->as<App>()->arg()) || !match(app->callee(), term->as<App>()->callee()))
                return false;
        } else {
            for (size_t i = 0, e = ptrn->num_ops(); i != e; ++i)
                if (!match(ptrn->op(i), term->op(i))) return false;
        }
        return !ptrn->type() || !term->type() || match(ptrn->type(), term->type());
    }

    /// The value of the meta variable @p var; a tuple Var may be bound by its projections only.
    const Def* value(const Def* var) {
        if (auto val = bound(var)) return val;
        auto n = Lit::isa(var->arity());
        if (!n || *n < 2) return nullptr;
        auto elems = DefVec(*n);
        for (size_t i = 0; i != *n; ++i)
            if (elems[i] = value(var->proj(*n, i)); !elems[i]) return nullptr;
        return world_.tuple(elems);
    }

private:
    /// Substitutes the values of the meta variables of a determined pattern.
    class Instantiator : public Rewriter {
    public:
        Instantiator(Matcher& matcher)
            : Rewriter(matcher.world_)
            , matcher_(matcher) {}

        const Def* rewrite(const Def* def) final {
            if (!def->local_vars().contains(matcher_.meta_)) return def;
            if (matcher_.is_meta(def)) return matcher_.value(def);
            return Rewriter::rewrite(def);
        }

    private:
        Matcher& matcher_;
    };

    /// Whether all meta variables in @p ptrn are bound.
    bool determined(const Def* ptrn) {
        if (!ptrn->local_vars().contains(meta_)) return true;
        if (is_meta(ptrn)) return value(ptrn);
        return (!ptrn->type() || determined(ptrn->type()))
            && std::ranges::all_of(ptrn->ops(), [this](const Def* op) { return determined(op); });
    }

    bool is_meta(const Def* def) const {
        if (auto var = def->isa<Var>()) return var == meta_;
        if (auto ex = def->isa<Extract>(); ex && Lit::isa(ex->index())) return is_meta(ex->tuple());
        return false;
    }

    const Def* bound(const Def* meta) {
        if (auto val = fe::lookup(binds_, meta)) return val;
        if (auto ex = meta->isa<Extract>())
            if (auto tuple = bound(ex->tuple())) return binds_[meta] = world_.extract(tuple, ex->index());
        return nullptr;
    }

    World& world_;
    const Var* meta_;
    Def2Def binds_;
};

} // namespace

const Def* Rule::fire(const Def* arg) const {
    if (isa_mut() && !is_set()) return nullptr;
    auto& w  = world();
    auto var = has_var();
    if (!var) return lhs() == arg && guard() == w.lit_tt() ? rhs() : nullptr;

    auto matcher = Matcher(w, var);
    if (!matcher.match(lhs(), arg)) return nullptr;
    auto val = matcher.value(var);
    if (!val) return nullptr;

    auto ops = reduce(val);
    return ops[1] == w.lit_tt() ? ops[2] : nullptr;
}

} // namespace mim
