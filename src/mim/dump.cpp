#include <fstream>
#include <ostream>
#include <ranges>
#include <vector>

#include <fe/assert.h>
#include <fe/restore.h>

#include "mim/driver.h"
#include "mim/use.h"

#include "mim/ast/lexer.h"
#include "mim/ast/tok.h"

using namespace std::literals;

namespace mim {

namespace {

using Dump = Def::Dump;
using ast::Assoc;
using ast::Prec;

/// An expression and the precedence of its outermost operator.
struct Text {
    Prec prec = Prec::Lit;
    std::string str;
};

/// Spelling an operand picks names, so its order matters - and only braces evaluate from left to right.
std::string cat(std::initializer_list<std::string> strs) {
    auto res = std::string();
    for (const auto& str : strs)
        res += str;
    return res;
}

std::string indent(std::string_view text) {
    auto res = std::string();
    for (auto line : text | std::views::split('\n')) {
        if (!res.empty()) res += '\n';
        if (!line.empty()) res += "    " + std::string(std::string_view(line));
    }
    return res;
}

/// What a pattern binds: `x: T` - or `(a: A, b: B) as x`, if something mentions a component.
/// It does not rely on Extract%s, as a frozen World may lack them.
struct Bndr {
    explicit Bndr(const Def* type)
        : type(type) {}

    void split() {
        if (!subs.empty() || !type) return;
        if (type->isa<Sigma>())
            subs.assign_range(type->ops() | std::views::transform([](auto op) { return Bndr(op); }));
        else if (auto arr = type->isa_imm<Arr>(); arr && arr->shape().is_dim() && arr->num_tprojs() > 1)
            subs.assign(arr->num_tprojs(), Bndr(arr->body()));
    }

    Bndr* sub(nat_t i) {
        split();
        return i < subs.size() ? &subs[size_t(i)] : nullptr;
    }

    bool has_parts() const { return std::ranges::any_of(subs, &Bndr::is_used); }
    bool is_used() const { return !name.empty() || has_parts(); }

    const Def* type;        ///< `nullptr`, if only the whole has a name.
    std::string name;       ///< Empty, unless something mentions the whole.
    std::vector<Bndr> subs; ///< fe::Vector needs a complete type.
    bool is_tuple = false;  ///< The surface syntax cannot name the whole, so this is spelled `(a, b)`.
};

/// The Var%s a binder brings into scope and - if it is a block - the declarations of what depends on them.
struct Scope {
    using Bndrs = fe::Vector<std::pair<const Var*, Bndr*>>;

    Scope(Scope*& curr, Bndrs bndrs = {}, bool is_block = false)
        : curr(curr)
        , parent(std::exchange(curr, this))
        , bndrs(std::move(bndrs))
        , is_block(is_block) {}
    Scope(const Scope&) = delete;
    ~Scope() { curr = parent; }

    /// Blank lines set an @p item of several lines apart.
    void add(const std::string& item) {
        auto multi = item.contains('\n');
        if (!text.empty() && (multi || prev_multi)) text += '\n';
        text += item + '\n';
        prev_multi = multi;
    }

    struct Decl {
        size_t index;
        const Def* def;
        std::string text;
    };

    Scope*& curr;
    Scope* parent;
    Bndrs bndrs;
    bool is_block;
    std::string mod; ///< `<file>.<mod>.`, if this is the block of a `mod`.
    std::string text;
    bool prev_multi = false;
    size_t used     = 0; ///< Dumper::clock_ of the last mention of anything this Scope binds or declares.

    /// @name Tarjan's algorithm
    ///@{
    DefMap<size_t> indices;  ///< `0`, once the declaration is part of Scope::text.
    std::vector<Decl> group; ///< Declarations that wait for one they need, which needs them in turn.
    size_t num = 0;
    size_t low = 0;
    ///@}
};

/// Each curried argument of an instance of a generic Nom and whether its Pi is implicit.
/// It is either the whole argument or its components.
using Args = fe::Vector<std::pair<DefVec, bool>>;

/// Recovers the Args of an instance of a generic Nom, which may live in Driver::library.
/// Both share their Nom::key, so all they differ in is what the parameters stand for.
class Instantiation {
public:
    static std::optional<Args> args(Lam* generic, const Nom* inst) {
        auto self = Instantiation();
        auto body = static_cast<const Def*>(generic);
        for (; auto lam = body->isa_mut<Lam>(); body = lam->body())
            self.vars_.emplace(lam->has_var());
        if (inst == body || !self.match(body->as<Nom>()->op(), inst->op())) return {};

        auto res = Args();
        for (auto lam = generic; lam; lam = lam->body()->isa_mut<Lam>()) {
            auto comps = DefVec();
            if (auto var = lam->has_var(); !var)
                return {};
            else if (auto whole = fe::lookup(self.subst_, var))
                comps.emplace_back(whole);
            else
                for (size_t i = 0, n = var->num_projs(); i != n; ++i)
                    comps.emplace_back(fe::lookup(self.subst_, var->proj(n, i)));
            if (std::ranges::contains(comps, nullptr)) return {};
            res.emplace_back(std::move(comps), lam->type()->is_implicit());
        }
        return res;
    }

private:
    bool match(const Def* g, const Def* i) {
        if (!g || !i || g->is_closed()) return true;
        if (auto [j, ins] = subst_.emplace(g, i); !ins) return j->second == i;
        auto ex = g->isa<Extract>();
        if (vars_.contains(ex && ex->index()->isa<Lit>() ? ex->tuple() : g)) return true;

        // World::arr may have fused what the parameters stand for, but there is nothing left to learn.
        auto is_known = [this](const Def* def) { return def->is_closed() || subst_.contains(def); };
        if (g->isa<Arr>() && std::ranges::all_of(g->ops(), is_known)) return true;

        auto seq = g->isa<Prod>() ? i->isa_imm<Seq>() : nullptr; // all components are equal
        if (seq ? !seq->shape().is_dim() : g->node() != i->node() || g->num_ops() != i->num_ops()) return false;
        for (size_t k = 0, n = g->num_ops(); k != n; ++k)
            if (!match(g->op(k), seq ? seq->body() : i->op(k))) return false;
        return match(g->type(), i->type());
    }

