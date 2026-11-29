#include <limits>
#include <ranges>

#include <mim/driver.h>

#include "mim/plug/mach/liveness.h"
#include "mim/plug/mach/regalloc.h"
#include "mim/plug/mach/subst.h"

namespace mim::plug::mach {

namespace {

constexpr size_t Inf = std::numeric_limits<size_t>::max();
/// Added to the next-use distance across an edge that leaves a loop.
constexpr size_t Loop_Exit = 1 << 20;

size_t add(size_t a, size_t b) { return a > Inf - b ? Inf : a + b; }

const App* root(const Def* value) {
    while (auto ex = value->isa<Extract>())
        value = ex->tuple();
    return value->isa<App>();
}

/// @p value with its instruction @p old_app replaced by @p new_app.
const Def* reroot(const Def* value, const Def* old_app, const Def* new_app) {
    if (value == old_app) return new_app;
    auto ex = value->as<Extract>();
    return value->world().extract(reroot(ex->tuple(), old_app, new_app), ex->index());
}

/// A closed instruction is recomputed instead of reloaded.
bool is_remat(const Def* value) {
    if (auto app = root(value); app && Axm::isa<sched>(app))
        return Target::sched_insn(app)->is_closed() && app->arg()->is_closed();
    return false;
}

class Spiller {
public:
    /// @p renamed maps a block in @p nest to the Lam that replaced it.
    Spiller(const Target& target,
            Lam* fun,
            const LamSet& units,
            const Nest& nest,
            const LamMap<Lam*>& renamed,
            Liveness::Class cls,
            size_t k)
        : target_(target)
        , world_(fun->world())
        , fun_(fun)
        , live_(target, fun, units)
        , cls_(cls)
        , k_(k)
        , n_(live_.blocks().size()) {
        node_.resize(n_);
        parent_.resize(n_, Inf);
        ret_cont_.resize(n_, false);
        root_ = nest[fun];
        order(root_, renamed, Inf);
        assert(order_.size() == n_);
        for (size_t p = 0; p != n_; ++p)
            if (auto k = call_cont(live_, fun_, block(p))) ret_cont_[index(k->lam)] = true;
    }

    void run() {
        w_entry_.resize(n_);
        w_exit_.resize(n_);
        jumps_.resize(n_);
        in_regs_.resize(n_);
        for (size_t b = 0; b != n_; ++b)
            reloads_.emplace_back(size(b) + 1);
        next_uses();
        for (auto b : order_)
            walk(b);
        couple();
        build();
    }

    const LamMap<Lam*>& new_lams() const { return new_lams_; }

private:
    enum class Term { Ret, Call, Branch, Jump };

    const Liveness::Block& block(size_t b) const { return live_.blocks()[b]; }
    size_t size(size_t b) const { return block(b).insns.size(); }
    bool member(const Def* v) const { return is_value(v, cls_, target_); }
    DefVec members(DefVec values) const {
        std::erase_if(values, [&](const Def* v) { return !member(v); });
        return values;
    }
    /// The registers of this class that a call may clobber.
    size_t caller_saved() const { return target_.num_caller_saved(cls_); }
    const App* term(size_t b) const { return block(b).lam->body()->as<App>(); }
    size_t index(Lam* lam) const { return size_t(live_.block(lam) - live_.blocks().data()); }
    Term kind(size_t b) const;
    /// The argument that @p p passes for the @p i-th parameter of @p b, or `nullptr` for a return continuation.
    const Def* arg(size_t p, size_t b, size_t i) const;
    /// The join that @p b jumps to.
    size_t target(size_t b) const { return index(Lam::isa_mut_basicblock(term(b)->callee())); }
    /// The arguments of the jump @p t to the rebuilt @p s.
    DefVec args(const App* t, size_t s, Def2Def& cur);

