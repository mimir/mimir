#include <algorithm>
#include <limits>
#include <ranges>
#include <tuple>

#include <mim/driver.h>

#include <mim/plug/core/core.h>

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

/// A closed instruction and the flags are recomputed instead of reloaded.
bool is_remat(const Def* value) {
    if (auto app = root(value); app && Axm::isa<sched>(app))
        return Axm::isa<mach::Flags>(value->type())
            || (Target::sched_insn(app)->is_closed() && app->arg()->is_closed());
    return false;
}

class Spiller {
public:
    Spiller(const Target& target, Lam* fun, const LamMap<Conv>& convs, Liveness::Class cls, size_t k)
        : Spiller(target, fun, Liveness(target, fun), convs, cls, k) {}
    /// @p live is the Liveness of @p fun.
    Spiller(const Target& target, Lam* fun, Liveness&& live, const LamMap<Conv>& convs, Liveness::Class cls, size_t k)
        : target_(target)
        , world_(fun->world())
        , fun_(fun)
        , live_(std::move(live))
        , subst_(live_)
        , convs_(convs)
        , cls_(cls)
        , k_(k)
        , n_(live_.blocks().size()) {
        for (size_t b = 0; b != n_; ++b)
            node2block_[node(b)] = b;
        for (size_t p = 0; p != n_; ++p)
            if (auto k = call_cont(live_, fun_, block(p))) ret_cont_.set(index(k->lam));
    }

    /// Returns the new version of the function.
    Lam* run() {
        w_entry_.resize(n_);
        w_exit_.resize(n_);
        jumps_.resize(n_);
        in_regs_.resize(n_);
        for (size_t b = 0; b != n_; ++b)
            reloads_.emplace_back(size(b) + 1);
        next_uses();
        remat_params();
        for (size_t b = 0; b != n_; ++b)
            walk(b);
        couple();
        pair();
        build();
        return subst_.fun();
    }

private:
    enum class Term { Call, Jump, Other };

    const Liveness::Block& block(size_t b) const { return live_.blocks()[b]; }
    const Nest::Node* node(size_t b) const { return block(b).node; }
    size_t size(size_t b) const { return block(b).insns.size(); }
    bool member(const Def* v) const { return is_value(v, cls_, target_); }
    DefVec members(Defs values) const {
        return DefVec(std::from_range, values | std::views::filter([&](const Def* v) { return member(v); }));
    }
    /// How many values of this class and of @p bits bits may stay in a register across the call at the end of @p b.
    size_t survivors(size_t b, u64 bits = 0) const {
        auto conv = callee_conv(convs_, block(b));
        auto lost = size_t(0);
        for (size_t r = 0, e = target_.num_regs(cls_); r != e; ++r)
            lost += !target_.reserved(cls_, r) && clobbered(target_, conv, cls_, r, bits);
        return k_ > lost ? k_ - lost : 0;
    }
    /// Evicts the values of @p w that are wider than the callee saves beyond what survive the call at the end of @p b.
    void limit_wide(size_t b, DefSet& w, size_t pos) const;
    const App* term(size_t b) const { return block(b).lam->body()->as<App>(); }
    size_t index(Lam* lam) const { return size_t(live_.block(lam) - live_.blocks().data()); }
    Term kind(size_t b) const;
    /// The argument that @p p passes for the @p i-th parameter of @p b, or `nullptr` for a return continuation.
    const Def* arg(size_t p, size_t b, size_t i) const;
    /// The join that @p b jumps to.
    size_t target(size_t b) const { return index(Lam::isa_mut_basicblock(term(b)->callee())); }
    /// Calls @p f with each parameter of the block that @p b jumps to and the argument that @p b passes it.
    void for_each_param(size_t b, auto f) const {
        auto lam = block(target(b)).lam;
        auto n   = lam->num_vars();
        for (size_t i = 0; i != n; ++i)
            f(lam->var(n, i), term(b)->arg(n, i));
    }
    /// The arguments of the jump @p t to the rebuilt @p s.
    DefVec args(size_t b, const Def2Def& cur);