    DefSet vars_;
    Def2Def subst_;
};

/// Spells Def%s in Mim's surface syntax.
///
/// A Def is spelled out wherever it occurs, unless it needs a declaration, which its first mention adds to a block.
/// A declaration only joins its block when it is complete, so whatever it needs already precedes it.
/// A binder is spelled *after* everything in its scope: only then its used names are known.
class Dumper {
public:
    Dumper(World& world, Dump mode, UseMap uses = {})
        : world_(world)
        , mode_(mode)
        , uses_(std::move(uses)) {}

    /// The name of the file a World is dumped to - and hence the module its own annexes live in.
    static std::string file_stem(World& world) { return (world.name() ? world.name() : world.sym("_default")).str(); }

    /// Spells @p def as an operand of an operator with precedence @p prec.
    std::string op(const Def* def, Prec prec = Prec::Bot, bool is_left = false) {
        return parens(text(def), prec, is_left);
    }

    /// Def::unique_name - or a plain name while a World is dumped or a diagnostic is formatted.
    std::string name(const Def* def) {
        if (def->is_external() || (def->isa<Lam>() && !def->is_set())) return def->sym().str();
        if (is_annex(def)) return annex_name(def->sym());
        if (auto name = fe::lookup(names_, def)) return *name;
        return names_[def] = pick(def);
    }

    /// @p def and whatever Dumper::mode_ reaches from it.
    std::string dump(const Def* def) {
        root_ = def;
        if (has_decl(def))
            text(def);
        else
            top_.add(tail(def));
        return std::move(top_.text);
    }

    /// The whole World such that it reads back.
    std::string dump() {
        is_plain_    = true;
        auto imports = this->imports();
        taken_.emplace("return");
        for (auto mut : world_.externals().muts())
            taken_.emplace(mut->sym().str());
        find_generics();
        declare_annexes();
        for (auto mut : world_.externals().muts())
            text(mut);
        return imports + (imports.empty() || top_.text.empty() ? "" : "\n") + top_.text;
    }

private:
    /// @name Names
    ///@{
    std::string pick(const Def* def) {
        auto sym = def ? def->sym() : Sym();
        if (sym == '_') sym = {};
        if (def && !is_plain_)
            return sym && world_.driver().claim_name(sym, def->gid()) ? sym.str() : def->unique_name();

        // A numbered variant of an identifier is an identifier and never a keyword.
        auto base = "_"s;
        if (sym && ast::Lexer::is_id(sym.view())) {
            if (!world_.driver().keys().find(sym) && taken_.emplace(sym.str()).second) return sym.str();
            base = sym.str() + "_";
        }
        for (auto& i = counters_[base];;)
            if (auto name = std::format("{}{}", base, ++i); taken_.emplace(name).second) return name;
    }

    std::string name(Bndr& bndr, const Def* def) {
        if (bndr.is_tuple) {
            auto res = std::string();
            for (size_t i = 0, n = bndr.subs.size(); i != n; ++i)
                res += (i ? ", " : "") + name(bndr.subs[i], def ? def->proj(n, i) : nullptr);
            return "(" + res + ")";
        }
        if (bndr.name.empty()) bndr.name = pick(def);
        return bndr.name;
    }

    /// The Bndr of @p def, if it is a Var in scope or a component thereof.
    Bndr* bndr(const Def* def) {
        if (def->isa<Var>())
            for (auto scope = curr_; scope; scope = scope->parent)
                for (auto [var, bndr] : scope->bndrs)
                    if (var == def) return mark(*scope), bndr;
        if (auto ex = def->isa<Extract>())
            if (auto i = Lit::isa(ex->index()))
                if (auto b = bndr(ex->tuple())) return b->sub(*i);
        return nullptr;
    }

    /// An `anx nom` carries its qualified `<file>.<name>` sym, which no identifier can spell; see Annexes::attach.
    static bool is_annex(const Def* def) {
        return def->isa<Axm>() || (def->isa<Nom>() && def->sym().view().contains('.'));
    }

