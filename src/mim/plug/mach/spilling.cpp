#include <algorithm>
#include <limits>
#include <ranges>
#include <set>
#include <tuple>

#include <fe/worklist.h>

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
size_t sub(size_t a, size_t b) { return a > b ? a - b : 0; }

const App* root(const Def* value) {
    while (auto ex = value->isa<Extract>())
        value = ex->tuple();
    return value->isa<App>();
}

/// A closed instruction and the flags are recomputed instead of reloaded.
bool is_remat(const Def* value) {
    if (auto app = root(value); app && Axm::isa<sched>(app))
        return Axm::isa<mach::Flags>(value->type())
            || (Target::sched_insn(app)->is_closed() && app->arg()->is_closed());
    return false;
}

/// The @p values that @p pred keeps, in order.
template<class R, class F>
DefVec keep(R&& values, F pred) {
    auto res = DefVec();
    for (auto v : values)
        if (pred(v)) res.emplace_back(v);
    return res;
}

class Spiller {
public:
    Spiller(const Liveness& live, const LamMap<Conv>& convs, Liveness::Class cls, size_t k)
        : target_(live.target())
        , live_(live)
        , subst_(live)
        , convs_(convs)
        , cls_(cls)
        , k_(k)
        , n_(live.blocks().size())
        , passes_(n_)
        , views_(n_)
        , nu_out_(n_)
        , w_entry_(n_)
        , w_exit_(n_)
        , pairs_(n_) {
        for (size_t b = 0; b != n_; ++b) {
            reloads_.emplace_back(size(b) + 1);
            passes_[b] = cfg(b).passes();
        }
        for (size_t b = 0; b != n_; ++b)
            for (auto [x, a] : passes_[b])
                if (member(x) && !fixed(target(b))) phis_[x].emplace_back(b, a);
    }