    /// Finds the parameters of joins that every jump passes the same closed instruction or the parameter itself, as a
    /// loop passes a held literal around; such a parameter recomputes it instead of becoming a memory φ.
    void remat_params();
    /// The instruction that recomputes @p v instead of a reload.
    const App* remat(const Def* v) const {
        if (is_remat(v)) return root(v);
        return fe::lookup(remat_, v);
    }
    /// The held() value that @p insn reads as its last operand from the pool (Target::pools) if no register holds it.
    const Def* pooled(const App* insn) const;
    /// Does @p v hold a literal (Target::holds), which unlike `mach.arg` reads no slot that a call may overwrite?
    bool held(const Def* v) const {
        auto app = remat(v);
        return app && Axm::isa<mach::sched>(app) && target_.loads_held(Target::sched_insn(app), app->arg());
    }
    void next_uses();
    bool summarize(const Nest::Node*);
    bool next_uses(size_t b);
    size_t next_use(size_t b, const Def* v, size_t pos) const;
    void entry(size_t b);
    void walk(size_t b);
    void limit(size_t b, DefSet& w, size_t m, size_t pos) const;
    void reload(size_t b, size_t pos, const Def* v);
    void couple();
    void pair();
    void build();
    void build(size_t b);
    Subst& subst(const Def2Def& cur) { return subst_.at(cur, m_); }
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
    Subst subst_;
    const LamMap<Conv>& convs_;
    Liveness::Class cls_;
    size_t k_;
    size_t n_;

    GIDMap<const Nest::Node*, size_t> node2block_;
    fe::Vector<size_t> jumps_;           ///< The jumps to a block that walk() has passed.
    fe::Vector<DefMap<size_t>> in_regs_; ///< Of those, how many pass the argument for a parameter in a register.
    fe::Bitset ret_cont_;
    fe::Vector<DefMap<fe::Vector<size_t>>> uses_;
    fe::Vector<DefMap<size_t>> nu_out_;

    fe::Vector<DefSet> w_entry_, w_exit_;
    fe::Vector<fe::Vector<DefVec>> reloads_; ///< Per block and position; the terminator is at `size(b)`.
    DefSet spill_;                           ///< Spilled right after their definition.
    DefMap<const App*> twins_;               ///< Instructions replaced by an equivalent that keeps the flags.
    DefSet mphi_;                            ///< Parameters that become memory φs.
    DefMap<const App*> remat_;               ///< Parameters that remat_params() found.
    DefMap<const Def*> pools_;               ///< Instructions that read a held() value outside a register ↦ that value.
    fe::Vector<DefVec> pairs_;               ///< Per block, the parameters that also take their slot as a memory φ.

    DefMap<const Def*> stack_; ///< The spill slot of a value.
    fe::Vector<Def2Def> exit_; ///< The current version of each value at the end of a rebuilt block.
    const Def* m_ = nullptr;
};

Spiller::Term Spiller::kind(size_t b) const {
    auto callee = term(b)->callee();
    if (callee == fun_->ret_var() || callee->isa<Extract>()) return Term::Other;
    if (auto lam = Lam::isa_mut_basicblock(callee); lam && live_.block(lam)) return Term::Jump;
    return Term::Call;
}

const Def* Spiller::arg(size_t p, size_t b, size_t i) const {
    if (ret_cont_.test(b)) return nullptr;
    auto lam = block(b).lam;
    return term(p)->arg(lam->num_vars(), i);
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
    summarize(node(0));
}

