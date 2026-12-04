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

    /// Takes a pattern apart only if no other pattern can be bound or built instead.
    /// So each binding may determine a pattern before it is taken apart, which normalization may have reshaped.
    bool match(const Def* ptrn, const Def* term) {
        push(ptrn, term);
        while (!todo_.empty()) {
            auto i = std::ranges::find_if(todo_, [this](const auto& task) { return safe(task.first); });
            if (i == todo_.end()) i = todo_.begin();
            auto [p, t] = *i;
            todo_.erase(i);
            if (!step(p, t)) return false;
        }
        return true;
    }

    /// The value of the meta variable @p var; a tuple Var may be bound by its projections only.
    const Def* value(const Def* var) {
        if (auto val = bound(var)) return val;
        auto n = Lit::isa(var->arity());
        if (!n || *n < 2) return nullptr;
        auto elems = DefVec(size_t(*n));
        for (size_t i = 0; i != *n; ++i)
            if (elems[i] = value(var->proj(*n, i)); !elems[i]) return nullptr;
        return world_.tuple(elems);
    }

private:
    void push(const Def* ptrn, const Def* term) { todo_.emplace_back(ptrn->zonk(), term); }

    bool safe(const Def* ptrn) { return is_meta(ptrn) || determined(ptrn); }

    bool step(const Def* ptrn, const Def* term) {
        if (ptrn == term) return true;
        if (is_meta(ptrn)) {
            if (auto val = bound(ptrn)) return val == term;
            binds_[ptrn] = term;
            // At once if possible, so the meta variable is not built into another pattern before its type is checked.
            auto type = ptrn->type()->zonk();
            if (safe(type)) return step(type, term->type());
            push(type, term->type());
            return true;
        }
        // Hash-consing makes a pattern without Var%s match only itself.
        if (ptrn->local_vars().empty()) return false;
        if (determined(ptrn)) return Instantiator(*this).rewrite(ptrn) == term;

        // η: a tuple pattern matches any term of its arity by its projections, whose types determine its type.
        if (auto tuple = ptrn->isa<Tuple>()) {
            auto n = tuple->num_ops();
            if (Lit::isa(term->arity()) != n) return false;
            for (size_t i = 0; i != n; ++i)
                push(tuple->op(i), term->proj(n, i));
            return true;
        }

        // Only the same node can match, and a Var or an Axm only itself.
        if (ptrn->isa_mut() || ptrn->isa<Var>() || ptrn->isa<Axm>() || ptrn->node() != term->node()
            || ptrn->flags() != term->flags() || ptrn->num_ops() != term->num_ops())
            return false;
        if (auto app = ptrn->isa<App>()) {
            push(app->arg(), term->as<App>()->arg());
            push(app->callee(), term->as<App>()->callee());
        } else {
            for (size_t i = 0, e = ptrn->num_ops(); i != e; ++i)
                push(ptrn->op(i), term->op(i));
        }
        // The type of an App or Extract follows from its ops.
        if (!ptrn->isa<App>() && !ptrn->isa<Extract>() && ptrn->type() && term->type())
            push(ptrn->type(), term->type());
        return true;
    }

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
    fe::Vector<std::pair<const Def*, const Def*>> todo_;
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