    /// Returns the new version of the function.
    Lam* run() {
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
    const Liveness::Block& block(size_t b) const { return live_.blocks()[b]; }
    const CFG::Block& cfg(size_t b) const { return *block(b).cfg; }
    size_t size(size_t b) const { return block(b).insns.size(); }
    bool member(const Def* v) const { return is_value(v, cls_, target_); }
    DefVec members(Defs values) const {
        return keep(values, [&](const Def* v) { return member(v); });
    }
    /// How many values of this class and of @p bits bits may stay in a register across the call at the end of @p b.
    size_t survivors(size_t b, u64 bits = 0) const {
        auto conv = callee_conv(convs_, cfg(b));
        auto lost = std::ranges::count_if(target_.allocatable(cls_),
                                          [&](size_t r) { return clobbered(target_, conv, cls_, r, bits); });
        return sub(k_, size_t(lost));
    }
    /// Evicts the values of @p w that are wider than the callee saves beyond what survive the call at the end of @p b.
    void limit_wide(size_t b, DefSet& w, size_t pos) const;
    /// The CFG::Block::target of @p b, which has one.
    size_t target(size_t b) const { return cfg(b).target->index; }
    /// Do the parameters of @p b come from outside, so that none can become a memory φ?
    bool fixed(size_t b) const {
        return b == 0 || cfg(b).landing || std::ranges::contains(cfg(b).preds, &cfg(b), &CFG::Block::cont);
    }
    /// The arguments of the jump at the end of @p b to its rebuilt target; @p slots are those of the views_.
    DefVec args(size_t b, const Def2Def& slots);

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
    size_t next_use(size_t b, const Def* v, size_t pos) const;
    void entry(size_t b);
    void walk(size_t b);
    void limit(size_t b, DefSet& w, size_t m, size_t pos) const;
    void reload(size_t b, size_t pos, const Def* v);
    void couple();
    void pair();
    void build();
    void build(size_t b);
    const Def* sched(const Def* f, const Def* x);
    const Def* spill(const Def* x) { return sched(Target::spill(x->type()), x); }

    const Target& target_;
    const Liveness& live_;
    Subst subst_;
    const LamMap<Conv>& convs_;
    Liveness::Class cls_;
    size_t k_;
    size_t n_;

    using Passes = fe::Vector<std::pair<const Def*, const Def*>>;

    /// Per block that jumps to another one, the parameters of that with their arguments.
    fe::Vector<Passes> passes_;
    fe::Vector<Passes> views_; ///< Those of a view to a memory φ, which the jump spills first.
    /// The parameters that are not fixed(), each with the blocks that jump to its block and their arguments.
    DefMap<fe::Vector<std::pair<size_t, const Def*>>> phis_;
    DefMap<size_t> in_regs_; ///< How many jumps that walk() has passed pass a parameter its argument in a register.
    fe::Vector<DefMap<size_t>> nu_out_;

    fe::Vector<DefSet> w_entry_, w_exit_;
    /// Per block and position: from `size(b)` on, one for each of the views_ and one for the terminator.
    fe::Vector<fe::Vector<DefVec>> reloads_;
    DefSet spill_;             ///< Spilled right after their definition.
    DefMap<const App*> twins_; ///< Instructions replaced by an equivalent that keeps the flags.
    DefSet mphi_;              ///< Parameters that become memory φs.
    DefMap<const App*> remat_; ///< See remat_params(); `nullptr` for a parameter that receives anything else.
    DefMap<const Def*> pools_; ///< Instructions that read a held() value outside a register ↦ that value.
    fe::Vector<DefVec> pairs_; ///< Per block, the parameters that also take their slot as a memory φ.

    DefMap<const Def*> stack_; ///< The spill slot of a value.
};

/// A block comes before the blocks nested in it and the joins it jumps to forward.
/// So going backwards, only a jump back into a loop reads a distance that is not final yet.
void Spiller::next_uses() {
    for (bool todo = true; todo;) {
        todo = false;
        for (size_t b = n_; b-- != 0;) {
            auto update = [&](const Def* v, const CFG::Block* s, const Def* x) {
                auto dist = add(next_use(s->index, x, 0), s->loop_depth() < cfg(b).loop_depth() ? Loop_Exit : 0);
                auto& d   = nu_out_[b].try_emplace(v, Inf).first->second;
                if (dist < d) d = dist, todo |= cfg(b).is_loop_header();
            };
            for (auto s : cfg(b).succs)
                for (auto v : live_[s].live_in)
                    if (member(v)) update(v, s, v);
            for (auto [x, a] : passes_[b])
                if (auto v = Target::unview(a); member(v) && !is_lit(v)) update(v, cfg(b).target, x);
        }
    }
}

size_t Spiller::next_use(size_t b, const Def* v, size_t pos) const {
    auto at = [&](Liveness::Read r) { return std::pair(r.block, std::min(r.insn, size(r.block))); };
    auto rs = live_.readers(v);
    auto i  = std::ranges::lower_bound(rs, std::pair(b, pos), {}, at);
    // An argument of a jump is used where its parameter is.
    if (i != rs.end() && i->block == b && (i->insn != Liveness::npos || passes_[b].empty())) return at(*i).second - pos;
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
    auto bits   = [&](const Def* v) { return target_.value_bits(v); };
    auto narrow = survivors(b);
    for (auto width : w | std::views::transform(bits) | std::ranges::to<std::set<u64>>()) {
        auto m = survivors(b, width);
        if (m >= narrow) continue;
        auto wide = DefSet();
        for (auto v : w)
            if (bits(v) >= width) wide.emplace(v);
        limit(b, wide, m, pos);
        std::erase_if(w, [&](const Def* v) { return bits(v) >= width && !wide.contains(v); });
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
    auto next = [&](const Def* v) { return next_use(b, v, 0); };
    auto take = DefVec();
    auto fill = [&](DefVec vs, size_t cap) {
        std::ranges::sort(vs, {}, [&](const Def* v) { return std::tuple(held(v), next(v), live_.index(v)); });
        for (auto v : vs)
            if (take.size() < cap && next(v) != Inf) take.emplace_back(v);
    };

    // A dead parameter needs no register at all.
    auto params = members(block(b).params);
    std::erase_if(params, [&](const Def* x) { return next(x) == Inf; });
    if (fixed(b)) take = std::exchange(params, {});
    if (auto lam = block(b).lam; take.size() > k_)
        lam->blame("{} backend: `{}` takes more than {} register arguments", target_.name(), lam, k_).bail();

    if (const auto& in = block(b).live_in; !in.empty()) {
        // Only a block nested in the one block that jumps to it has live-in values.
        const auto& w = w_exit_[cfg(b).preds.front()->index];
        fill(keep(in, [&](const Def* v) { return w.contains(v); }), k_);
    } else if (!cfg(b).is_loop_header()) {
        // All forward jumps to a join come before it, so they have counted what they pass in registers.
        auto all = DefVec(), some = DefVec();
        for (auto x : params)
            if (auto c = fe::lookup(in_regs_, x))
                (*c == fe::assert_lookup(phis_, x).size() ? all : some).emplace_back(x);
        fill(all, k_);
        fill(some, k_);
    } else {
        auto in_loop = DefVec(), lits = DefVec(), through = DefVec();
        for (auto x : params)
            (held(x) ? lits : next(x) < Loop_Exit ? in_loop : through).emplace_back(x);
        auto pressure = size_t(0), spare = k_, cap = k_;
        for (size_t x = 0; x != n_; ++x) {
            if (!cfg(x).in_loop(&cfg(b))) continue;
            pressure = std::max(pressure, block(x).max_live[cls_]);
            if (cfg(x).end != CFG::Call) continue;
            // A call in the loop that clobbers the register of a held literal would only have it recomputed every
            // iteration.
            auto keep = survivors(x);
            spare     = std::min(spare, keep);
            // A value that the loop does not use is evicted at a call in it and then reloaded on every iteration.
            if (cfg(x).loop_depth() == cfg(b).loop_depth()) {
                auto busy = std::ranges::count_if(block(x).live_out, [&](const Def* v) {
                    return member(v) && next_use(x, v, size(x) + 1) < Loop_Exit;
                });
                cap       = std::min(cap, sub(keep, size_t(busy)));
            }
        }
        fill(in_loop, k_);
        fill(lits, std::min(k_, take.size() + spare));
        fill(through, std::min(k_, take.size() + std::min(cap, sub(k_, sub(pressure, through.size())))));
    }

    for (auto x : params)
        if (!std::ranges::contains(take, x) && !remat(x)) mphi_.emplace(x);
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
        auto us   = members(block(b).uses[i]);
        if (auto v = pooled(insn); v && !w.contains(v)) {
            std::erase(us, v);
            pools_[insn] = v;
        }
        auto c = target_.constraint(insn);
        std::erase_if(c.fixed, [&](auto fixed) { return target_.cls(c.ops[fixed.first]) != cls_; });
        // Clobbers of an instruction are general-purpose registers.
        if (cls_ != Liveness::Gpr) c.clobbers.clear();
        auto clobbers   = c.clobbers.size() + (cls_ == Liveness::Flags && c.clobbers_flags);
        auto flagged    = Axm::isa<mach::sched>(insn) && Target::is_flagged(insn);
        auto live       = [&](const Def* v) { return next_use(b, v, i + 1) != Inf; };
        const App* twin = nullptr;
        if (cls_ == Liveness::Flags && (clobbers != 0 || flagged) && std::ranges::any_of(w, live)
            && !(flagged && live(Target::sched_flags(insn))))
            if ((twin = target_.keep_flags(insn))) twins_[insn] = twin, clobbers = 0;
        if (c.tied && !member(c.ops[*c.tied])) c.tied.reset();
        // An instruction reads the flags before it clobbers them (`adc`), so flags that die at it make room.
        if (clobbers != 0 && cls_ == Liveness::Flags && std::ranges::any_of(us, [&](const Def* v) { return !live(v); }))
            clobbers = 0;
        // The registers that the copies() take besides those of the operands; one takes over that of a dying operand.
        auto extra = [&](auto live) {
            auto cp = copies(c, live);
            if (cp.empty()) return size_t(0);
            auto kept  = live_.kept(c, cp);
            auto freed = DefSet();
            for (auto [j, _] : cp)
                if (auto v = c.ops[j]; !live(v) && !std::ranges::contains(kept, v)) freed.emplace(v);
            return cp.size() - freed.size();
        };
        // If the copies of live operands do not fit, these operands leave their registers at the instruction instead.
        auto more  = extra(live);
        auto evict = us.size() + clobbers + more > k_;
        if (evict) more = extra([](const Def*) { return false; });
        use(us, i, clobbers + more, insn);
        if (evict)
            for (auto [j, _] : copies(c, live))
                if (live(c.ops[j])) w.erase(c.ops[j]);
        auto ds = members(block(b).defs[i]);
        if (twin && flagged) std::erase(ds, Target::sched_flags(insn));
        if (ds.size() > k_)
            insn->blame("{} backend: `{}` defines more than {} registers", target_.name(), insn, k_).bail();
        limit(b, w, k_ - ds.size(), i + 1);
        // A use loads an incoming argument as cheaply as a reload.
        if (!Target::isa_sched<mach::arg>(insn)) w.insert(ds.begin(), ds.end());
    }

    if (passes_[b].empty()) {
        auto us   = members(block(b).term_uses);
        auto term = block(b).term();
        // The address of the callee takes a register, too.
        if (us.size() > k_)
            term->blame("{} backend: `{}` takes more than {} register arguments", target_.name(), term, k_).bail();
        use(us, n, 0, term);
    }
    if (cfg(b).end == CFG::Call) {
        limit_wide(b, w, n + 1);
        limit(b, w, survivors(b), n + 1);
    }
    for (auto [x, a] : passes_[b])
        if (member(x) && (is_lit(a) || w.contains(Target::unview(a)))) ++in_regs_[x];
    w_exit_[b] = std::move(w);
}

// After `mach.close`, a join is only jumped to, and only by blocks of its function.
void Spiller::remat_params() {
    auto same = [](const App* a, const App* b) {
        return Target::sched_insn(a) == Target::sched_insn(b) && a->arg() == b->arg();
    };
    for (bool todo = true; todo;) {
        todo = false;
        for (const auto& [x, jumps] : phis_)
            for (auto [_, a] : jumps) {
                const App* app = nullptr;
                if (auto i = remat_.find(a); i != remat_.end())
                    app = i->second;
                else if (phis_.contains(a))
                    continue;
                else if (is_remat(a) && held(a) && Target::sched_res(root(a)) == a)
                    app = root(a);
                auto [i, changed] = remat_.emplace(x, app);
                if (i->second && !(app && same(i->second, app))) i->second = nullptr, changed = true;
                todo |= changed;
            }
    }
}

// A block with a single predecessor starts with a subset of what is in a register at its end, so only a jump couples.
void Spiller::couple() {
    for (size_t b = 0; b != n_; ++b) {
        auto& w  = w_exit_[b];
        auto pos = size(b);
        for (auto [x, a] : passes_[b]) {
            if (!mphi_.contains(x) || is_lit(a)) continue;
            if (!Target::is_view(a)) {
                if (!mphi_.contains(a)) spill_.emplace(a);
                continue;
            }
            // A view has no slot of its own, so the jump spills it from the register of its value, like a literal.
            // It does so before its own reloads, which may take all registers.
            if (auto v = Target::unview(a); !w.contains(v)) {
                limit(b, w, k_ - 1, size(b));
                w.emplace(v);
                reload(b, pos, v);
            }
            views_[b].emplace_back(x, a);
            reloads_[b].emplace_back();
            ++pos;
        }
        for (auto [x, a] : passes_[b])
            if (auto v = Target::unview(a); !is_lit(a) && w_entry_[target(b)].contains(x) && !w.contains(v))
                reload(b, pos, v);
    }
}

// A spilled parameter of a join stores itself at the jump from a lower loop depth only, if every other argument has a
// slot. Optimistically, so does each parameter that only forwards a slot around a loop.
void Spiller::pair() {
    auto paired = DefSet();
    for (const auto& [x, _] : phis_)
        if (!mphi_.contains(x)) paired.emplace(x);
    auto has_slot
        = [&](const Def* a) { return !is_lit(a) && (spill_.contains(a) || mphi_.contains(a) || paired.contains(a)); };
    for (bool todo = true; todo;) {
        todo = false;
        for (const auto& [x, jumps] : phis_) {
            if (!paired.contains(x)) continue;
            auto s      = target(jumps.front().first);
            auto stores = spill_.contains(x) && w_entry_[s].contains(x);
            if (!std::ranges::all_of(jumps, [&](auto jump) {
                    auto [b, a] = jump;
                    return has_slot(a) || (stores && cfg(b).loop_depth() < cfg(s).loop_depth());
                }))
                paired.erase(x), todo = true;
        }
    }

    auto need = DefSet();
    auto todo = fe::DFSWorklist<DefSet&>(need);
    todo.push(paired | std::views::filter([&](const Def* x) { return spill_.contains(x); }));
    while (!todo.empty())
        for (auto [_, a] : fe::assert_lookup(phis_, todo.pop()))
            if (paired.contains(a)) todo.push(a);

    for (const auto& [x, jumps] : phis_)
        if (need.contains(x)) pairs_[target(jumps.front().first)].emplace_back(x);
}

const Def* Spiller::sched(const Def* f, const Def* x) {
    auto [mem, res] = subst_.world().call<mach::sched>(f, subst_.mem(), x)->projs<2>();
    subst_.set_mem(mem);
    return res;
}

void Spiller::build() {
    for (size_t b = n_; b-- != 0;) { // see BlockRewriter::renew_blocks
        auto dom = block(b).lam->vars(
            [&](const Def* x) { return mphi_.contains(x) ? Target::spill_type(x->type()) : x->type(); });
        for (auto x : pairs_[b])
            dom.emplace_back(Target::spill_type(x->type()));
        subst_.renew(block(b).lam, dom);
    }
    for (size_t b = 0; b != n_; ++b)
        build(b);
}

DefVec Spiller::args(size_t b, const Def2Def& slots) {
    auto s    = target(b);
    auto res  = DefVec();
    auto slot = [&](const Def* a) {
        auto res = fe::lookup(stack_, a);
        return res ? res : spill(subst_.rewrite(a));
    };
    for (auto [x, a] : passes_[b]) {
        if (mphi_.contains(x)) {
            auto spilled = fe::lookup(slots, x);
            res.emplace_back(spilled ? spilled : slot(a));
            continue;
        }
        // A parameter neither in a register nor in memory is dead and may receive anything.
        auto v    = Target::unview(a);
        auto dead = member(v) && !is_lit(v) && (!subst_.version(v) || !w_entry_[s].contains(x));
        res.emplace_back(dead ? subst_.world().lit(x->type(), 0) : subst_.rewrite(a));
    }
    for (auto [x, a] : passes_[b])
        if (std::ranges::contains(pairs_[s], x)) res.emplace_back(slot(a));
    // The memory may have moved on through the spills of literals.
    for (auto& a : res)
        if (target_.is_mem(a)) a = subst_.mem();
    return res;
}

void Spiller::build(size_t b) {
    auto old     = block(b).lam;
    auto new_lam = subst_.fresh(old);
    auto n       = old->num_vars();
    auto m       = new_lam->num_vars();
    subst_.enter(block(b));

    for (size_t i = n; auto x : pairs_[b])
        stack_[x] = new_lam->var(m, i++);
    for (size_t i = 0; i != n; ++i) {
        auto x = old->var(n, i);
        auto y = new_lam->var(m, i);
        if (mphi_.contains(x))
            stack_[x] = y;
        else
            subst_.set_version(x, y);
        if (spill_.contains(x) && !stack_.contains(x)) stack_[x] = spill(y);
    }

    auto reloads = [&](size_t pos) {
        for (auto v : reloads_[b][pos]) {
            if (auto app = remat(v); app && Target::is_flagged(app) && v == Target::sched_flags(app)) {
                // A second `f x` would clobber a register of its own; its flags come from a setter instead.
                auto setter = target_.flags_setter(Target::sched_insn(app), false);
                if (!setter)
                    v->blame("{} backend: no instruction recomputes the flags of `{}`", target_.name(), app).bail();
                subst_.set_version(v, sched(setter, subst_.rewrite(app->arg())));
            } else if (app) {
                auto res = sched(Target::sched_arg(app), subst_.rewrite(app->arg()));
                subst_.set_version(v, is_remat(v) ? Target::reroot(v, app->proj(2, 1), res) : res);
            } else {
                subst_.set_version(v, sched(Target::reload(v->type()), fe::assert_lookup(stack_, v)));
            }
        }
    };

    for (size_t i = 0, e = size(b); i != e; ++i) {
        reloads(i);
        auto insn = block(b).insns[i];
        auto twin = fe::lookup(twins_, insn);
        auto pool = fe::lookup(pools_, insn);
        auto prev = pool ? subst_.version(pool) : nullptr;
        if (pool) subst_.set_version(pool, remat(pool)->arg());
        auto new_app = subst_.rebuild(twin ? twin : insn);
        if (pool) subst_.set_version(pool, prev);
        subst_.set_mem(Target::next_mem(new_app));
        for (auto d : live_.defs(insn)) {
            auto nd = Target::reroot(d, insn, new_app);
            if (!nd) continue;
            subst_.set_version(d, nd);
            if (spill_.contains(d)) stack_[d] = spill(nd);
        }
    }
    auto pos   = size(b);
    auto slots = Def2Def();
    for (auto [x, a] : views_[b]) {
        reloads(pos++);
        slots.emplace(x, spill(subst_.rewrite(a)));
    }
    reloads(pos);

    auto t = block(b).term();
    subst_.set(old, passes_[b].empty() ? subst_.rebuild(t)
                                       : subst_.world().app(subst_.rewrite(t->callee()), args(b, slots)));
    subst_.leave(block(b));
}

/// A parameter of a block to load from a stack slot at its entry.
struct Load {
    Lam* lam;
    const Def* x;
    size_t slot;
};

/// Replaces the parameters @p loads by `load(T, m, s)`, which yields `[mem.M 0, T]`, in order.
Lam* load_params(const Liveness& live, fe::View<Load> loads, const Def* (*load)(const Def*, const Def*, size_t)) {
    if (loads.empty()) return live.fun();
    auto rw = BlockRewriter(live);
    rw.renew_blocks();
    for (auto [lam, x, s] : loads) {
        auto mem    = core::mem_var(lam);
        auto [m, y] = load(x->type(), rw.rewrite(mem), s)->projs<2>();
        rw.map(mem, m);
        rw.map(x, y);
    }
    for (const auto& block : live.blocks())
        rw.set(block.lam, rw.rewrite(block.lam->body()));
    return rw.fun();
}

/// Replaces the last parameters of @p cls that may arrive on the stack by `mach.arg`s until at most @p k remain.
Lam* load_args(const Liveness& live, Liveness::Class cls, size_t k, bool known) {
    auto fun    = live.fun();
    auto member = [&](const Def* x) { return is_value(x, cls, live.target()) && live.is_read(x); };
    auto rest   = size_t(std::ranges::count_if(live.blocks().front().params, member));
    if (rest <= k) return fun;

    auto locs  = arg_locs(live.target(), fun->var(), nullptr);
    auto loads = fe::Vector<Load>();
    for (size_t i = locs.size(); i-- != 0 && rest != k;)
        if (auto [x, loc] = locs[i]; member(x) && (known || loc.stack)) loads.emplace_back(fun, x, i), --rest;
    std::ranges::reverse(loads);
    return load_params(live, loads, [](const Def* type, const Def* m, size_t s) {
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
/// It passes `⊥` for each argument that a known() callee ignores as well.
/// Only the call, tail jump, or return at the end of a block reads the outgoing area or writes the incoming one, so a
/// put may go anywhere in that block.
Lam* store_args(const Liveness& live, const LamMap<Conv>& convs) {
    const auto& t = live.target();
    // Per block, each argument that takes no register and its stack slot, if any.
    auto all = fe::Vector<fe::Vector<std::pair<size_t, std::optional<size_t>>>>();
    for (const auto& block : live.cfg().blocks()) {
        auto& puts = all.emplace_back();
        auto arg   = block.term()->arg();
        if (block.end == CFG::Jump || block.end == CFG::Branch) continue;
        auto conv = block.callee ? fe::lookup(convs, block.callee) : nullptr;
        auto res  = res_slots(t, block.term()->callee());
        for (size_t i = 0;
             auto [x, loc] : block.end == CFG::Return ? ret_locs(t, arg, nullptr) : arg_locs(t, arg, conv)) {
            if (!loc.reg && !t.is_mem(x) && !is_put(x))
                puts.emplace_back(i, loc.stack ? std::optional(res + *loc.stack) : std::nullopt);
            ++i;
        }
    }
    if (std::ranges::all_of(all, [](const auto& puts) { return puts.empty(); })) return live.fun();

    auto rw = BlockRewriter(live);
    auto& w = rw.world();
    rw.renew_blocks();
    for (size_t b = 0; const auto& block : live.blocks()) {
        const auto& puts = all[b++];
        if (puts.empty()) {
            rw.set(block.lam, rw.rewrite(block.lam->body()));
            continue;
        }

        auto term = block.term();
        auto n    = term->num_args();
        auto axm  = block.cfg->end == CFG::Return ? w.annex<put_res>() : w.annex<mach::put>();
        // Where a value is available: 0 at the entry, j + 1 after the j-th instruction.
        auto at = DefMap<size_t>();
        for (auto v : block.live_in)
            at[v] = 0;
        for (auto x : block.params)
            at[x] = 0;
        for (size_t j = 0; j != block.insns.size(); ++j)
            for (auto d : block.defs[j])
                at[d] = j + 1;
        // Inserts the puts of the values that are available at @p pos, npos for any other, after @p mem.
        auto store = [&](size_t pos, const Def* mem) {
            auto m = rw.rewrite(mem);
            for (auto [i, s] : puts) {
                if (!s) continue;
                auto x = term->arg(n, i);
                auto p = fe::lookup(at, x);
                if ((p ? *p : Liveness::npos) == pos)
                    m = w.app(w.app(w.app(axm, x->type()), w.lit_nat(*s)), {m, rw.rewrite(x)});
            }
            rw.map(mem, m);
        };
        store(0, core::mem_var(block.lam));
        for (size_t j = 0; j != block.insns.size(); ++j)
            store(j + 1, Target::next_mem(block.insns[j]));
        store(Liveness::npos, core::mem_def(term->arg()));

        auto args = DefVec(n, [&](size_t i) { return rw.rewrite(term->arg(n, i)); });
        for (auto [i, _] : puts)
            args[i] = w.bot(args[i]->type());
        rw.set(block.lam, w.app(rw.rewrite(term->callee()), args));
    }
    return rw.fun();
}

/// Replaces the parameters of each return continuation that arrive on the stack by `mach.get_res`s at its entry.
Lam* load_results(const Liveness& live) {
    auto loads = fe::Vector<Load>();
    for (const auto& block : live.cfg().blocks())
        if (auto k = block.cont)
            for (auto [x, loc] : ret_locs(live.target(), k->lam->var(), nullptr))
                if (loc.stack) loads.emplace_back(k->lam, x, *loc.stack);
    return load_params(live, loads, [](const Def* type, const Def* m, size_t s) {
        auto& w = type->world();
        return w.app(w.app(w.app(w.annex<get_res>(), type), w.lit_nat(s)), m);
    });
}

} // namespace

std::optional<size_t> arg_k(const Target& target) {
    auto k = target.driver().arg_nat(target.name(), "k");
    if (!k) return {};
    if (*k != 0) return size_t(*k);
    target.driver().log().w("ignoring `-X {}:k=0`", target.name());
    return {};
}

Liveness spill_fun(const Target& t, Lam* fun, const LamMap<Conv>& convs, std::optional<size_t> k, bool known) {
    auto live = Liveness(t, fun);
    auto step = [&](Lam* next) {
        if (next != live.fun()) live = Liveness(t, next);
    };
    step(store_args(live, convs));
    step(load_results(live));
    // Recomputing the flags lengthens the lives of their operands, which the other classes then see.
    for (auto cls : {Liveness::Flags, Liveness::Gpr, Liveness::Vec, Liveness::Mask}) {
        auto n = std::min(k.value_or(Inf), size_t(std::ranges::distance(t.allocatable(cls))));
        if (n == 0 || !live.has(cls)) continue;
        step(load_args(live, cls, n, known));
        step(Spiller(live, convs, cls, n).run());
        assert(std::ranges::all_of(live.blocks(), [&](const auto& block) { return block.max_live[cls] <= n; })
               && "color_fun can only assign registers if at most `k` values are live");
    }
    return live;
}

Lam* Spilling::visit(Lam* fun) { return spill_fun(target(), fun, {}, k_).fun(); }

} // namespace mim::plug::mach
