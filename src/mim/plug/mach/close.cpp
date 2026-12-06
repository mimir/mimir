#include "mim/plug/mach/close.h"

#include <ranges>

#include <mim/rewrite.h>
#include <mim/world.h>

#include "mim/plug/mach/liveness.h"

namespace mim::plug::mach {

namespace {

/// The part of @p arg that a jump passes for @p e, if @p e is @p var or a projection of it.
const Def* part(const Def* var, const Def* arg, const Def* e) {
    if (e == var) return arg;
    if (auto ex = e->isa<Extract>())
        if (auto a = part(var, arg, ex->tuple())) return e->world().extract(a, ex->index());
    return nullptr;
}

/// Rewrites a block and the blocks nested in it into their fresh or closed versions.
class Closer : public Rewriter {
public:
    Closer(const Liveness& live,
           Lam* fun,
           const LamMap<DefVec>& sigs,
           const LamMap<Lam*>& lams,
           const LamMap<Lam*>& fresh)
        : Rewriter(fun->world())
        , target_(live.target())
        , live_(live)
        , fun_(fun)
        , sigs_(sigs)
        , lams_(lams)
        , fresh_(fresh) {}

    void run(Lam* lam);

private:
    const Def* rewrite(const Def*) final;

    void tree(Lam* old_lam);
    /// Maps a parameter that the closed version splits to the tuple of its parts.
    const Def* join(const Def* x);
    /// Turns the return continuation @p k into a jump to its closed version.
    void forward(Lam* k);
    /// The rewritten @p term; the blocks nested in its block go to @p nested.
    const Def* jump(const App* term, fe::Vector<Lam*>& nested);
    /// The arguments of @p term for the closed @p bb; a value that @p bb does not use is dead.
    DefVec args(Lam* bb, const App* term);
    /// The closed version of @p lam if it has one, else its fresh version.
    Lam* closed(Lam* lam) const {
        if (auto new_lam = fe::lookup(lams_, lam)) return new_lam;
        return fe::assert_lookup(fresh_, lam);
    }