    /// Is @p def an annex of the dumped file itself, which only exists if the dump declares it?
    bool is_own(const Def* def) const {
        return !self_.empty() && is_annex(def) && def->sym().view().starts_with(self_);
    }

    /// Within its own file, an annex drops the `<file>.` - and within its `mod` the `<mod>.` - prefix.
    std::string annex_name(Sym sym) const {
        auto prefix = sym.view().starts_with(self_) ? self_.size() : 0;
        for (auto scope = curr_; scope; scope = scope->parent)
            if (sym.view().starts_with(scope->mod)) prefix = std::max(prefix, scope->mod.size());
        return std::string(sym.view().substr(prefix));
    }
    ///@}

    /// @name Declarations
    ///@{
    bool has_decl(const Def* def) {
        if (auto mut = def->isa_mut()) {
            if (mut->isa<Hole>() || mut->isa<Rule>()) return false;
            if (mut->isa<Lam>() || mut->is_external() || (mut->sym() && mut->sym() != '_')) return true;
            return open_.contains(mut);
        }
        return is_annex(def) ? is_own(def) : def->isa<Nom>() && !instance(def->as<Nom>());
    }

    bool has_let(const Def* def) const {
        auto app = def->isa<App>();
        if (!app || app->type()->isa<Pi>() || app->type()->isa<Type>()) return false;
        return (!app->callee()->isa<Axm>() || app->callee_type()->num_doms() > 1) && !app->is_closed();
    }

    /// The innermost Scope that binds a free Var of @p def - or the top level.
    Scope& owner(const Def* def) const {
        auto scope = curr_;
        for (; scope->parent; scope = scope->parent) {
            if (!scope->mod.empty() && is_own(def) && def->sym().view().starts_with(scope->mod)) break;
            if (std::ranges::any_of(scope->bndrs, [def](auto b) { return b.first && def->has_free_var(b.first); }))
                break;
        }
        return *scope;
    }

    void mark(Scope& scope) { scope.used = ++clock_; }

    /// Declares @p def in its Scope; yields how to spell it instead, if this is no block.
    /// Declarations that need each other form a strongly connected component, i.e. a `mutual` group.
    std::string declare(const Def* def) {
        if (def->is_external() && srcs_.contains(def->loc().src)) return {};
        auto& scope = owner(def);
        if (mode_ == Dump::Scope && !scope.parent && !is_root(def)) return {};

        auto [i, ins] = scope.indices.emplace(def, scope.num + 1);
        if (!ins && i->second != 0) {
            // Whoever mentions a pending declaration has to stay within the one that is being spelled.
            auto inner = curr_;
            while (inner->parent != &scope)
                inner = inner->parent;
            mark(*inner);
            scope.low = std::min(scope.low, i->second);
            return {};
        }
        mark(scope);
        if (!ins) return {};

        auto index = ++scope.num;
        auto low   = std::exchange(scope.low, index);
        auto size  = scope.group.size();
        auto _     = fe::Restore(curr_, &scope);
        auto text  = decl(def);

        if (!scope.is_block) {
            scope.indices.erase(def);
            scope.low = std::min(low, scope.low);
            return cat({text, " ", name(def)});
        }

        scope.group.emplace_back(index, def, std::move(text));
        if (scope.low == index) {
            auto group = std::span(scope.group).subspan(size);
            std::ranges::sort(group, {}, &Scope::Decl::index);
            if (group.size() == 1) {
                scope.add(group.front().text);
            } else {
                auto mutual = Scope(curr_);
                for (const auto& decl : group)
                    mutual.add(decl.text);
                scope.add(cat({"mutual\n", indent(mutual.text), "end"}));
            }
            for (const auto& decl : group)
                scope.indices[decl.def] = 0;
            scope.group.resize(size);
        }
        scope.low = std::min(low, scope.low);
        return {};
    }

    Scope* find(const Def* let) const {
        auto scope = curr_;
        while (scope && !scope->indices.contains(let))
            scope = scope->parent;
        return scope;
    }

    /// Declares @p def in the outermost block that still sees all it mentions - or spells it, if there is none.
    Text let(const Def* def) {
        if (auto scope = find(def)) return mark(*scope), Text{Prec::Lit, name(def)};

        auto start = clock_;
        auto text  = spell(def);
        auto type  = world_.flags().mim_typed_let ? ": " + op(def->type()) : "";
        auto block = static_cast<Scope*>(nullptr);
        for (auto scope = curr_; scope; scope = scope->parent) {
            if (scope->is_block) block = scope;
            if (scope->used > start) break;
        }
        if (!block) return text;

        block->add(cat({"let ", name(def), type, " = ", text.str, ";"}));
        block->indices[def] = 0;
        mark(*block);
        return {Prec::Lit, name(def)};
    }

