#include "mim/plug/mach/close.h"

#include <ranges>

#include <mim/rewrite.h>
#include <mim/world.h>

#include "mim/plug/mach/liveness.h"

namespace mim::plug::mach {

namespace {

/// Rewrites a block and the blocks nested in it, in place or into its closed version.
class Closer : public Rewriter {
public:
    Closer(const Liveness& live, Lam* fun, const LamMap<DefVec>& sigs, const LamMap<Lam*>& lams)
        : Rewriter(fun->world())
        , target_(live.target())
        , live_(live)
        , fun_(fun)
        , sigs_(sigs)
        , lams_(lams) {}

    void run(Lam* lam);

private:
    const Def* rewrite(const Def*) final;

    void tree(Lam* old_lam, Lam* new_lam);
    /// The rewritten @p term; the blocks nested in its block go to @p nested.
    const Def* jump(const App* term, fe::Vector<Lam*>& nested);
    /// The arguments of @p term for the closed @p bb; a value that @p bb does not use is dead.
    DefVec args(Lam* bb, const App* term);
    Lam* closed(Lam* lam) const {
        auto new_lam = fe::lookup(lams_, lam);
        return new_lam ? new_lam : lam;
    }

    const Target& target_;
    const Liveness& live_;
    Lam* fun_;
    const LamMap<DefVec>& sigs_;
    const LamMap<Lam*>& lams_;
    DefSet owned_;
};

void Closer::run(Lam* lam) {
    auto new_lam = closed(lam);
    if (new_lam != lam) {
        const auto& sig = sigs_.find(lam)->second;
        auto m          = sig.size();
        for (size_t i = 0; i != m; ++i)
            map(sig[i], new_lam->var(m, i));
        if (auto n = lam->num_vars(); n > 1)
            map(lam->var(), world().tuple(DefVec(n, [&](size_t i) { return lookup(lam->var(n, i)); })));
    }
    tree(lam, new_lam);
}

void Closer::tree(Lam* old_lam, Lam* new_lam) {
    auto b = live_.block(old_lam);
    owned_.insert(b->insns.begin(), b->insns.end());
    auto nested = fe::Vector<Lam*>();
    auto body   = jump(old_lam->body()->as<App>(), nested);
    if (new_lam != old_lam) {
        new_lam->set(world().lit_ff(), body);
    } else {
        auto filter = rewrite(old_lam->filter());
        old_lam->unset()->set(filter, body);
    }
    if (auto k = call_cont(live_, fun_, *b)) nested.emplace_back(k->lam);
    for (auto bb : nested)
        tree(bb, bb);
}

const Def* Closer::rewrite(const Def* def) {
    if (auto new_def = lookup(def)) return new_def;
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
    auto n    = bb->num_vars();
    auto res  = DefVec();
    auto used = live_.block(bb)->live_in;
    for (auto e : sigs_.find(bb)->second) {
        auto i = size_t(0);
        while (i != n && bb->var(n, i) != e)
            ++i;
        if (i != n)
            res.emplace_back(rewrite(term->arg(n, i)));
        else if (used.contains(e))
            res.emplace_back(rewrite(e));
        else
            res.emplace_back(world().lit(e->type(), 0));
    }
    return res;
}

} // namespace

void Close::visit(Lam* fun) {
    const auto& t      = target();
    auto& w            = world();
    auto live          = Liveness(t, fun, units(), true);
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

    auto lifted = LamMap<DefSet>();
    for (const auto& b : blocks | std::views::drop(1))
        if (!nested.contains(b.lam)) lifted[b.lam] = b.live_in;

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
        auto extra  = DefVec(vs->begin(), vs->end());
        std::ranges::sort(extra, {}, &Def::gid);
        for (auto v : extra)
            if (auto c = t.cls(v); c != Target::Gpr && c != Target::Fpr)
                lam->blame("{} backend: `{}` of class {} would become a parameter of `{}`", t.name(), v, size_t(c), lam)
                    .bail();

        auto sig = params;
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

    for (const auto& b : blocks)
        if (!nested.contains(b.lam)) Closer(live, fun, sigs, lams).run(b.lam);
}

} // namespace mim::plug::mach