/// A block comes after the blocks nested in it and the joins it jumps to forward, which come later in Nest::Node::topo.
/// Only a jump back into a recursive SCC reads a distance that is not final yet, so such an SCC repeats until stable.
bool Spiller::summarize(const Nest::Node* node) {
    auto changed = false;
    for (const auto& scc : node->rev_topo()) {
        auto recursive = (*scc->begin())->is_recursive();
        for (bool todo = true; todo;) {
            todo = false;
            for (auto n : *scc)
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
        auto x        = add(dist, node(s)->loop_depth() < node(b)->loop_depth() ? Loop_Exit : 0);
        auto [i, ins] = d.emplace(v, x);
        if (!ins) i->second = std::min(i->second, x);
    };
    for (auto v : block(b).live_out)
        if (member(v))
            for (auto s : block(b).targets)
                if (block(s).live_in.contains(v)) upd(v, s, next_use(s, v, 0));
    if (kind(b) == Term::Jump)
        for_each_param(b, [&, s = target(b)](const Def* x, const Def* a) {
            if (auto v = Target::unview(a); member(v) && !is_lit(v)) upd(v, s, next_use(s, x, 0));
        });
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

// A value used only after a loop goes first, then a held literal, so that it takes a register only where one is spare.
void Spiller::limit(size_t b, DefSet& w, size_t m, size_t pos) const {
    while (w.size() > m) {
        auto victim = *std::ranges::max_element(w, {}, [&](const Def* v) {
            auto d    = next_use(b, v, pos);
            auto tier = d >= Loop_Exit ? 2 : d != 0 && held(v) ? 1 : 0;
            return std::tuple(tier, d, live_.index(v));
        });
        w.erase(victim);
    }
}

void Spiller::limit_wide(size_t b, DefSet& w, size_t pos) const {
    auto narrow = survivors(b);
    auto widths = fe::Vector<u64>();
    for (auto v : w)
        if (auto bits = target_.value_bits(v); !std::ranges::contains(widths, bits)) widths.emplace_back(bits);
    std::ranges::sort(widths);
    for (auto bits : widths) {
        auto m = survivors(b, bits);
        if (m >= narrow) continue;
        auto wide = DefSet();
        for (auto v : w)
            if (target_.value_bits(v) >= bits) wide.emplace(v);
        limit(b, wide, m, pos);
        auto evicted = DefVec();
        for (auto v : w)
            if (target_.value_bits(v) >= bits && !wide.contains(v)) evicted.emplace_back(v);
        for (auto v : evicted)
            w.erase(v);
    }
}

const Def* Spiller::pooled(const App* insn) const {
    if (!Axm::isa<mach::sched>(insn)) return nullptr;
    auto ops = target_.operands(insn);
    if (ops.empty()) return nullptr;
    auto v = Target::strip(ops.back());
    if (!member(v) || !held(v) || !target_.pools(insn)) return nullptr;
    if (auto tied = target_.constraint(insn).tied; tied && *tied + 1 == ops.size()) return nullptr;
    return std::ranges::count(ops | std::views::transform(Target::strip), v) == 1 ? v : nullptr;
}

void Spiller::reload(size_t b, size_t pos, const Def* v) {
    auto& rs = reloads_[b][pos];
    if (std::ranges::contains(rs, v)) return;
    rs.emplace_back(v);
    if (!mphi_.contains(v) && !remat(v)) spill_.emplace(v);
}

void Spiller::entry(size_t b) {
    auto lam = block(b).lam;
    auto n   = lam->num_vars();

    auto params = DefVec();
    for (size_t i = 0; i != n; ++i)
        if (auto x = lam->var(n, i); member(x)) params.emplace_back(x);
    auto next = [&](const Def* v) { return next_use(b, v, 0); };

    auto take   = DefVec();
    auto by_use = [&](DefVec& vs) {
        std::ranges::sort(vs, {}, [&](const Def* v) { return std::tuple(held(v), next(v), live_.index(v)); });
    };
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
    auto fixed = b == 0 || ret_cont_.test(b);
    if (fixed) std::ranges::copy_if(params, std::back_inserter(take), [&](const Def* x) { return next(x) != Inf; });
    if (take.size() > k_)
        lam->blame("{} backend: `{}` takes more than {} register arguments", target_.name(), lam, k_).bail();
    std::erase_if(params, [&](const Def* x) { return std::ranges::contains(take, x) || next(x) == Inf; });
    std::ranges::copy(params, std::back_inserter(cands));

    if (!block(b).live_in.empty()) {
        // Only a block nested in the one block that jumps to it has live-in values.
        auto p = block(b).parent;
        assert(std::ranges::contains(block(p).targets, b));
        auto avail = DefVec();
        for (auto v : cands) {
            auto i = size_t(std::ranges::find(vars, v) - vars.begin());
            auto a = i < n ? arg(p, b, i) : v;
            if (!a || is_lit(a) || w_exit_[p].contains(Target::unview(a))) avail.emplace_back(v);
        }
        fill(avail, k_);
    } else if (!node(b)->is_recursive()) {
        // All forward jumps to a join come before it, so they have counted what they pass in registers.
        auto all = DefVec(), some = DefVec();
        for (auto v : cands)
            if (auto c = fe::lookup(in_regs_[b], v)) (*c == jumps_[b] ? all : some).emplace_back(v);
        fill(all, k_);
        fill(some, k_);
    } else {
        auto in_loop = DefVec(), lits = DefVec(), through = DefVec();
        for (auto v : cands)
            (held(v) ? lits : next(v) < Loop_Exit ? in_loop : through).emplace_back(v);
        fill(in_loop, k_);
        // A call in the loop that clobbers the register of a held literal would only have it recomputed every
        // iteration.
        auto spare = k_;
        for (size_t x = 0; x != n_; ++x)
            if (node(x)->in_loop(node(b)) && kind(x) == Term::Call) spare = std::min(spare, survivors(x));
        fill(lits, std::min(k_, take.size() + spare));
        auto pressure = size_t(0), cap = k_;
        for (size_t x = 0; x != n_; ++x) {
            if (!node(x)->in_loop(node(b))) continue;
            pressure = std::max(pressure, block(x).max_live[cls_]);
            // A value that the loop does not use is evicted at a call in it and then reloaded on every iteration.
            if (kind(x) == Term::Call && node(x)->loop_depth() == node(b)->loop_depth()) {
                auto busy = size_t(std::ranges::count_if(block(x).live_out, [&](const Def* v) {
                    return member(v) && next_use(x, v, size(x) + 1) < Loop_Exit;
                }));
                auto keep = survivors(x);
                cap       = std::min(cap, keep > busy ? keep - busy : 0);
                if (!cap) break;
            }
        }
        auto busy = pressure > through.size() ? pressure - through.size() : 0;
        fill(through, std::min(k_, take.size() + std::min(cap, k_ > busy ? k_ - busy : 0)));
    }

    for (auto x : params)
        if (!std::ranges::contains(take, x) && !remat_.contains(x)) mphi_.emplace(x);
    w_entry_[b] = DefSet(take.begin(), take.end());
}

void Spiller::walk(size_t b) {
    entry(b);
    auto w = w_entry_[b];
    auto n = size(b);

    auto use = [&](Defs us, size_t pos, size_t more, const Def* at) {
        if (us.size() + more > k_)
            at->blame("{} backend: `{}` needs more than {} registers", target_.name(), at, k_).bail();
        for (auto v : us)
            if (w.emplace(v).second) reload(b, pos, v);
        limit(b, w, k_ - more, pos);
    };

    for (size_t i = 0; i != n; ++i) {
        auto insn = block(b).insns[i];
        auto us   = members(live_.uses(insn));
        if (auto v = pooled(insn); v && !w.contains(v)) {
            std::erase(us, v);
            pools_[insn] = v;
        }
        auto c = target_.constraint(insn);
        // Fixed operands, results, and clobbers of an instruction are general-purpose registers.
        if (cls_ != Liveness::Gpr) c.fixed.clear(), c.clobbers.clear();
        auto clobbers = c.clobbers.size() + (cls_ == Liveness::Flags && c.clobbers_flags);
        auto flagged  = cls_ == Liveness::Flags && Axm::isa<mach::sched>(insn) && Target::is_flagged(insn);
        auto twin     = static_cast<const App*>(nullptr);
        if ((clobbers != 0 || flagged) && cls_ == Liveness::Flags
            && std::ranges::any_of(w, [&](const Def* v) { return next_use(b, v, i + 1) != Inf; })
            && !(flagged && next_use(b, Target::sched_flags(insn), i + 1) != Inf))
            if ((twin = target_.keep_flags(insn))) twins_[insn] = twin, clobbers = 0;
        if (c.tied && !member(c.ops[*c.tied])) c.tied.reset();
        auto live = [&](const Def* v) { return next_use(b, v, i + 1) != Inf; };
        // An instruction reads the flags before it clobbers them (`adc`), so flags that die at it make room.
        if (clobbers != 0 && cls_ == Liveness::Flags && std::ranges::any_of(us, [&](const Def* v) { return !live(v); }))
            clobbers = 0;
        auto cp = DefVec();
        for (auto [j, _] : copies(c, live))
            if (live(c.ops[j])) cp.emplace_back(c.ops[j]);
        // If the copies of live operands do not fit, these operands leave their registers at the instruction instead.
        auto evict = us.size() + clobbers + cp.size() > k_;
        use(us, i, clobbers + (evict ? 0 : cp.size()), insn);
        if (evict)
            for (auto v : cp)
                w.erase(v);
        auto ds = members(live_.defs(insn));
        if (twin && flagged) std::erase(ds, Target::sched_flags(insn));
        if (ds.size() > k_)
            insn->blame("{} backend: `{}` defines more than {} registers", target_.name(), insn, k_).bail();
        limit(b, w, k_ - ds.size(), i + 1);
        // A use loads an incoming argument as cheaply as a reload.
        if (!Target::isa_sched<mach::arg>(insn)) w.insert(ds.begin(), ds.end());
    }

    auto t = kind(b);
    if (t != Term::Jump) use(members(live_.term_uses(block(b))), n, 0, term(b));
    if (t == Term::Call) {
        limit_wide(b, w, n + 1);
        limit(b, w, survivors(b), n + 1);
    }
    w_exit_[b] = std::move(w);
    if (t == Term::Jump) {
        auto s = target(b);
        ++jumps_[s];
        for_each_param(b, [&](const Def* x, const Def* a) {
            if (member(x) && (is_lit(a) || w_exit_[b].contains(Target::unview(a)))) ++in_regs_[s][x];
        });
    }
}

// After `mach.close`, a join is only jumped to, and only by blocks of its function.
void Spiller::remat_params() {
    auto args = DefMap<DefVec>();
    for (size_t p = 0; p != n_; ++p)
        if (kind(p) == Term::Jump && !ret_cont_.test(target(p)))
            for_each_param(p, [&](const Def* x, const Def* a) {
                if (member(x)) args[x].emplace_back(a);
            });

    auto same = [](const App* a, const App* b) {
        return Target::sched_insn(a) == Target::sched_insn(b) && a->arg() == b->arg();
    };
    auto bad = DefSet();
    for (bool todo = true; todo;) {
        todo      = false;
        auto fail = [&](const Def* x) { bad.emplace(x), remat_.erase(x), todo = true; };
        for (const auto& [x, as] : args) {
            if (bad.contains(x)) continue;
            for (auto a : as) {
                if (a == x) continue;
                const App* app = nullptr;
                if (is_remat(a) && held(a) && Target::sched_res(root(a)) == a)
                    app = root(a);
                else if (args.contains(a) && !bad.contains(a))
                    app = fe::lookup(remat_, a);
                else {
                    fail(x);
                    break;
                }
                if (!app) continue;
                if (auto [i, ins] = remat_.emplace(x, app); ins) {
                    todo = true;
                } else if (!same(i->second, app)) {
                    fail(x);
                    break;
                }
            }
        }
    }
}

// A block with a single predecessor starts with a subset of what is in a register at its end, so only a jump couples.
void Spiller::couple() {
    for (size_t p = 0; p != n_; ++p) {
        if (kind(p) != Term::Jump) continue;
        for_each_param(p, [&, b = target(p)](const Def* x, const Def* a) {
            if (!member(x) || is_lit(a)) return;
            // A view has no slot of its own, so the jump spills it from the register of its value, like a literal.
            auto v = Target::unview(a);
            if (mphi_.contains(x)) {
                if (v == a && !mphi_.contains(a))
                    spill_.emplace(a);
                else if (v != a && !w_exit_[p].contains(v))
                    reload(p, size(p), v);
            } else if (w_entry_[b].contains(x) && next_use(b, x, 0) != Inf && !w_exit_[p].contains(v)) {
                reload(p, size(p), v);
            }
        });
    }
}

// A spilled parameter of a join stores itself at the jump from a lower loop depth only, if every other argument has a
// slot. Optimistically, so does each parameter that only forwards a slot around a loop.
void Spiller::pair() {
    auto edges = DefMap<fe::Vector<std::pair<size_t, const Def*>>>();
    auto cands = fe::Vector<std::pair<const Def*, size_t>>();
    for (size_t p = 0; p != n_; ++p)
        if (kind(p) == Term::Jump)
            for_each_param(p, [&, b = target(p)](const Def* x, const Def* a) {
                if (b == 0 || ret_cont_.test(b) || !member(x) || mphi_.contains(x)) return;
                auto& es = edges[x];
                if (es.empty()) cands.emplace_back(x, b);
                es.emplace_back(p, a);
            });

    auto paired = DefSet();
    for (auto [x, _] : cands)
        paired.emplace(x);
    auto has_slot
        = [&](const Def* a) { return !is_lit(a) && (spill_.contains(a) || mphi_.contains(a) || paired.contains(a)); };
    for (bool todo = true; todo;) {
        todo = false;
        for (auto [x, b] : cands) {
            if (!paired.contains(x)) continue;
            for (auto [p, a] : edges[x])
                if (!has_slot(a)
                    && !(spill_.contains(x) && w_entry_[b].contains(x)
                         && node(p)->loop_depth() < node(b)->loop_depth())) {
                    paired.erase(x), todo = true;
                    break;
                }
        }
    }

    auto need = DefSet();
    auto todo = DefVec();
    for (auto [x, _] : cands)
        if (paired.contains(x) && spill_.contains(x)) need.emplace(x), todo.emplace_back(x);
    while (!todo.empty()) {
        auto x = todo.back();
        todo.pop_back();
        for (auto [_, a] : edges[x])
            if (paired.contains(a) && need.emplace(a).second) todo.emplace_back(a);
    }

    pairs_.resize(n_);
    for (auto [x, b] : cands)
        if (need.contains(x)) pairs_[b].emplace_back(x);
}

const Def* Spiller::sched(const Def* f, const Def* x) {
    auto res = world_.call<mach::sched>(f, m_, x);
    m_       = res->proj(2, 0);
    return res->proj(2, 1);
}

const Def* Spiller::spill(const Def* x) { return sched(Target::spill(x->type()), x); }

void Spiller::build() {
    exit_.resize(n_);
    for (size_t b = 0; b != n_; ++b) {
        auto lam = block(b).lam;
        auto n   = lam->num_vars();
        if (ret_cont_.test(b) && std::ranges::any_of(lam->vars(), [&](const Def* x) { return mphi_.contains(x); }))
            lam->blame("{} backend: return continuation `{}` would need new parameters", target_.name(), lam).bail();

        auto dom = DefVec();
        for (size_t i = 0; i != n; ++i) {
            auto x = lam->var(n, i);
            dom.emplace_back(mphi_.contains(x) ? Target::spill_type(x->type()) : x->type());
        }
        for (auto x : pairs_[b])
            dom.emplace_back(Target::spill_type(x->type()));
        subst_.renew(lam, dom);
    }

    for (size_t b = 0; b != n_; ++b)
        build(b);
}

DefVec Spiller::args(size_t b, const Def2Def& cur) {
    auto res = DefVec();
    for_each_param(b, [&, s = target(b)](const Def* x, const Def* a) {
        if (!mphi_.contains(x)) {
            // A parameter neither in a register nor in memory is dead and may receive anything.
            auto v    = Target::unview(a);
            auto dead = member(v) && !is_lit(v) && (!cur.contains(v) || !w_entry_[s].contains(x));
            res.emplace_back(dead ? world_.lit(x->type(), 0) : subst(cur).rewrite(a));
        } else if (is_lit(a)) {
            res.emplace_back(spill(a));
        } else if (Target::is_view(a)) {
            res.emplace_back(spill(subst(cur).rewrite(a)));
        } else {
            res.emplace_back(slot(a));
        }
    });
    for_each_param(b, [&, s = target(b)](const Def* x, const Def* a) {
        if (std::ranges::contains(pairs_[s], x))
            res.emplace_back(is_lit(a) || !stack_.contains(a) ? spill(subst(cur).rewrite(a)) : slot(a));
    });
    // m_ may have moved on through the spills of literals.
    for (auto& a : res)
        if (target_.is_mem(a)) a = m_;
    return res;
}

void Spiller::build(size_t b) {
    auto old     = block(b).lam;
    auto new_lam = subst_.fresh(old);
    auto n       = old->num_vars();
    auto m       = new_lam->num_vars();
    auto cur     = Def2Def();
    m_           = nullptr;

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
        const auto& from = exit_[block(b).parent];
        for (auto v : in)
            if (auto nv = fe::lookup(from, v)) cur[v] = nv;
    }
    for (size_t j = 0, e = pairs_[b].size(); j != e; ++j)
        stack_[pairs_[b][j]] = new_lam->var(m, n + j);
    for (auto x : old->vars())
        if (spill_.contains(x) && !stack_.contains(x)) stack_[x] = spill(cur[x]);

    auto reloads = [&](size_t pos) {
        for (auto v : reloads_[b][pos]) {
            if (auto app = remat(v); app && Target::is_flagged(app) && v == Target::sched_flags(app)) {
                // A second `f x` would clobber a register of its own; its flags come from a setter instead.
                auto setter = target_.flags_setter(Target::sched_insn(app), false);
                if (!setter)
                    v->blame("{} backend: no instruction recomputes the flags of `{}`", target_.name(), app).bail();
                cur[v] = sched(setter, subst(cur).rewrite(app->arg()));
            } else if (auto app = remat(v)) {
                auto res = sched(Target::sched_arg(app), subst(cur).rewrite(app->arg()));
                cur[v]   = is_remat(v) ? reroot(v, app->proj(2, 1), res) : res;
            } else {
                cur[v] = sched(Target::reload(v->type()), slot(v));
            }
        }
    };

    for (size_t i = 0, e = size(b); i != e; ++i) {
        reloads(i);
        auto insn = block(b).insns[i];
        auto twin = fe::lookup(twins_, insn);
        auto pool = fe::lookup(pools_, insn);
        auto prev = pool ? fe::lookup(cur, pool) : nullptr;
        if (pool) cur[pool] = remat(pool)->arg();
        auto new_app = subst(cur).rewrite_args(twin ? twin : insn);
        if (pool) prev ? void(cur[pool] = prev) : void(cur.erase(pool));
        m_        = target_.is_mem(new_app) ? new_app : new_app->proj(2, 0);
        cur[insn] = new_app;
        for (auto d : live_.defs(insn)) {
            auto nd
                = Axm::isa<mach::sched>(insn) ? Target::reroot(d, insn, new_app->as<App>()) : reroot(d, insn, new_app);
            if (!nd) continue;
            cur[d] = nd;
            if (spill_.contains(d)) stack_[d] = spill(cur[d]);
        }
    }
    reloads(size(b));

    auto t    = term(b);
    auto kd   = kind(b);
    auto body = static_cast<const Def*>(nullptr);
    if (kd == Term::Jump)
        body = world_.app(subst(cur).rewrite(t->callee()), args(b, cur));
    else
        body = subst(cur).rewrite_args(t);

    subst_.set(old, body);
    exit_[b] = std::move(cur);
}

/// Parameters of a block, each with the stack slot to load it from.
using Loads = fe::Vector<std::pair<size_t, size_t>>;

/// Replaces each of the @p loads of a block by `load(T, m, s)`, which yields `[mem.M 0, T]`, at its entry, in order.
Lam* load_params(const Liveness& live,
                 fe::View<std::pair<Lam*, Loads>> loads,
                 const Def* (*load)(const Def*, const Def*, size_t)) {
    auto rw = BlockRewriter(live);
    for (const auto& block : live.blocks())
        rw.renew(block.lam);
    for (const auto& [lam, ls] : loads) {
        auto n = lam->num_vars();
        auto m = core::mem_var(rw.rewrite(lam)->as_mut<Lam>());
        for (auto [i, s] : ls) {
            auto x   = lam->var(n, i);
            auto res = load(x->type(), m, s);
            m        = res->proj(2, 0);
            rw.map(x, res->proj(2, 1));
        }
        rw.map(core::mem_var(lam), m);
    }
    for (const auto& block : live.blocks())
        rw.set(block.lam, rw.rewrite(block.lam->body()));
    return rw.fun();
}

/// Replaces the last parameters of @p cls that may arrive on the stack by `mach.arg`s until at most @p k remain.
Lam* load_args(const Target& t, Lam* fun, Liveness::Class cls, size_t k, bool known) {
    auto n      = fun->num_vars();
    auto num    = num_params(fun);
    auto params = fe::Vector<size_t>();
    for (size_t i = 0; i != num; ++i)
        if (is_value(fun->var(n, i), cls, t)) params.emplace_back(i);
    if (params.size() <= k) return fun;

    auto abi  = arg_locs(t, fun->var(), n, num, nullptr);
    auto args = Loads();
    for (auto i : params | std::views::reverse)
        if (args.size() + k < params.size() && (known || abi[i].stack)) args.emplace_back(i, i);
    if (args.empty()) return fun;

    std::ranges::reverse(args);
    auto loads = std::array{std::pair{fun, std::move(args)}};
    return load_params(Liveness(t, fun), loads, [](const Def* type, const Def* m, size_t s) {
        auto& w = type->world();
        return w.call<sched>(Target::arg(type), m, w.lit_nat(s));
    });
}

/// Is @p def the `⊥` that a call passes in place of an argument that a `mach.put` stored, a Pack of them for a vector?
bool is_put(const Def* def) {
    if (auto pack = def->isa<Pack>()) def = pack->body();
    return def->isa<Bot>();
}

/// Stores the arguments that a call passes on the stack by `mach.put`s, and the results that a return passes there by
/// `mach.put_res`s, right after their definitions, so the call passes `⊥` for each.
/// Only the call, tail jump, or return at the end of a block reads the outgoing area or writes the incoming one, so a
/// put may go anywhere in that block.
Lam* store_args(const Target& t, const Liveness& live, const LamMap<Conv>& convs) {
    auto fun = live.blocks().front().lam;
    auto returns
        = [&](const Liveness::Block& block) { return block.lam->body()->as<App>()->callee() == fun->ret_var(); };
    auto stores = [&](const Liveness::Block& block) {
        auto res  = fe::Vector<std::pair<size_t, size_t>>();
        auto tail = tail_callee(live, block);
        auto ret  = returns(block);
        if (!called(block) && !tail && !ret) return res;
        auto term = block.lam->body()->as<App>();
        auto n    = t.num_values(term->arg());
        auto num  = tail || ret ? n : n - 1;
        auto conv = tail ? fe::lookup(convs, tail) : callee_conv(convs, block);
        auto locs
            = ret ? res_locs(t, term->arg()->type()) : arg_locs(t, term->arg(), n, num, conv ? &conv->params : nullptr);
        for (size_t i = 0; i != num; ++i)
            if (auto s = locs[i].stack; s && !is_put(term->arg(n, i))) res.emplace_back(i, *s);
        return res;
    };
    auto all = fe::Vector<fe::Vector<std::pair<size_t, size_t>>>(live.blocks().size(),
                                                                 [&](size_t b) { return stores(live.blocks()[b]); });
    if (std::ranges::all_of(all, [](const auto& puts) { return puts.empty(); })) return fun;

    auto& w  = fun->world();
    auto rw  = BlockRewriter(live);
    auto put = [&](const Def* m, const Def* x, size_t s, bool ret) {
        auto axm = ret ? w.annex<put_res>() : w.annex<mach::put>();
        return w.app(w.app(w.app(axm, x->type()), w.lit_nat(s)), {m, rw.rewrite(x)});
    };
    auto outs = [](const Def* m) { return Target::is_mem(m) ? m : m->proj(2, 0); };
    for (const auto& block : live.blocks())
        rw.renew(block.lam);
    for (size_t b = 0; const auto& block : live.blocks()) {
        const auto& puts = all[b++];
        if (puts.empty()) {
            rw.set(block.lam, rw.rewrite(block.lam->body()));
            continue;
        }

        auto term = block.lam->body()->as<App>();
        auto n    = term->num_args();
        auto ret  = returns(block);
        // The position after which each put goes: 0 at the entry, j + 1 after the j-th instruction, npos at the call.
        auto at = DefMap<size_t>();
        for (size_t j = 0; j != block.insns.size(); ++j)
            for (auto d : live.defs(block.insns[j]))
                at[d] = j + 1;
        auto vars = block.lam->vars();
        auto mem  = std::ranges::find_if(vars, [](const Def* x) { return Target::is_mem(x); });
        auto pos  = [&](const Def* x) {
            if (auto j = fe::lookup(at, x)) return *j;
            if (mem != vars.end() && (block.live_in.contains(x) || std::ranges::contains(block.params, x))) return 0uz;
            return Liveness::npos;
        };
        auto where = fe::Vector<size_t>(puts.size(), [&](size_t p) { return pos(term->arg(n, puts[p].first)); });
        auto chain = [&](size_t p, const Def* old_m, const Def* new_m) {
            for (size_t q = 0; q != puts.size(); ++q)
                if (where[q] == p) new_m = put(new_m, term->arg(n, puts[q].first), puts[q].second, ret);
            rw.map(old_m, new_m);
        };

        if (mem != vars.end()) chain(0, *mem, rw.rewrite(*mem));
        for (size_t j = 0; j != block.insns.size(); ++j) {
            auto insn = block.insns[j];
            chain(j + 1, outs(insn), outs(rw.rewrite(insn)));
        }

        auto args = DefVec(n, [&](size_t i) { return rw.rewrite(term->arg(n, i)); });
        auto m    = std::ranges::find_if(args, [](const Def* a) { return Target::is_mem(a); });
        if (m == args.end()) block.lam->blame("{} backend: `{}` has no memory", t.name(), block.lam).bail();
        for (size_t q = 0; q != puts.size(); ++q) {
            auto [i, s] = puts[q];
            if (where[q] == Liveness::npos) *m = put(*m, term->arg(n, i), s, ret);
            args[i] = w.bot(args[i]->type());
        }
        rw.set(block.lam, w.app(rw.rewrite(term->callee()), args));
    }
    return rw.fun();
}

/// Replaces the parameters of each return continuation that arrive on the stack by `mach.get_res`s at its entry.
Lam* load_results(const Target& t, const Liveness& live) {
    auto loads = fe::Vector<std::pair<Lam*, Loads>>();
    for (const auto& block : live.blocks())
        if (called(block)) {
            auto term = block.lam->body()->as<App>();
            auto k    = Lam::isa_mut_basicblock(term->arg(term->num_args(), term->num_args() - 1));
            if (!k || !live.block(k)) continue;
            auto locs = res_locs(t, k->dom());
            auto ls   = Loads();
            for (size_t i = 0; i != locs.size(); ++i)
                if (auto s = locs[i].stack) ls.emplace_back(i, *s);
            if (!ls.empty()) loads.emplace_back(k, std::move(ls));
        }
    if (loads.empty()) return live.blocks().front().lam;
    return load_params(live, loads, [](const Def* type, const Def* m, size_t s) {
        auto& w = type->world();
        return w.app(w.app(w.app(w.annex<get_res>(), type), w.lit_nat(s)), m);
    });
}

} // namespace