    /// Declares all that @p def needs bottom-up: following a long chain of `let`s on demand exhausts the stack.
    void prepare(const Def* def) {
        auto seen = DefSet();
        for (auto todo = DefVec{def}; !todo.empty();) {
            auto curr = todo.back();
            if (!seen.emplace(curr).second) {
                todo.pop_back();
                if (curr != def && (has_let(curr) || has_decl(curr))) text(curr);
            } else if (curr->isa_imm() && !curr->isa<Nom>()) {
                for (auto op : curr->ops() | std::views::reverse) {
                    if (!op || seen.contains(op) || (has_let(op) && find(op))) continue;
                    if (curr->isa<Match>() && op->isa_mut()) continue; // spelled in place
                    todo.emplace_back(op);
                }
            }
        }
    }

    bool is_root(const Def* def) const {
        return def == root_ || (def->isa_mut() && root_->local_muts().contains(def->as_mut()));
    }

    std::string decl(const Def* def) {
        if (auto l = def->isa_mut<Lam>()) return lam(l);
        auto scope = Scope(curr_);

        if (auto axm = def->isa<Axm>()) {
            auto res           = cat({"axm ", name(axm), ": ", op(axm->type())});
            auto [curry, trip] = Axm::infer_curry_and_trip(axm->type());
            if (axm->curry() != curry || axm->trip() != trip) res += std::format(", {}", axm->curry());
            if (axm->trip() != trip) res += std::format(", {}", axm->trip());
            return res + ";";
        }
        if (auto nom = def->isa<Nom>()) {
            auto body = op(nom->op());
            return cat({is_annex(nom) ? "anx nom " : "nom ", name(nom), " = ", body, ";"});
        }
        // Nothing declares a mutable that was never set, so leave a trace instead of an unreadable dump.
        if (!def->is_set()) return cat({"// `", name(def), ": ", op(def->type()), "` is unset"});
        auto body = spell(def).str;
        return cat({world_.is_recursive(def->as_mut()) == true ? "rec " : "let ", name(def), " = ", body, ";"});
    }

    /// `lam f (a: A) (b: B): C = …` folds the curried Lam%s nothing else refers to.
    std::string lam(Lam* lam) {
        auto last  = lam;
        auto bndrs = std::vector<Bndr>{Bndr(lam->dom())};
        auto chain = fe::Vector<Lam*>{lam};
        // A filter ends the chain, as `(a)@(f) (b)` re-reads as the application `f (b)`.
        while (last->is_set() && last->filter() == world_.lit_tt()) {
            auto next = last->body()->isa_mut<Lam>();
            if (!next || !next->is_set() || next->is_external() || uses_.num_uses(next) != 1) break;
            chain.emplace_back(last = next);
            bndrs.emplace_back(next->dom());
        }

        auto cn  = Lam::isa_cn(last) != nullptr;
        auto fun = cn && is_fun(last, bndrs.back());
        auto con = cn && !fun;
        if (fun) bndrs.back().is_tuple = true, bndrs.back().subs.back().name = "return";

        auto vars = Scope::Bndrs();
        for (size_t i = 0, n = chain.size(); i != n; ++i) {
            vars.emplace_back(chain[i]->has_var(), &bndrs[i]);
            vars.emplace_back(chain[i]->type()->has_var(), &bndrs[i]);
            vars.emplace_back(chain[i]->dom()->has_var(), &bndrs[i]);
        }

        auto body = std::string();
        if (last->is_set()) {
            auto scope = Scope(curr_, vars, true);
            scope.add(tail(last->body()) + ";");
            body = " =\n" + indent(scope.text);
            body.pop_back();
        }

        auto head = std::string();
        {
            auto scope = Scope(curr_, vars);
            if (last->is_set() && last->filter() != (cn ? world_.lit_ff() : world_.lit_tt()))
                head = "@(" + tail(last->filter()) + ")";
            if (!con) head += ": " + op(fun ? last->ret_dom() : last->codom());
            for (size_t i = chain.size(); i-- != 0;) {
                auto& b = fun && chain[i] == last ? bndrs[i].subs.front() : bndrs[i];
                head    = cat({" ", dom(b, chain[i]->type()->is_implicit(), !last->is_set()), head});
            }
        }

        return cat({lam->is_external() || !lam->is_set() ? "extern " : "",
                    fun   ? "fun "
                    : con ? "con "
                          : "lam ",
                    name(lam), head, body.empty() ? ";" : body});
    }

    /// `fun f (params): R` has the domain `[params, Cn R]` and binds `return`.
    /// This must not hide the `return` of an enclosing `fun` that @p lam uses.
    bool is_fun(const Lam* lam, Bndr& bndr) const {
        bndr.split();
        if (bndr.subs.size() != 2 || !Pi::isa_basicblock(bndr.subs.back().type)) return false;
        for (auto scope = curr_; scope; scope = scope->parent)
            for (auto [var, b] : scope->bndrs)
                if (var && b->is_tuple && b->subs.back().name == "return" && lam->has_free_var(var)) return false;
        return true;
    }

    /// Spells @p def as the tail of the current Scope: there is no point in a `let` for it.
    std::string tail(const Def* def, Prec prec = Prec::Bot) {
        if (curr_->is_block) prepare(def);
        return parens(has_let(def) ? spell(def) : text(def), prec, false);
    }
    ///@}