    void order(const Nest::Node*, const LamMap<Lam*>& renamed, size_t parent);
    void next_uses();
    bool summarize(const Nest::Node*);
    bool next_uses(size_t b);
    size_t next_use(size_t b, const Def* v, size_t pos) const;
    void entry(size_t b);
    void walk(size_t b);
    void limit(size_t b, DefSet& w, size_t m, size_t pos) const;
    void reload(size_t b, size_t pos, const Def* v);
    void couple();
    void build();
    void build(size_t b);
    const Def* sched(const Def* f, const Def* x);
    const Def* spill(const Def* x);
    const Def* slot(const Def* v) const {
        if (auto slot = fe::lookup(stack_, v)) return slot;
        v->blame("{} backend: `{}` has no spill slot", target_.name(), v).bail();
    }

    const Target& target_;
    World& world_;
    Lam* fun_;
    Liveness live_;
    Liveness::Class cls_;
    size_t k_;
    size_t n_;

    fe::Vector<size_t> order_;
    fe::Vector<const Nest::Node*> node_;
    GIDMap<const Nest::Node*, size_t> node2block_;
    const Nest::Node* root_;
    fe::Vector<size_t> parent_;          ///< The block a block is nested in.
    fe::Vector<size_t> jumps_;           ///< The jumps to a block that walk() has passed.
    fe::Vector<DefMap<size_t>> in_regs_; ///< Of those, how many pass the argument for a parameter in a register.
    fe::Vector<bool> ret_cont_;
    fe::Vector<DefMap<fe::Vector<size_t>>> uses_;
    fe::Vector<DefMap<size_t>> nu_out_;

    fe::Vector<DefSet> w_entry_, w_exit_;
    fe::Vector<fe::Vector<DefVec>> reloads_; ///< Per block and position; the terminator is at `size(b)`.
    DefSet spill_;                           ///< Spilled right after their definition.
    DefSet mphi_;                            ///< Parameters that become memory φs.

