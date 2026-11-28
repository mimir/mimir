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
    Spiller(const Target& target, Lam* fun, Liveness::Class cls, size_t k)
        : target_(target)
        , world_(fun->world())
        , fun_(fun)
        , live_(target, fun)
        , cls_(cls)
        , k_(k)
        , n_(live_.blocks().size()) {}

    void run() {
        w_entry_.resize(n_);
        w_exit_.resize(n_);
        for (size_t b = 0; b != n_; ++b)
            reloads_.emplace_back(size(b) + 1);
        cfg();
        next_uses();
        for (auto b : rpo_)
            walk(b);
        couple();
        build();
    }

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
    /// The blocks that @p b jumps or branches to; they share the argument.
    fe::Vector<size_t> targets(size_t b) const;
    /// The condition of the branch at the end of @p b if it is a value of this class.
    const Def* cond(size_t b) const;
    /// The arguments of the jump or branch @p t to the rebuilt @p s.
    DefVec args(const App* t, size_t s, Def2Def& cur);

    void cfg();
    void next_uses();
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

    fe::Vector<size_t> rpo_, rpo_pos_, idom_, depth_;
    fe::Vector<fe::Vector<size_t>> loop_; ///< The body of each loop header; empty otherwise.
    fe::Vector<bool> ret_cont_, done_;
    fe::Vector<size_t> partner_; ///< The other target of the branch to a block, which decides its parameters.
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

fe::Vector<size_t> Spiller::targets(size_t b) const {
    auto res = fe::Vector<size_t>();
    auto add = [&](const Def* d) {
        if (auto lam = Lam::isa_mut_basicblock(d); lam && live_.block(lam)) res.emplace_back(index(lam));
    };
    if (auto kd = kind(b); kd == Term::Jump)
        add(term(b)->callee());
    else if (kd == Term::Branch)
        for (auto t : term(b)->callee()->as<Extract>()->tuple()->projs())
            add(t);
    return res;
}

const Def* Spiller::cond(size_t b) const {
    if (kind(b) != Term::Branch) return nullptr;
    auto c = term(b)->callee()->as<Extract>()->index();
    return member(c) && !target_.isa_sched_cc(c) ? c : nullptr;
}

void Spiller::cfg() {
    rpo_pos_.resize(n_, Inf);
    idom_.resize(n_, Inf);
    depth_.resize(n_, 0);
    loop_.resize(n_);
    ret_cont_.resize(n_, false);
    partner_.resize(n_, Inf);
    done_.resize(n_, false);

    auto post  = fe::Vector<size_t>();
    auto seen  = fe::Vector<bool>(n_, false);
    auto stack = fe::Vector<std::pair<size_t, size_t>>{{0, 0}};
    seen[0]    = true;
    while (!stack.empty()) {
        auto& [b, i] = stack.back();
        if (i < block(b).succs.size()) {
            auto s = block(b).succs[i++];
            if (!seen[s]) seen[s] = true, stack.emplace_back(s, 0);
        } else {
            post.emplace_back(b);
            stack.pop_back();
        }
    }
    rpo_.assign(post.rbegin(), post.rend());
    for (size_t i = 0; i != rpo_.size(); ++i)
        rpo_pos_[rpo_[i]] = i;

    // Cooper, Harvey, Kennedy: A Simple, Fast Dominance Algorithm.
    auto intersect = [&](size_t a, size_t b) {
        while (a != b) {
            while (rpo_pos_[a] > rpo_pos_[b])
                a = idom_[a];
            while (rpo_pos_[b] > rpo_pos_[a])
                b = idom_[b];
        }
        return a;
    };
    idom_[0] = 0;
    for (bool todo = true; todo;) {
        todo = false;
        for (auto b : rpo_ | std::views::drop(1)) {
            auto dom = Inf;
            for (auto p : block(b).preds)
                if (idom_[p] != Inf) dom = dom == Inf ? p : intersect(p, dom);
            if (idom_[b] != dom) idom_[b] = dom, todo = true;
        }
    }

    auto dominates = [&](size_t a, size_t b) {
        for (;; b = idom_[b]) {
            if (a == b) return true;
            if (b == 0) return false;
        }
    };
    auto header = fe::Vector<size_t>(n_, Inf);
    for (size_t b = 0; b != n_; ++b) {
        for (auto h : block(b).succs) {
            if (!dominates(h, b)) continue;
            auto& body = loop_[h];
            auto in    = [&](size_t x) { return header[x] == h; };
            if (!in(h)) header[h] = h, body.emplace_back(h);
            for (auto todo = fe::Vector<size_t>{b}; !todo.empty();) {
                auto x = todo.back();
                todo.pop_back();
                if (in(x)) continue;
                header[x] = h;
                body.emplace_back(x);
                for (auto p : block(x).preds)
                    todo.emplace_back(p);
            }
        }
    }
    for (const auto& body : loop_)
        for (auto x : body)
            ++depth_[x];

    for (size_t b = 0; b != n_; ++b) {
        auto kd = kind(b);
        if (kd == Term::Call)
            for (auto a : term(b)->args())
                if (auto lam = Lam::isa_mut_basicblock(a); lam && live_.block(lam)) ret_cont_[index(lam)] = true;
        if (auto ts = targets(b); kd == Term::Branch && ts.size() == 2 && ts[0] != ts[1])
            partner_[ts[0]] = ts[1], partner_[ts[1]] = ts[0];
    }
}