    /// @name Patterns
    /// Everything that may mention a Bndr has to be spelled before; a component may only mention the ones before it.
    ///@{
    std::string dom(Bndr& bndr, bool is_implicit, bool is_type) {
        auto l = is_implicit ? "{" : is_type ? "[" : "(";
        auto r = is_implicit ? "}" : is_type ? "]" : ")";
        if (bndr.name.empty() && !has_decl(bndr.type)) bndr.split();
        auto is_unit = bndr.type == world_.sigma();
        if (is_unit || bndr.has_parts() || (bndr.name.empty() && !bndr.subs.empty())) return parts(bndr, l, r, is_type);
        return cat({l, ptrn(bndr, is_type), r});
    }

    std::string ptrn(Bndr& bndr, bool is_type) {
        if (bndr.has_parts()) return is_type ? parts(bndr, "[", "]", is_type) : parts(bndr, "(", ")", is_type);
        auto type = op(bndr.type);
        return bndr.name.empty() ? (is_type ? "" : "_: ") + type : cat({bndr.name, ": ", type});
    }

    std::string parts(Bndr& bndr, const char* l, const char* r, bool is_type) {
        auto [_, var] = bndr.type->isa_binder<Sigma>();
        auto scope    = Scope(curr_, {{var, &bndr}});
        auto res      = std::string();
        for (auto sep = ""; auto& sub : bndr.subs | std::views::reverse) {
            res = cat({ptrn(sub, is_type), sep, res});
            sep = ", ";
        }
        return cat({l, res, r, bndr.name.empty() ? "" : " as " + bndr.name});
    }
    ///@}

    /// @name Expressions
    ///@{
    static std::string parens(Text text, Prec prec, bool is_left) {
        auto assoc = is_left ? Assoc::R : Assoc::L;
        if (text.prec < prec || (text.prec == prec && prec_assoc(prec) == assoc)) return "(" + text.str + ")";
        return std::move(text.str);
    }

    const char* tok(const char* utf8, const char* ascii) const { return world_.flags().ascii ? ascii : utf8; }

    Text infix(const Def* l, const char* tok, const Def* r, Prec prec) {
        auto lhs = op(l, prec, true);
        return {prec, cat({lhs, tok, op(r, prec)})};
    }

    std::string ops(const auto& range, const char* sep = ", ", Prec prec = Prec::Bot) {
        auto res = std::string();
        for (auto s = ""; auto def : range) {
            res += s + op(def, prec);
            s = sep;
        }
        return res;
    }

    /// Spells @p def wherever it occurs: by name, if it has a declaration, and with all of its operands otherwise.
    Text text(const Def* def) {
        if (!def) return {Prec::Lit, "<nullptr>"};
        if (auto b = bndr(def)) return {Prec::Lit, name(*b, def)};
        if (auto is_let = has_let(def); is_let || has_decl(def)) {
            if (mode_ == Dump::Expr) return {Prec::Lit, name(def)};
            if (is_let) return let(def);
            auto res = declare(def);
            return res.empty() ? Text{Prec::Lit, name(def)} : Text{Prec::Bot, res};
        }
        auto mut = def->isa_mut();
        if (mut) open_.emplace(mut);
        auto res = spell(def);
        if (mut) open_.erase(mut);
        return res;
    }

    /// Spells @p def with all of its operands.
    Text spell(const Def* def) {
        if (def->isa_mut() && !def->is_set() && !def->isa<Hole>()) return {Prec::Lit, "unset"};

        switch (def->node()) {
            case Node::Nat:
            case Node::Idx:
            case Node::Level: return {Prec::Lit, std::string(def->node_name())};
            case Node::Axm:
            case Node::Var: return {Prec::Lit, name(def)};
            case Node::Nom: return nom(def->as<Nom>());
            case Node::Lit: return lit(def->as<Lit>());
            case Node::Type: return type(def->as<Type>());
            case Node::Pi: return pi(def->as<Pi>());
            case Node::App: return app(def->as<App>());
            case Node::Arr:
            case Node::Pack: return seq(def->as<Seq>());
            case Node::Variant: return variant(def->as<Variant>());
            case Node::Inj: return inj(def->as<Inj>());
            case Node::Rule: return rule(def->as<Rule>());
            case Node::Extract: return extract(def->as<Extract>());
            case Node::Insert: return insert(def->as<Insert>());
            case Node::Rho: return infix(def->op(0), tok(" ↝ ", " ~> "), def->op(1), Prec::Arrow);
            case Node::Fire: return infix(def->op(0), tok(" ▷ ", " |> "), def->op(1), Prec::Fire);
            case Node::Name: return infix(def->op(0), " inj ", def->type(), Prec::Inj);
            case Node::Struc: return {Prec::Prefix, "#" + op(def->op(0), Prec::Prefix)};
            case Node::Tuple: return {Prec::Lit, "(" + ops(def->ops()) + ")"};
            case Node::Single: return {Prec::Lit, cat({tok("«", "<<"), op(def->op(0)), tok("»", ">>")})};
            case Node::Wrap: return {Prec::Lit, cat({tok("‹", "(<"), op(def->op(0)), tok("›", ">)")})};
            case Node::Bot: return {Prec::Lit, cat({tok("⊥:", "bot:"), op(def->type(), Prec::Lit)})};
            case Node::Top: return {Prec::Lit, cat({tok("⊤:", "top:"), op(def->type(), Prec::Lit)})};
            case Node::Hole: return def->is_set() ? text(def->op(0)) : Text{Prec::Lit, "?"};
            case Node::Sigma: {
                auto bndr = Bndr(def);
                bndr.split();
                return {Prec::Lit, parts(bndr, "[", "]", true)};
            }
            case Node::Match:
                if (auto match = def->as<Match>(); mode_ != Dump::Expr && match->num_arms() != 0)
                    return this->match(match);
                [[fallthrough]];
            default: {
                auto tag = def->flags() == 0 ? "" : std::format("#{}", def->flags());
                auto sep = def->ops().empty() ? "" : " ";
                return {Prec::Lit, cat({"(", std::string(def->node_name()), tag, sep, ops(def->ops(), " "), ")"})};
            }
        }
    }