    LamMap<Lam*> new_lams_;
    DefMap<const Def*> stack_; ///< The spill slot of a value.
    fe::Vector<Def2Def> exit_; ///< The current version of each value at the end of a rebuilt block.
    const Def* m_ = nullptr;
};

Spiller::Term Spiller::kind(size_t b) const {
    auto callee = term(b)->callee();
    if (callee == fun_->ret_var()) return Term::Ret;
    if (callee->isa<Extract>()) return Term::Branch;
    if (auto lam = Lam::isa_mut_basicblock(callee); lam && live_.block(lam)) return Term::Jump;
    return Term::Call;
}

const Def* Spiller::arg(size_t p, size_t b, size_t i) const {
    if (ret_cont_[b]) return nullptr;
    auto lam = block(b).lam;
    return term(p)->arg(lam->num_vars(), i);
}

/// Blocks in pre-order of the late Nest with siblings in topological order, so a block comes after the block it is
/// nested in.
void Spiller::order(const Nest::Node* node, const LamMap<Lam*>& renamed, size_t parent) {
    if (auto lam = node->mut()->isa<Lam>()) {
        auto now = fe::lookup(renamed, lam);
        if (auto block = live_.block(now ? now : lam)) {
            auto b            = size_t(block - live_.blocks().data());
            node_[b]          = node;
            node2block_[node] = b;
            parent_[b]        = parent;
            parent            = b;
            order_.emplace_back(b);
        }
    }
    for (const auto& scc : node->topo()) {
        auto nodes = fe::Vector<const Nest::Node*>(scc->begin(), scc->end());
        std::ranges::sort(nodes, {}, &Nest::Node::gid);
        for (auto n : nodes)
            order(n, renamed, parent);
    }
}

void Spiller::next_uses() {
    uses_.resize(n_);
    nu_out_.resize(n_);
    for (size_t b = 0; b != n_; ++b) {
        for (size_t i = 0; i != size(b); ++i)
            for (auto v : members(live_.uses(block(b).insns[i])))
                uses_[b][v].emplace_back(i);
        // An argument of a jump is used where its parameter is.
        if (kind(b) != Term::Jump)
            for (auto v : members(live_.term_uses(block(b))))
                uses_[b][v].emplace_back(size(b));
    }
    summarize(root_);
}

/// A block comes after the blocks nested in it and the joins it jumps to forward, which come later in Nest::Node::topo.
/// Only a jump back into a recursive SCC reads a distance that is not final yet, so such an SCC repeats until stable.
bool Spiller::summarize(const Nest::Node* node) {
    auto changed = false;
    for (const auto& scc : node->topo() | std::views::reverse) {
        auto nodes = fe::Vector<const Nest::Node*>(scc->begin(), scc->end());
        std::ranges::sort(nodes, {}, &Nest::Node::gid);
        auto recursive = nodes.front()->is_recursive();
        for (bool todo = true; todo;) {
            todo = false;
            for (auto n : nodes)
                todo |= summarize(n);
            changed |= todo;
            todo &= recursive;
        }
    }
    if (auto b = fe::lookup(node2block_, node)) changed |= next_uses(*b);
    return changed;
}

/// Updates the next-use distances at the end of @p b from its targets; yields whether they changed.
bool Spiller::next_uses(size_t b) {
    auto d   = DefMap<size_t>();
    auto upd = [&](const Def* v, size_t s, size_t dist) {
        auto x        = add(dist, node_[s]->loop_depth() < node_[b]->loop_depth() ? Loop_Exit : 0);
        auto [i, ins] = d.emplace(v, x);
        if (!ins) i->second = std::min(i->second, x);
    };
    for (auto v : block(b).live_out)
        if (member(v))
            for (auto s : block(b).targets)
                if (block(s).live_in.contains(v)) upd(v, s, next_use(s, v, 0));
    if (kind(b) == Term::Jump) {
        auto s   = target(b);
        auto lam = block(s).lam;
        auto n   = lam->num_vars();
        for (size_t i = 0; i != n; ++i)
            if (auto a = term(b)->arg(n, i); member(a) && !Lit::isa(a)) upd(a, s, next_use(s, lam->var(n, i), 0));
    }
    auto changed = false;
    for (auto [v, x] : d) {
        auto [i, ins] = nu_out_[b].emplace(v, x);
        if (!ins && x < i->second) i->second = x, changed = true;
        if (ins && x != Inf) changed = true;
    }
    return changed;
}

size_t Spiller::next_use(size_t b, const Def* v, size_t pos) const {
    if (auto us = fe::lookup(uses_[b], v))
        if (auto i = std::ranges::lower_bound(*us, pos); i != us->end()) return *i - pos;
    if (auto d = fe::lookup(nu_out_[b], v)) return add(size(b) + 1 - pos, *d);
    return Inf;
}

void Spiller::limit(size_t b, DefSet& w, size_t m, size_t pos) const {
    while (w.size() > m) {
        auto victim
            = *std::ranges::max_element(w, {}, [&](const Def* v) { return std::pair(next_use(b, v, pos), v->gid()); });
        w.erase(victim);
    }
}

void Spiller::reload(size_t b, size_t pos, const Def* v) {
    auto& rs = reloads_[b][pos];
    if (std::ranges::contains(rs, v)) return;
    rs.emplace_back(v);
    if (!mphi_.contains(v) && !is_remat(v)) spill_.emplace(v);
}

void Spiller::entry(size_t b) {
    auto lam = block(b).lam;
    auto n   = lam->num_vars();

    auto params = DefVec();
    for (size_t i = 0; i != n; ++i)
        if (auto x = lam->var(n, i); member(x)) params.emplace_back(x);
    auto next = [&](const Def* v) { return next_use(b, v, 0); };

    auto take = DefVec();
    auto by_use
        = [&](DefVec& vs) { std::ranges::sort(vs, {}, [&](const Def* v) { return std::pair(next(v), v->gid()); }); };
    auto fill = [&](DefVec vs, size_t cap) {
        by_use(vs);
        for (auto v : vs)
            if (take.size() < cap && next(v) != Inf && !std::ranges::contains(take, v)) take.emplace_back(v);
    };

    auto vars  = lam->vars();
    auto cands = DefVec();
    for (auto v : block(b).live_in)
        if (member(v)) cands.emplace_back(v);

    // These parameters cannot become memory φs; a dead one needs no register at all.
    auto fixed = b == 0 || ret_cont_[b];
    for (auto x : params)
        if (fixed) take.emplace_back(x);
    if (take.size() > k_)
        lam->blame("{} backend: `{}` takes more than {} register arguments", target_.name(), lam, k_).bail();
    std::erase_if(params, [&](const Def* x) { return std::ranges::contains(take, x) || next(x) == Inf; });
    std::ranges::copy(params, std::back_inserter(cands));

    if (!block(b).live_in.empty()) {
        // Only a block nested in the one block that jumps to it has live-in values.
        auto p = parent_[b];
        assert(std::ranges::contains(block(p).targets, b));
        auto avail = DefVec();
        for (auto v : cands) {
            auto i = size_t(std::ranges::find(vars, v) - vars.begin());
            auto a = i < n ? arg(p, b, i) : v;
            if (!a || Lit::isa(a) || w_exit_[p].contains(a)) avail.emplace_back(v);
        }
        fill(avail, k_);
    } else if (!node_[b]->is_recursive()) {
        // All forward jumps to a join come before it in order_, so they have counted what they pass in registers.
        auto all = DefVec(), some = DefVec();
        for (auto v : cands)
            if (auto c = fe::lookup(in_regs_[b], v)) (*c == jumps_[b] ? all : some).emplace_back(v);
        fill(all, k_);
        fill(some, k_);
    } else {
        auto in_loop = DefVec(), through = DefVec();
        for (auto v : cands)
            (next(v) < Loop_Exit ? in_loop : through).emplace_back(v);
        fill(in_loop, k_);
        auto pressure = size_t(0);
        for (size_t x = 0; x != n_; ++x)
            if (node_[x]->in_loop(node_[b])) pressure = std::max(pressure, block(x).max_live[cls_]);
        auto busy = pressure > through.size() ? pressure - through.size() : 0;
        fill(through, std::min(k_, take.size() + (k_ > busy ? k_ - busy : 0)));
    }

    for (auto x : params)
        if (!std::ranges::contains(take, x)) mphi_.emplace(x);
    w_entry_[b] = DefSet(take.begin(), take.end());
}

void Spiller::walk(size_t b) {
    entry(b);
    auto w = w_entry_[b];
    auto n = size(b);

    auto use = [&](const DefVec& us, size_t pos, size_t more, const Def* at) {
        if (us.size() + more > k_)
            at->blame("{} backend: `{}` needs more than {} registers", target_.name(), at, k_).bail();
        for (auto v : us)
            if (w.emplace(v).second) reload(b, pos, v);
        limit(b, w, k_ - more, pos);
    };

    for (size_t i = 0; i != n; ++i) {
        auto insn = block(b).insns[i];
        auto us   = members(live_.uses(insn));
        auto c    = target_.constraint(insn);
        // Fixed operands, results, and clobbers of an instruction are general-purpose registers.
        if (cls_ != Liveness::Gpr) c.fixed.clear(), c.clobbers.clear();
        if (c.tied && !member(c.ops[*c.tied])) c.tied.reset();
        auto live = [&](const Def* v) { return next_use(b, v, i + 1) != Inf; };
        auto cp   = DefVec();
        for (auto [j, _] : copies(c, live))
            if (live(c.ops[j])) cp.emplace_back(c.ops[j]);
        // If the copies of live operands do not fit, these operands leave their registers at the instruction instead.
        auto evict = us.size() + c.clobbers.size() + cp.size() > k_;
        use(us, i, c.clobbers.size() + (evict ? 0 : cp.size()), insn);
        if (evict)
            for (auto v : cp)
                w.erase(v);
        auto ds = members(live_.defs(insn));
        if (target_.is_sched_cc(insn)) std::erase_if(ds, [&](const Def* d) { return !live(d); });
        if (ds.size() > k_)
            insn->blame("{} backend: `{}` defines more than {} registers", target_.name(), insn, k_).bail();
        limit(b, w, k_ - ds.size(), i + 1);
        w.insert(ds.begin(), ds.end());
    }

    auto t = kind(b);
    if (t != Term::Jump) use(members(live_.term_uses(block(b))), n, 0, term(b));
    if (t == Term::Call) limit(b, w, k_ > caller_saved() ? k_ - caller_saved() : 0, n + 1);
    w_exit_[b] = std::move(w);
    if (t == Term::Jump) {
        auto s   = target(b);
        auto lam = block(s).lam;
        auto n   = lam->num_vars();
        ++jumps_[s];
        for (size_t i = 0; i != n; ++i)
            if (auto x = lam->var(n, i), a = term(b)->arg(n, i); member(x) && (Lit::isa(a) || w_exit_[b].contains(a)))
                ++in_regs_[s][x];
    }
}

// A block with a single predecessor starts with a subset of what is in a register at its end, so only a jump couples.
void Spiller::couple() {
    for (size_t p = 0; p != n_; ++p) {
        if (kind(p) != Term::Jump) continue;
        auto b   = target(p);
        auto lam = block(b).lam;
        auto n   = lam->num_vars();
        for (size_t i = 0; i != n; ++i) {
            auto x = lam->var(n, i);
            auto a = term(p)->arg(n, i);
            if (!member(x) || Lit::isa(a)) continue;
            if (mphi_.contains(x)) {
                if (!mphi_.contains(a)) spill_.emplace(a);
            } else if (w_entry_[b].contains(x) && next_use(b, x, 0) != Inf && !w_exit_[p].contains(a)) {
                reload(p, size(p), a);
            }
        }
    }
}

const Def* Spiller::sched(const Def* f, const Def* x) {
    auto res = world_.call<mach::sched>(f, m_, x);
    m_       = res->proj(2, 0);
    return res->proj(2, 1);
}

const Def* Spiller::spill(const Def* x) { return sched(Target::spill(x->type()), x); }

void Spiller::build() {
    exit_.resize(n_);
    for (size_t b = 1; b != n_; ++b) {
        auto lam  = block(b).lam;
        auto n    = lam->num_vars();
        auto mems = std::ranges::count_if(lam->vars(), [&](const Def* x) { return mphi_.contains(x); });
        if (mems == 0) continue;
        if (ret_cont_[b])
            lam->blame("{} backend: return continuation `{}` would need new parameters", target_.name(), lam).bail();

        auto dom = DefVec();
        for (size_t i = 0; i != n; ++i) {
            auto x = lam->var(n, i);
            dom.emplace_back(mphi_.contains(x) ? Target::spill_type(x->type()) : x->type());
        }
        auto new_lam = world_.mut_con(dom);
        new_lam->set(lam->dbg());
        for (size_t i = 0; i != n; ++i)
            new_lam->var(n, i)->set(lam->var(n, i)->sym());
        new_lams_[lam] = new_lam;
    }

    for (auto b : order_)
        build(b);
}

DefVec Spiller::args(const App* t, size_t s, Def2Def& cur) {
    auto subst  = [&](const Def* def) { return Subst(target_, world_, cur, m_, &new_lams_).rewrite(def); };
    auto target = block(s).lam;
    auto k      = target->num_vars();
    auto res    = DefVec();
    for (size_t i = 0; i != k; ++i) {
        auto x = target->var(k, i);
        auto a = t->arg(k, i);
        if (!mphi_.contains(x)) {
            // A parameter neither in a register nor in memory is dead and may receive anything.
            auto dead = member(a) && !Lit::isa(a) && (!cur.contains(a) || !w_entry_[s].contains(x));
            res.emplace_back(dead ? world_.lit(x->type(), 0) : subst(a));
        } else if (Lit::isa(a)) {
            res.emplace_back(spill(a));
        } else {
            res.emplace_back(slot(a));
        }
    }
    // m_ may have moved on through the spills of literals.
    for (auto& a : res)
        if (target_.is_mem(a)) a = m_;
    return res;
}

void Spiller::build(size_t b) {
    auto old     = block(b).lam;
    auto new_lam = fe::lookup(new_lams_, old);
    if (!new_lam) new_lam = old;
    auto n   = old->num_vars();
    auto m   = new_lam->num_vars();
    auto cur = Def2Def();
    m_       = nullptr;

    for (size_t i = 0; i != n; ++i) {
        auto x = old->var(n, i);
        auto y = new_lam->var(m, i);
        if (target_.is_mem(x) && !m_) m_ = y;
        if (mphi_.contains(x))
            stack_[x] = y;
        else
            cur[x] = y;
    }
    // Only a block nested in the one block that jumps to it has live-in values, which come from the end of that block.
    if (const auto& in = block(b).live_in; !in.empty()) {
        const auto& from = exit_[parent_[b]];
        for (auto v : in)
            if (auto nv = fe::lookup(from, v)) cur[v] = nv;
    }
    for (auto x : old->vars())
        if (spill_.contains(x)) stack_[x] = spill(cur[x]);

    auto subst   = [&](const Def* def) { return Subst(target_, world_, cur, m_, &new_lams_).rewrite(def); };
    auto reloads = [&](size_t pos) {
        for (auto v : reloads_[b][pos]) {
            auto app = root(v);
            cur[v]   = is_remat(v) ? reroot(v, app->proj(2, 1), sched(Target::sched_insn(app), app->arg()))
                                   : sched(Target::reload(v->type()), slot(v));
        }
    };

    for (size_t i = 0, e = size(b); i != e; ++i) {
        reloads(i);
        auto insn    = block(b).insns[i];
        auto new_app = Subst(target_, world_, cur, m_, &new_lams_).Rewriter::rewrite(insn);
        m_           = target_.is_mem(new_app) ? new_app : new_app->proj(2, 0);
        cur[insn]    = new_app;
        for (auto d : live_.defs(insn)) {
            cur[d] = reroot(d, insn, new_app);
            if (spill_.contains(d)) stack_[d] = spill(cur[d]);
        }
    }
    reloads(size(b));
    exit_[b] = cur;

    auto t    = term(b);
    auto kd   = kind(b);
    auto body = static_cast<const Def*>(nullptr);
    if (kd == Term::Jump)
        body = world_.app(subst(t->callee()), world_.tuple(args(t, target(b), cur)));
    else
        body = Subst(target_, world_, cur, m_, &new_lams_).rewrite_jump(t);

    auto filter = old->filter();
    if (new_lam == old)
        old->unset()->set(subst(filter), body);
    else
        new_lam->set(filter->is_closed() ? filter : world_.lit_ff(), body);
}

} // namespace

Spilling::Spilling(World& world, flags_t annex, const Target& target)
    : FunPhase(world, annex, target)
    , k_(driver().arg_nat(target.name(), "k")) {
    if (k_ == 0) {
        log().w("ignoring `-X {}:k=0`", target.name());
        k_.reset();
    }
}

void Spilling::visit(Lam* fun) {
    const auto& t = target();
    auto gpr      = Spiller(t, fun, units(), nest(), {}, Liveness::Gpr, k_.value_or(t.num_allocatable(Liveness::Gpr)));
    gpr.run();
    if (t.num_regs(Liveness::Fpr) != 0)
        Spiller(t, fun, units(), nest(), gpr.new_lams(), Liveness::Fpr, k_.value_or(t.num_allocatable(Liveness::Fpr)))
            .run();
}

} // namespace mim::plug::mach