std::optional<size_t> arg_k(Driver& driver, const Target& target) {
    auto k = driver.arg_nat(target.name(), "k");
    if (!k) return {};
    if (*k != 0) return size_t(*k);
    driver.log().w("ignoring `-X {}:k=0`", target.name());
    return {};
}

Lam* spill_fun(const Target& t, Lam* fun, const LamMap<Conv>& convs, std::optional<size_t> k, bool known) {
    auto live = Liveness(t, fun);
    if (auto stored = store_args(t, live, convs); stored != fun) fun = stored, live = Liveness(t, fun);
    if (auto loaded = load_results(t, live); loaded != fun) fun = loaded, live = Liveness(t, fun);
    // Recomputing the flags lengthens the lives of their operands, which the other classes then see.
    if (auto n = t.num_allocatable(Liveness::Flags); n != 0)
        fun = Spiller(t, fun, std::move(live), convs, Liveness::Flags, n).run();
    for (auto cls : {Liveness::Gpr, Liveness::Vec, Liveness::Mask}) {
        if (t.num_regs(cls) == 0) continue;
        auto n  = t.num_allocatable(cls);
        auto kc = std::min(k.value_or(n), n);
        fun     = Spiller(t, load_args(t, fun, cls, kc, known), convs, cls, kc).run();
    }
    return fun;
}

Lam* Spilling::visit(Lam* fun) { return spill_fun(target(), fun, {}, k_); }

} // namespace mim::plug::mach