    Text type(const Type* type) {
        if (auto level = Lit::isa(type->level()); level == 0)
            return {Prec::Lit, "*"};
        else if (level == 1 && !world_.flags().ascii)
            return {Prec::Lit, "□"};
        return {Prec::Lit, "Type " + op(type->level(), Prec::App)};
    }

    /// The name the surface syntax has for `Idx size`.
    static std::string idx_name(nat_t size) {
        if (size == 2) return "Bool";
        for (auto w : {2, 4, 8, 16, 32, 64})
            if (size == Idx::bitwidth2size(w)) return std::format("I{}", w);
        return {};
    }

    Text lit(const Lit* lit) {
        auto val = std::format("{}", lit->get());
        if (lit->type()->isa<Nat>()) {
            for (auto w : {8, 16, 32, 64})
                if (lit->get() == Idx::bitwidth2size(w)) return {Prec::Lit, std::format("i{}", w)};
            return {Prec::Lit, val};
        }
        if (auto size = Idx::isa_lit(lit->type())) {
            if (*size == 2) return {Prec::Lit, lit->get<bool>() ? "tt" : "ff"};
            if (auto name = idx_name(*size); !name.empty()) return {Prec::Lit, val + name};
            auto digits = std::format("{}", *size);
            if (world_.flags().ascii) return {Prec::Lit, val + "_" + digits};
            for (auto digit : digits)
                val += "\xE2\x82"s + char(0x80 + digit - '0'); // the UTF-8 units of a subscript
            return {Prec::Lit, val};
        }
        return {Prec::Lit, cat({val, ":", op(lit->type(), Prec::Lit)})};
    }

    Text pi(const Pi* pi) {
        auto bndr  = Bndr(pi->dom());
        auto cn    = Pi::isa_cn(pi) != nullptr;
        auto codom = std::string();
        if (!cn) {
            auto scope = Scope(curr_, {{pi->has_var(), &bndr}});
            codom      = tok(" → ", " -> ") + op(pi->codom(), Prec::Arrow);
        }
        auto dom = pi->is_implicit() || bndr.is_used() ? this->dom(bndr, pi->is_implicit(), true)
                                                       : op(pi->dom(), cn ? Prec::Bot : Prec::Arrow, true);
        // `Cn e` parses its domain at Prec::Bot and hence swallows whatever follows.
        return cn ? Text{Prec::Bot, "Cn " + dom} : Text{Prec::Arrow, dom + codom};
    }

    Text app(const App* app) {
        if (auto size = Idx::isa_lit(app))
            if (auto name = idx_name(*size); !name.empty()) return {Prec::Lit, name};
        if (!Pi::isa_implicit(app->callee()->unfold_type())) return infix(app->callee(), " ", app->arg(), Prec::App);
        // An argument that is still a Hole is what the parser inserts anyway - and `?` has no spelling.
        if (app->arg()->has_hole()) return text(app->callee());
        return infix(app->callee(), " @ ", app->arg(), Prec::App);
    }

    Text extract(const Extract* ex) {
        if (ex->tuple()->isa<Var>() && !bndr(ex->tuple()) && ex->index()->isa<Lit>()) return {Prec::Lit, name(ex)};
        return infix(ex->tuple(), "#", ex->index(), Prec::Extract);
    }

    Text insert(const Insert* ins) {
        // `←` updates the whole `#`-path, so an Extract target needs parens to re-parse.
        auto lhs = op(ins->tuple(), Prec::Lit);
        auto idx = op(ins->index(), Prec::Extract);
        return {Prec::Ins, cat({lhs, "#", idx, tok(" ← ", " <- "), op(ins->value(), Prec::Ins)})};
    }