    const Target& target_;
    const Liveness& live_;
    Lam* fun_;
    const LamMap<DefVec>& sigs_;
    const LamMap<Lam*>& lams_;
    const LamMap<Lam*>& fresh_; ///< Blocks that keep their signature, and the forwarding return continuations.
    DefSet owned_;
};

void Closer::run(Lam* lam) {
    if (auto new_lam = fe::lookup(lams_, lam)) {
        const auto& sig = sigs_.find(lam)->second;
        auto m          = sig.size();
        for (size_t i = 0; i != m; ++i)
            map(sig[i], new_lam->var(m, i));
        join(lam->var());
    }
    tree(lam);
}

const Def* Closer::join(const Def* x) {
    if (auto y = lookup(x)) return y;
    auto n = target_.num_values(x);
    return map(x, world().tuple(DefVec(n, [&](size_t i) { return join(x->proj(n, i)); })));
}

void Closer::tree(Lam* old_lam) {
    auto new_lam = fe::lookup(lams_, old_lam);
    if (!new_lam) {
        new_lam = fe::assert_lookup(fresh_, old_lam);
        if (auto var = old_lam->has_var()) map(var, new_lam->var());
    }
    auto b = live_.block(old_lam);
    owned_.insert(b->insns.begin(), b->insns.end());
    auto nested = fe::Vector<Lam*>();
    new_lam->set(world().lit_ff(), jump(old_lam->body()->as<App>(), nested));
    if (auto k = call_cont(live_, fun_, *b)) nested.emplace_back(k->lam);
    for (auto bb : nested)
        if (lams_.contains(bb))
            forward(bb);
        else
            tree(bb);
}

void Closer::forward(Lam* k) {
    auto new_k = fe::assert_lookup(fresh_, k);
    map(k->var(), new_k->var());
    auto args = DefVec();
    for (auto e : fe::assert_lookup(sigs_, k))
        args.emplace_back(rewrite(e));
    new_k->set(world().lit_ff(), world().app(fe::assert_lookup(lams_, k), world().tuple(args)));
}

const Def* Closer::rewrite(const Def* def) {
    if (auto new_def = lookup(def)) return new_def;
    if (auto lam = def->isa_mut<Lam>())
        if (auto new_lam = fe::lookup(fresh_, lam)) return new_lam;
    if (def->isa_mut() || def->is_closed() || def->isa<Var>()) return def;
    if (auto app = def->isa<App>(); app && target_.prev_mem(app) && !owned_.contains(app))
        def->blame("{} backend: instruction `{}` is not available here", target_.name(), def).bail();
    return Rewriter::rewrite(def);
}

const Def* Closer::jump(const App* term, fe::Vector<Lam*>& nested) {
    if (auto bb = Lam::isa_mut_basicblock(term->callee()); bb && sigs_.contains(bb))
        return world().app(closed(bb), world().tuple(args(bb, term)));
    if (auto dispatch = Dispatch(term))
        for (size_t i = 0, n = dispatch.num_targets(); i != n; ++i)
            nested.emplace_back(dispatch.target(i)->as_mut<Lam>());
    return rewrite(term);
}

DefVec Closer::args(Lam* bb, const App* term) {
    auto res         = DefVec();
    const auto& used = live_.block(bb)->live_in;
    for (auto e : sigs_.find(bb)->second)
        if (auto a = part(bb->var(), term->arg(), e))
            res.emplace_back(rewrite(a));
        else if (used.contains(e))
            res.emplace_back(rewrite(e));
        else
            res.emplace_back(world().lit(e->type(), 0));
    return res;
}

} // namespace

Lam* Close::visit(Lam* fun) {
    const auto& t      = target();
    auto& w            = old_world();
    auto live          = Liveness(t, fun, true);
    const auto& blocks = live.blocks();

    auto jumps = LamMap<size_t>();
    for (const auto& b : blocks)
        for (auto s : b.targets)
            ++jumps[blocks[s].lam];

    auto nested = LamSet();
    for (const auto& b : blocks) {
        if (auto k = call_cont(live, fun, b); k && !nested.emplace(k->lam).second)
            k->lam->blame("{} backend: return continuation `{}` of several calls", t.name(), k->lam).bail();
        if (auto dispatch = Dispatch(b.lam->body())) {
            // mem.sink_args and mem.add_mem leave nothing but the memory.
            if (dispatch.num_args() != 1 || !t.is_mem(dispatch.arg()))
                b.lam->blame("{} backend: `{}` passes more than its memory to a branch", t.name(), b.lam).bail();
            for (size_t i = 0, e = dispatch.num_targets(); i != e; ++i) {
                auto bb = Lam::isa_mut_basicblock(dispatch.target(i));
                if (!bb || !live.block(bb))
                    b.lam->blame("{} backend: `{}` branches to something other than blocks", t.name(), b.lam).bail();
                if (jumps[bb] != 1 || !nested.emplace(bb).second)
                    bb->blame("{} backend: branch target `{}` has several predecessors", t.name(), bb).bail();
            }
        }
    }

    auto lifted = LamMap<const DefSet*>();
    for (const auto& b : blocks | std::views::drop(1))
        if (!nested.contains(b.lam)) lifted[b.lam] = &b.live_in;
    // A value lives across a call only up to the return continuation, which forwards it to a closed block.
    auto forwards = fe::Vector<Lam*>();
    for (const auto& b : blocks)
        if (auto k = call_cont(live, fun, b); k && !k->live_in.empty()) {
            lifted[k->lam] = &k->live_in;
            forwards.emplace_back(k->lam);
        }

    auto rank = [&](const Def* x) -> size_t {
        if (t.is_mem(x)) return 0;
        if (x->type()->isa<Pi>()) return Target::Num_Classes + 1;
        return 1 + t.cls(x);
    };

    auto sigs = LamMap<DefVec>();
    auto lams = LamMap<Lam*>();
    for (const auto& b : blocks) {
        auto vs = fe::lookup(lifted, b.lam);
        if (!vs) continue;
        auto lam    = b.lam;
        auto n      = lam->num_vars();
        auto params = DefVec(n, [&](size_t i) { return lam->var(n, i); });
        auto parts  = DefVec();
        for (auto x : params)
            Prod::flatten(parts, x, [&](const Def* d) { return t.num_values(d) > 1; });
        auto extra = live.sorted(*vs);
        for (auto v : extra)
            if (auto c = t.cls(v); c == Target::Flags || c == Target::Stack)
                lam->blame("{} backend: `{}` of class {} would become a parameter of `{}`", t.name(), v, size_t(c), lam)
                    .bail();

        auto sig = parts;
        sig.insert(sig.end(), extra.begin(), extra.end());
        std::ranges::stable_sort(sig, {}, rank);
        auto same = extra.empty() && std::ranges::equal(sig, params);
        sigs[lam] = sig;
        if (same) continue;

        auto m       = sig.size();
        auto new_lam = w.mut_con(DefVec(m, [&](size_t i) { return sig[i]->type(); }))->set(lam->dbg());
        for (size_t i = 0; i != m; ++i)
            new_lam->var(m, i)->set(sig[i]->sym());
        lams[lam] = new_lam;
    }

    auto fresh = LamMap<Lam*>();
    for (const auto& b : blocks)
        if (!lams.contains(b.lam)) fresh[b.lam] = renew(b.lam);
    for (auto k : forwards)
        fresh[k] = renew(k);

    for (auto k : forwards)
        Closer(live, fun, sigs, lams, fresh).run(k);
    for (const auto& b : blocks)
        if (!nested.contains(b.lam)) Closer(live, fun, sigs, lams, fresh).run(b.lam);
    return fresh[fun];
}

} // namespace mim::plug::mach
