#include "mim/plug/mach/liveness.h"

#include <algorithm>
#include <ranges>

#include <fe/bitset.h>
#include <fe/worklist.h>

#include <mim/tuple.h>
#include <mim/world.h>

namespace mim::plug::mach {

/// Calls @p f for each block, possibly repeatedly, that the jump @p term passes control or a return continuation to.
static void for_each_succ(const App* term, auto f) {
    auto succ = [&](const Def* def) {
        if (auto bb = Lam::isa_mut_basicblock(def); bb && bb->is_set()) f(bb);
    };
    succ(term->callee());
    if (auto ex = term->callee()->isa<Extract>())
        for (auto target : ex->tuple()->projs())
            succ(target);
    for (auto arg : term->args())
        succ(arg);
}

Liveness::Liveness(const Target& target, Lam* fun, bool solve)
    : target_(&target) {
    if (!fun->is_closed()) fun->blame("{} backend: `{}` is no closed function", target_->name(), fun).bail();
    auto reach = LamSet();
    auto todo  = fe::DFSWorklist<LamSet&>(reach);
    for (todo.push(fun); !todo.empty();) {
        auto lam  = todo.pop();
        auto term = lam->body()->isa<App>();
        if (!term) lam->blame("{} backend: `{}` does not end in a jump", target_->name(), lam).bail();
        for_each_succ(term, [&](Lam* bb) {
            if (bb == fun || !bb->is_closed()) todo.push(bb);
        });
    }
    nest_ = std::make_unique<Nest>(fun, Nest::Place::Late);
    order((*nest_)[fun], reach, npos);
    assert(blocks_.size() == reach.size());
    for (size_t i = 0; i != blocks_.size(); ++i)
        chain(i);
    for (size_t i = 0; i != blocks_.size(); ++i)
        values(i);
    for (const auto& block : blocks_) {
        for (auto p : block.params)
            value2index_.emplace(p, value2index_.size());
        for (const auto& ds : block.defs)
            for (auto d : ds)
                value2index_.emplace(d, value2index_.size());
    }

    // A block with live-ins comes after the one block that jumps to it, so one backward pass is exact.
    for (bool todo = true; todo; todo &= solve) {
        todo = false;
        for (size_t i = blocks_.size(); i-- != 0;)
            todo |= flow(blocks_[i]);
    }
    if (!solve)
        for (const auto& block : blocks_) {
            for (auto s : block.targets)
                for (auto v : blocks_[s].live_in)
                    if (!block.live_out.contains(v))
                        blocks_[s]
                            .lam->blame("{} backend: `{}` is not closed over `{}`", target_->name(), blocks_[s].lam, v)
                            .bail();
            for (auto p : block.params)
                if (auto ex = p->isa<Extract>(); ex && ex->tuple() != block.lam->var() && is_read(p))
                    block.lam
                        ->blame("{} backend: `{}` takes `{}` as part of an aggregate", target_->name(), block.lam, p)
                        .bail();
        }

    for (auto& block : blocks_)
        sweep(block);
}

void Liveness::order(const Nest::Node* node, const LamSet& reach, size_t parent) {
    if (auto lam = node->mut()->isa<Lam>(); lam && reach.contains(lam)) {
        lam2block_.emplace(lam, blocks_.size());
        auto& block  = blocks_.emplace_back(lam);
        block.node   = node;
        block.parent = std::exchange(parent, blocks_.size() - 1);
    }
    for (const auto& scc : node->topo())
        for (auto n : *scc)
            order(n, reach, parent);
}

void Liveness::chain(size_t b) {
    auto& block = blocks_[b];
    auto lam    = block.lam;
    auto end    = core::mem_def(block.term()->arg());
    if (!end) lam->blame("{} backend: `{}` has no `mem.M` chain", target_->name(), lam).bail();

    for (auto m = end, begin = core::mem_var(lam); m != begin;) {
        auto node = m->isa<Extract>() ? m->as<Extract>()->tuple() : m;
        auto app  = node->isa<App>();
        auto prev = app ? target_->prev_mem(app) : nullptr;
        if (!prev) m->blame("{} backend: unexpected memory `{}` in `{}`", target_->name(), m, lam).bail();
        block.insns.emplace_back(app);
        m = prev;
    }
    std::ranges::reverse(block.insns);
    for (size_t i = 0; i != block.insns.size(); ++i)
        insn2block_.emplace(block.insns[i], std::pair(b, i));

    for_each_succ(block.term(), [&](Lam* bb) {
        if (auto s = fe::lookup(lam2block_, bb); s && *s != 0) block.targets.emplace_back(*s);
    });
}

bool Liveness::local(const Def* def) const {
    auto root = def;
    while (auto ex = root->isa<Extract>()) {
        if (!Lit::isa(ex->index())) break;
        root = ex->tuple();
    }
    auto var = root->isa<Var>();
    return var ? lam2block_.contains(var->binder()->isa<Lam>()) : insn2block_.contains(root);
}

void Liveness::values(const Def* def, DefVec& res, DefSet& done) const {
    if (def->isa_mut() || def->is_closed() || !done.emplace(def).second) return;

    if (local(def)) {
        if (target_->is_mem(def) || Target::is_stk(def) || def->type()->isa<Pi>()) return;
        if (auto n = target_->num_values(def); n == 1)
            res.emplace_back(def);
        else
            for (size_t i = 0; i != n; ++i)
                values(def->proj(n, i), res, done);
    } else {
        for (auto op : def->ops())
            values(op, res, done);
    }
}

void Liveness::values(size_t b) {
    auto& block = blocks_[b];
    auto done   = DefSet();
    auto run    = [&](auto... defs) {
        auto res = DefVec();
        done.clear();
        (values(defs, res, done), ...);
        return res;
    };

    block.params = run(block.lam->var());
    for (size_t i = 0, e = block.insns.size(); i != e; ++i) {
        auto insn = block.insns[i];
        block.defs.emplace_back(run(insn));
        block.uses.emplace_back(run(insn->callee(), insn->arg()));
        for (auto u : block.uses.back())
            readers_[u].emplace_back(b, i);
    }
    block.term_uses = run(block.lam->body());
    for (auto u : block.term_uses)
        readers_[u].emplace_back(b, npos);
}

bool Liveness::flow(Block& block) {
    block.live_out.clear();
    for (auto s : block.targets)
        block.live_out.insert(blocks_[s].live_in.begin(), blocks_[s].live_in.end());
    auto live = block.backwards([](const Def*) { return true; }, [](size_t, const DefSet&) {});
    for (auto x : block.params)
        live.erase(x);
    if (live.size() == block.live_in.size()) return false;
    block.live_in = std::move(live);
    return true;
}

void Liveness::sweep(Block& block) {
    auto live  = block.live_out;
    auto count = Pressure{};
    for (auto value : live)
        ++count[target_->cls(value)];

    auto gen = [&](Defs values) {
        for (auto value : values)
            if (live.emplace(value).second) ++count[target_->cls(value)];
        for (size_t c = 0; c != Num_Classes; ++c)
            block.max_live[c] = std::max(block.max_live[c], count[c]);
    };
    auto kill = [&](Defs values) {
        for (auto value : values)
            if (live.erase(value)) --count[target_->cls(value)];
    };

    gen(block.term_uses);
    for (size_t i = block.insns.size(); i-- != 0;) {
        const auto& ds = block.defs[i];
        // A dead result occupies a register nonetheless.
        gen(ds);
        kill(ds);
        gen(block.uses[i]);
    }
}

namespace {

/// Puts a value of @p type at the next of the @p stack slots: a `mach.Stk` at its alignment, else aligned to the slots
/// it takes.
void push(ArgLoc& loc, const Def* type, size_t& stack) {
    auto align = size_t(1);
    if (auto stk = Axm::isa<Stk>(type)) {
        auto [size, al] = stk->args<2>([](const Def* n) { return Lit::as<size_t>(n); });
        loc.words       = fe::pad(size, 8) / 8;
        align           = std::max(al / 8, size_t(1));
    } else {
        loc.words = align = num_slots(type);
    }
    loc.stack = stack = fe::pad(stack, align);
    stack += loc.words;
}

/// The first register of class @p cls that a callee may clobber and that is not @p taken, if any.
std::optional<size_t> free_reg(const Target& target, Target::Class cls, const fe::Bitset& taken) {
    for (auto r : target.allocatable(cls))
        if (target.caller_saved(cls, r) && !taken.test(r)) return r;
    return {};
}

fe::Vector<ArgLoc> param_locs(const Liveness& live, const DefMap<size_t>& regs) {
    const auto& target = live.target();
    auto fun           = live.fun();
    auto n             = fun->num_vars();
    auto res           = fe::Vector<ArgLoc>(n - (fun->ret_pi() ? 1 : 0));
    auto stack         = fe::Bitset();
    for (const auto& block : live.blocks())
        for (auto insn : block.insns)
            if (Target::isa_sched<mach::arg>(insn)) stack.set(Lit::as<size_t>(insn->arg()));

    auto taken = std::array<fe::Bitset, Target::Num_Classes>{};
    auto moved = fe::Vector<size_t>();
    for (size_t i = 0; i != res.size(); ++i) {
        auto x = fun->var(n, i);
        if (auto r = fe::lookup(regs, x)) {
            if (auto cls = target.cls(x); target.caller_saved(cls, *r))
                res[i].reg = *r, taken[cls].set(*r);
            else
                moved.emplace_back(i);
        }
    }
    for (auto i : moved) {
        auto cls = target.cls(fun->var(n, i));
        if (auto r = free_reg(target, cls, taken[cls]))
            res[i].reg = *r, taken[cls].set(*r);
        else
            stack.set(i);
    }
    for (size_t i = 0, s = 0; i != res.size(); ++i)
        if (stack.test(i)) push(res[i], fun->var(n, i)->type(), s);
    return res;
}

fe::Vector<ArgLoc> result_locs(const Liveness& live, const DefMap<size_t>& regs) {
    const auto& target = live.target();
    auto dom           = live.fun()->ret_dom();
    auto res           = res_locs(target, dom);
    auto n             = res.size();
    auto rets          = fe::Vector<const Liveness::Block*>();
    for (const auto& block : live.blocks())
        if (returns(live, block)) rets.emplace_back(&block);
    std::ranges::stable_sort(rets, std::greater{}, [](const Liveness::Block* b) { return b->node->loop_depth(); });

    auto taken = std::array<fe::Bitset, Target::Num_Classes>{};
    auto free  = [&](Target::Class cls, size_t r) {
        return !taken[cls].test(r) && target.caller_saved(cls, r) && !target.reserved(cls, r);
    };
    auto rest = fe::Vector<size_t>();
    for (size_t i = 0; i != n; ++i) {
        if (!res[i].reg) continue;
        auto cls  = target.type_cls(dom->proj(n, i));
        auto pick = std::optional<size_t>();
        for (auto ret : rets)
            if (auto r = fe::lookup(regs, Target::strip(ret->term()->arg()->proj(n, i))); r && free(cls, *r)) {
                pick = *r;
                break;
            }
        if (pick)
            res[i].reg = *pick, taken[cls].set(*pick);
        else
            rest.emplace_back(i);
    }
    for (auto i : rest) {
        auto cls = target.type_cls(dom->proj(n, i));
        auto& r  = res[i].reg;
        if (!free(cls, *r)) r = free_reg(target, cls, taken[cls]);
        assert(r && "more caller-saved registers than result registers");
        taken[cls].set(*r);
    }
    return res;
}

} // namespace

Conv::Conv(const Liveness& live, const DefMap<size_t>& regs, bool own_results)
    : params(param_locs(live, regs)) {
    if (own_results)
        results = result_locs(live, regs);
    else if (live.fun()->ret_pi())
        results = res_locs(live.target(), live.fun()->ret_dom());
}

Locs arg_locs(const Target& target, const Def* arg, const Conv* conv) {
    auto res   = Locs();
    auto regs  = std::array<size_t, Target::Num_Classes>{};
    auto stack = size_t(0);
    for (size_t i = 0, n = target.num_values(arg); i != n; ++i) {
        auto a = arg->proj(n, i);
        if (i + 1 == n && Pi::isa_basicblock(a->type())) break;
        auto& loc = res.emplace_back(a, ArgLoc()).second;
        auto x    = Target::strip(a);
        if (target.is_mem(x)) continue;
        if (conv)
            loc = conv->params[i];
        else if (Axm::isa<Sret>(a->type())) // strip() drops the view that makes it one
            loc.reg = *target.sret_reg();
        else if (auto cls = target.cls(x); !Target::is_stk(x) && regs[cls] != target.num_arg_regs(cls))
            loc.reg = target.arg_reg(cls, regs[cls]++);
        else
            push(loc, x->type(), stack);
    }
    return res;
}

fe::Vector<ArgLoc> res_locs(const Target& target, const Def* dom) {
    auto n     = target.is_vec(dom) ? 1 : dom->num_projs();
    auto res   = fe::Vector<ArgLoc>(n);
    auto regs  = std::array<size_t, Target::Num_Classes>{};
    auto stack = size_t(0);
    for (size_t i = 0; i != n; ++i) {
        auto type = dom->proj(n, i);
        if (Axm::isa<core::M>(type)) continue;
        if (auto cls = target.type_cls(type); regs[cls] != target.num_ret_regs(cls))
            res[i].reg = target.ret_reg(cls, regs[cls]++);
        else
            push(res[i], type, stack);
    }
    return res;
}

Locs ret_locs(const Target& target, const Def* arg, const Conv* conv) {
    auto locs = conv ? conv->results : res_locs(target, arg->type());
    auto n    = locs.size();
    assert(n == target.num_values(arg));
    return Locs(n, [&](size_t i) { return std::pair(arg->proj(n, i), locs[i]); });
}

Lam* BlockRewriter::renamed(Lam* lam, Lam* new_lam) {
    new_lam->set(lam->dbg_key());
    if (auto var = lam->has_var()) {
        auto n = lam->num_vars(), m = new_lam->num_vars();
        new_lam->var()->set(var->dbg_key());
        for (size_t i = 0; i != n; ++i)
            new_lam->var(m, i)->set(lam->var(n, i)->dbg_key());
    }
    return fresh_[lam] = new_lam;
}

Lam* BlockRewriter::rewrite_blocks() {
    renew_blocks();
    for (const auto& block : live().blocks())
        set(block.lam, rewrite(block.lam->body()));
    return fun();
}

const Def* BlockRewriter::rewrite(const Def* def) {
    if (auto lam = def->isa_mut<Lam>())
        if (auto new_lam = fe::lookup(fresh_, lam)) return new_lam;
    if (auto var = def->isa<Var>()) {
        // A block whose only parameter is its memory has that memory as its Var, which store_args() maps.
        if (auto res = lookup(var)) return res;
        if (auto lam = var->binder()->isa_mut<Lam>())
            if (auto new_lam = fe::lookup(fresh_, lam)) return new_lam->var();
        return def;
    }
    if (def->isa_mut() || def->is_closed()) return def;
    return Rewriter::rewrite(def);
}

const Def* Assign::rewrite(const Def* def) {
    auto& w = world();
    if (def->isa_mut() || def->is_closed()) return BlockRewriter::rewrite(def);
    if (target().is_in(def)) {
        auto app = def->as<App>();
        return w.app(rewrite(app->callee()), raw(app->arg()));
    }
    if (live().local(def)) {
        if (auto r = fe::lookup(regs_, def)) return target().in(target().cls(def), *r, raw(def));
        // A tuple of values, e.g. the whole variable of a block or an instruction, is used through its projections.
        if (auto n = target().num_values(def); n > 1) {
            auto projs = def->projs(n);
            if (std::ranges::any_of(projs,
                                    [&](const Def* d) { return regs_.contains(d) || target().num_values(d) > 1; }))
                return rewrite_projs(def);
        }
        return raw(def);
    }
    return BlockRewriter::rewrite(def);
}

const Def* Assign::raw(const Def* def) {
    if (auto ex = def->isa<Extract>()) return world().extract(raw(ex->tuple()), ex->index());
    return BlockRewriter::rewrite(def);
}

} // namespace mim::plug::mach