    /// `«i: 2, j: 3; T»`: a fused Seq binds one index per axis.
    /// This needs all axes to exist as Def%s; `«x: s; T»` is a legal spelling, too.
    Text seq(const Seq* seq) {
        auto var   = seq->has_var();
        auto shape = seq->shape();
        auto axes  = DefVec{*shape};
        if (auto r = shape.rank(); r && *r > 1)
            if (auto projs = shape->projs(*r); !std::ranges::contains(projs, nullptr)) axes = std::move(projs);

        auto fused = axes.size() > 1;
        auto bndr  = Bndr(fused && var ? var->type() : nullptr);
        bndr.split();
        bndr.is_tuple = !bndr.subs.empty();

        auto body = std::string();
        {
            auto scope = Scope(curr_, {{var, &bndr}});
            body       = op(seq->body());
        }

        auto res = std::string();
        for (size_t i = 0, n = axes.size(); i != n; ++i) {
            const auto& name = bndr.is_tuple ? bndr.subs[i].name : bndr.name;
            res += cat({i ? ", " : "", name, name.empty() ? "" : ": ", op(axes[i])});
        }
        auto arr = seq->isa<Arr>();
        return {Prec::Lit,
                cat({arr ? tok("«", "<<") : tok("‹", "(<"), res, "; ", body, arr ? tok("»", ">>") : tok("›", ">)")})};
    }

    /// The names of the constructors live in the frontend, so each case goes by its index.
    /// The payload of a case swallows the ones that follow.
    Text variant(const Variant* variant) {
        auto res = std::string();
        for (size_t i = 0; auto op : variant->ops()) {
            res += std::format("{}| _{}", i ? " " : "", i);
            if (op != world_.sigma()) res += ": " + this->op(op, Prec::Where);
            ++i;
        }
        return {Prec::Bot, res.empty() ? "|" : res};
    }

    Text inj(const Inj* inj) {
        auto ctor = std::format("{}#{}", op(inj->type(), Prec::Extract, true), inj->index());
        if (inj->type()->op(inj->index()) == world_.sigma()) return {Prec::Extract, ctor};
        return {Prec::App, cat({ctor, " ", op(inj->value(), Prec::App)})};
    }

    /// The arms are the constructors, in order; a constructor without payload binds nothing.
    /// An arm that needs no declaration is spelled out; re-reading would inline it anyway.
    Text match(const Match* match) {
        auto res = cat({"match ", op(match->scrutinee()), " with"});
        for (size_t i = 0; auto def : match->arms()) {
            auto lam = def->isa_mut<Lam>();
            if (lam
                && (!lam->is_set() || lam->is_external() || lam->filter() != world_.lit_tt()
                    || world_.is_recursive(lam) == true))
                lam = nullptr;

            auto bndr    = Bndr(def->type()->as<Pi>()->dom());
            auto is_unit = bndr.type == world_.sigma();
            auto body    = std::string();
            if (lam) {
                auto scope = Scope(curr_, {{lam->has_var(), &bndr}}, true);
                scope.add(tail(lam->body(), Prec::Where));
                body = std::move(scope.text);
                body.pop_back();
            } else {
                if (!is_unit) bndr.name = pick(nullptr);
                body = cat({op(def, Prec::App, true), " ", is_unit ? "()" : bndr.name});
            }

            auto arm = std::format("| _{}{}{} =>", i++, is_unit ? "" : " ", is_unit ? "" : ptrn(bndr, false));
            res += "\n" + indent(arm + (body.contains('\n') ? "\n" + indent(body) : " " + body));
        }
        return {Prec::Bot, res};
    }

    Text rule(const Rule* rule) {
        auto bndr  = Bndr(rule->meta());
        auto scope = Scope(curr_, {{rule->has_var(), &bndr}});
        auto lhs   = op(rule->lhs());
        auto guard = rule->guard() == world_.lit_tt() ? "" : " when " + op(rule->guard());
        auto rhs   = op(rule->rhs());
        return {Prec::Bot, cat({"rl ", dom(bndr, false, false), ": ", lhs, guard, " => ", rhs})};
    }
    ///@}

    /// @name Annexes
    ///@{
    struct Instance {
        Sym sym;
        std::optional<Args> args;
    };

    /// An instance of a generic `anx nom` from elsewhere shares the key of the Nom its annex Lam returns.
    void find_generics() {
        auto lib = world_.driver().library();
        for (auto world : {&world_, lib == &world_ ? nullptr : lib})
            if (world)
                for (auto [sym, def] : world->annexes().entries())
                    if (auto lam = def->isa_mut<Lam>(); lam && !sym.view().starts_with(self_)) {
                        while (auto next = def ? def->isa_mut<Lam>() : nullptr)
                            def = next->body();
                        if (auto nom = def ? def->isa<Nom>() : nullptr)
                            generics_.emplace(nom->key(), std::pair(sym, lam));
                    }
    }

    const Instance* instance(const Nom* nom) {
        auto generic = fe::lookup(generics_, nom->key());
        if (!generic) return nullptr;
        auto [i, ins] = insts_.try_emplace(nom);
        if (ins) i->second = {generic->first, Instantiation::args(generic->second, nom)};
        return i->second.args ? &i->second : nullptr;
    }

    Text nom(const Nom* nom) {
        if (is_annex(nom)) return {Prec::Lit, name(nom)};
        auto [sym, args] = *instance(nom);
        auto res         = annex_name(sym);
        for (const auto& [arg, is_implicit] : *args) {
            res += is_implicit ? " @ " : " ";
            res += arg.size() == 1 ? op(arg.front(), Prec::App) : "(" + ops(arg) + ")";
        }
        return {Prec::App, res};
    }