void Spiller::next_uses() {
    uses_.resize(n_);
    nu_out_.resize(n_);
    for (size_t b = 0; b != n_; ++b) {
        for (size_t i = 0; i != size(b); ++i)
            for (auto v : members(live_.uses(block(b).insns[i])))
                uses_[b][v].emplace_back(i);
        // An argument of a jump or branch is used where its parameter is.
        auto passed = !targets(b).empty();
        for (auto v : members(live_.term_uses(block(b))))
            if (!passed || v == cond(b)) uses_[b][v].emplace_back(size(b));
    }

    for (bool todo = true; todo;) {
        todo = false;
        for (auto b : rpo_ | std::views::reverse) {
            auto d   = DefMap<size_t>();
            auto upd = [&](const Def* v, size_t s, size_t dist) {
                auto x        = add(dist, depth_[s] < depth_[b] ? Loop_Exit : 0);
                auto [i, ins] = d.emplace(v, x);
                if (!ins) i->second = std::min(i->second, x);
            };
            for (auto v : block(b).live_out)
                if (member(v))
                    for (auto s : block(b).succs)
                        if (block(s).live_in.contains(v)) upd(v, s, next_use(s, v, 0));
            for (auto s : targets(b)) {
                auto lam = block(s).lam;
                auto n   = lam->num_vars();
                for (size_t i = 0; i != n; ++i)
                    if (auto a = term(b)->arg(n, i); member(a) && !Lit::isa(a))
                        upd(a, s, next_use(s, lam->var(n, i), 0));
            }
            for (auto [v, x] : d) {
                auto [i, ins] = nu_out_[b].emplace(v, x);
                if (!ins && x < i->second) i->second = x, todo = true;
                if (ins && x != Inf) todo = true;
            }
        }
    }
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

    // The partner that comes second mirrors the decision of the first, since both receive the same argument.
    if (auto q = partner_[b]; q != Inf && done_[q]) {
        auto other = block(q).lam;
        for (size_t i = 0; i != n; ++i) {
            auto x = lam->var(n, i), y = other->var(n, i);
            if (mphi_.contains(y)) mphi_.emplace(x);
            if (w_entry_[q].contains(y) && next_use(b, x, 0) != Inf) w_entry_[b].emplace(x);
        }
        return;
    }

    // The distance to the next use of the i-th parameter in either target of the branch.
    auto dist = [&](size_t i) {
        auto d = next_use(b, lam->var(n, i), 0);
        if (auto q = partner_[b]; q != Inf) d = std::min(d, next_use(q, block(q).lam->var(n, i), 0));
        return d;
    };
    auto params = DefVec();
    auto pdist  = DefMap<size_t>();
    for (size_t i = 0; i != n; ++i)
        if (auto x = lam->var(n, i); member(x)) params.emplace_back(x), pdist[x] = dist(i);
    auto next = [&](const Def* v) {
        if (auto d = fe::lookup(pdist, v)) return *d;
        return next_use(b, v, 0);
    };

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

    const auto& preds = block(b).preds;
    if (std::ranges::all_of(preds, [&](size_t p) { return done_[p]; })) {
        auto avail = DefMap<size_t>();
        for (auto p : preds) {
            for (auto v : cands) {
                auto i = size_t(std::ranges::find(vars, v) - vars.begin());
                auto a = i < n ? arg(p, b, i) : v;
                if (!a || Lit::isa(a) || w_exit_[p].contains(a)) ++avail[v];
            }
        }
        auto all = DefVec(), some = DefVec();
        for (auto v : cands)
            if (auto i = avail.find(v); i != avail.end()) (i->second == preds.size() ? all : some).emplace_back(v);
        // A condition in a register is live at the branch along with the arguments.
        auto cap = partner_[b] != Inf && preds.size() == 1 && cond(preds.front()) ? k_ - 1 : k_;
        fill(all, cap);
        fill(some, cap);
    } else {
        auto in_loop = DefVec(), through = DefVec();
        for (auto v : cands)
            (next(v) < Loop_Exit ? in_loop : through).emplace_back(v);
        fill(in_loop, k_);
        auto pressure = size_t(0);
        for (auto x : loop_[b])
            pressure = std::max(pressure, block(x).max_live[cls_]);
        auto busy = pressure > through.size() ? pressure - through.size() : 0;
        fill(through, std::min(k_, take.size() + (k_ > busy ? k_ - busy : 0)));
    }

    // A parameter that is dead in this target may still be live in its partner.
    for (size_t i = 0; i != n; ++i)
        if (auto x = lam->var(n, i); member(x) && !std::ranges::contains(take, x) && pdist[x] != Inf) mphi_.emplace(x);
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
    if (t == Term::Branch) {
        if (auto c = cond(b)) use({c}, n, 0, term(b));
    } else if (t != Term::Jump) {
        use(members(live_.term_uses(block(b))), n, 0, term(b));
    }
    if (t == Term::Call) limit(b, w, k_ > caller_saved() ? k_ - caller_saved() : 0, n + 1);
    w_exit_[b] = std::move(w);
    done_[b]   = true;
}