    /// Declares the annexes of the dumped file itself in the order of their flags.
    /// A `mod` cannot be reopened, so its members go together.
    void declare_annexes() {
        auto own = DefVec();
        for (auto def : uses_.defs())
            if (is_own(def)) own.emplace_back(def);
        std::ranges::sort(own, {}, &Def::flags);

        auto mods = fe::Vector<std::string>(); // `<mod>.` or empty
        for (auto def : own) {
            auto name = annex_name(def->sym());
            auto dot  = name.find('.');
            taken_.emplace(name.substr(0, dot));
            mods.emplace_back(dot == std::string::npos ? "" : name.substr(0, dot + 1));
        }

        for (size_t i = 0, n = own.size(); i != n;) {
            if (mods[i].empty()) {
                text(own[i++]);
                continue;
            }
            auto mod   = std::string_view(mods[i]);
            auto scope = Scope(curr_, {}, true);
            scope.mod  = self_ + mods[i];
            for (; i != n && mods[i] == mod; ++i) {
                text(own[i]);
                top_.indices[own[i]] = 0;
            }
            top_.add(cat({"mod ", std::string(mod.substr(0, mod.size() - 1)), "\n", indent(scope.text), "end"}));
        }
    }

    /// An import declares its own annexes and externals, so the dump must not repeat them.
    std::string imports() {
        auto res = std::string();
        self_    = file_stem(world_) + ".";
        for (const auto& import : world_.driver().imports().entries()) {
            srcs_.emplace(import.src);
            auto kw     = import.tag == ast::Tok::Tag::K_plugin ? "plugin" : "import";
            auto module = import.src->path().stem().string();
            // A stem that is no identifier names no module, so the file has to be spliced instead.
            auto is_mod = ast::Lexer::is_id(module);
            if (is_mod) taken_.emplace(module);
            // The spelling was relative to the importing file; only the resolved path re-parses from here.
            // Generic format: a native Windows `\` would lex as an escape sequence inside the string literal.
            if (import.path)
                res += std::format("{} \"{}\"{};\n", kw, ast::Lexer::escape(import.src->path().generic_string()),
                                   is_mod ? "" : " as *");
            else
                res += std::format("{} {};\n", kw, import.sym);
        }
        return res;
    }
    ///@}

    World& world_;
    Dump mode_;
    UseMap uses_;
    const Def* root_ = nullptr;
    bool is_plain_   = false; ///< Pick distinct identifiers, which a re-read dump keeps as its Def::sym%s.
    std::string self_;        ///< `<file>.`
    DefMap<std::string> names_;
    MutSet open_; ///< Nameless mutables being spelled out; one that contains itself needs a declaration after all.
    ankerl::unordered_dense::set<std::string> taken_;
    ankerl::unordered_dense::map<std::string, size_t> counters_; ///< Next numbered variant to try per base name.
    ankerl::unordered_dense::set<const fe::Src*> srcs_;
    ankerl::unordered_dense::map<flags_t, std::pair<Sym, Lam*>> generics_;
    DefMap<Instance> insts_;
    size_t clock_ = 0;
    Scope* curr_  = nullptr;
    Scope top_{curr_, {}, true};
};

} // namespace

/*
 * Def
 */

/// Def::Dump::Expr: one Def, one line, no analysis - and the backend of `std::formatter` for every Def pointer.
std::ostream& operator<<(std::ostream& os, const Def* def) {
    if (def == nullptr) return os << "<nullptr>";
    auto _ = def->world().freeze();
    return os << Dumper(def->world(), Def::Dump::Expr).op(def);
}

std::ostream& Def::stream(std::ostream& os, Dump mode) const {
    auto _ = world().freeze();
    if (mode == Dump::Expr) return os << this << std::endl;
    return os << Dumper(world(), mode, UseMap(Defs{this})).dump(this);
}

void Def::dump() const { std::cout << this << std::endl; }
void Def::dump(Dump mode) const { stream(std::cout, mode); }

void Def::write(Dump mode, const char* file) const {
    auto ofs = std::ofstream(file);
    stream(ofs, mode);
}

void Def::write(Dump mode) const { write(mode, (Dumper(world(), Dump::Expr).name(this) + ".mim").c_str()); }

/*
 * World
 */

void World::dump(std::ostream& os) {
    auto _       = freeze();
    auto old_gid = curr_gid();
    os << Dumper(*this, Def::Dump::All, UseMap(*this)).dump();
    assertf(old_gid == curr_gid(), "new nodes created during dump. old_gid: {}; curr_gid: {}", old_gid, curr_gid());
}

void World::dump() { dump(std::cout); }

void World::debug_dump() {
    if (log().level() >= fe::Log::Level::Debug) dump(log().ostream());
}

void World::write(const char* file) {
    auto ofs = std::ofstream(file);
    dump(ofs);
}

void World::write() { write((Dumper::file_stem(*this) + ".mim").c_str()); }

} // namespace mim