void Spiller::couple() {
    for (size_t b = 0; b != n_; ++b) {
        auto lam = block(b).lam;
        auto n   = lam->num_vars();
        for (auto p : block(b).preds) {
            auto end = size(p);
            // An argument goes to both targets of a branch alike, so only a value that flows freely needs its own edge.
            auto need = [&](const Def* v, bool shared) {
                if (w_exit_[p].contains(v)) return;
                if (!shared && block(p).succs.size() != 1)
                    lam->blame("{} backend: critical edge from `{}` to `{}`", target_.name(), block(p).lam, lam).bail();
                reload(p, end, v);
            };

            for (auto v : w_entry_[b])
                if (block(b).live_in.contains(v)) need(v, false);

            for (size_t i = 0; i != n; ++i) {
                auto x = lam->var(n, i);
                auto a = arg(p, b, i);
                if (!a || !member(x) || Lit::isa(a)) continue;
                if (mphi_.contains(x)) {
                    if (!mphi_.contains(a)) spill_.emplace(a);
                } else if (w_entry_[b].contains(x) && next_use(b, x, 0) != Inf) {
                    need(a, true);
                }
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

    for (auto b : rpo_)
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
            // A value this block does not define belongs to a dead parameter, which may receive anything.
            auto dead = member(a) && !Lit::isa(a) && !cur.contains(a);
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
    // Only a block with a single predecessor has live-in values, which come from the end of that predecessor.
    if (const auto& in = block(b).live_in; !in.empty()) {
        const auto& from = exit_[block(b).preds.front()];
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
    if (kd == Term::Jump) {
        body = world_.app(subst(t->callee()), world_.tuple(args(t, targets(b).front(), cur)));
    } else if (auto ts = targets(b); kd == Term::Branch && !ts.empty()) {
        auto ex  = t->callee()->as<Extract>();
        auto tgt = DefVec();
        for (auto d : ex->tuple()->projs())
            tgt.emplace_back(subst(d));
        body
            = world_.app(world_.extract(world_.tuple(tgt), subst(ex->index())), world_.tuple(args(t, ts.front(), cur)));
    } else {
        body = Subst(target_, world_, cur, m_, &new_lams_).rewrite_jump(t);
    }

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
    if (!Lam::isa_mut_returning(fun)) return;
    const auto& t = target();
    Spiller(t, fun, Liveness::Gpr, k_.value_or(t.num_allocatable(Liveness::Gpr))).run();
    if (t.num_regs(Liveness::Fpr) != 0)
        Spiller(t, fun, Liveness::Fpr, k_.value_or(t.num_allocatable(Liveness::Fpr))).run();
}

} // namespace mim::plug::mach
