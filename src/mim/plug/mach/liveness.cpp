#include "mim/plug/mach/liveness.h"

#include <deque>
#include <ranges>

#include <mim/tuple.h>
#include <mim/world.h>

namespace mim::plug::mach {

Liveness::Liveness(const FunPhase& phase, Lam* fun, bool solve)
    : target_(&phase.target()) {
    if (!fun->is_closed()) fun->blame("{} backend: `{}` is no closed function", target_->name(), fun).bail();
    auto reach = LamSet{fun};
    for (auto todo = fe::Vector<Lam*>{fun}; !todo.empty();) {
        auto lam  = todo.back();
        auto term = lam->body()->isa<App>();
        todo.pop_back();
        if (!term) lam->blame("{} backend: `{}` does not end in a jump", target_->name(), lam).bail();
        for_each_succ(term, [&](Lam* bb) {
            if ((bb == fun || !bb->is_closed()) && reach.emplace(bb).second) todo.emplace_back(bb);
        });
    }
    nest_ = std::make_unique<Nest>(fun, Nest::Place::Late);
    order(nest()[fun], reach, npos);
    assert(blocks_.size() == reach.size());
    for (size_t i = 0; i != blocks_.size(); ++i)
        chain(i, fun);
    for (auto& block : blocks_)
        values(block);

    // A block with live-ins comes after the one block that jumps to it, so one backward pass is exact.
    for (bool todo = true; todo; todo &= solve) {
        todo = false;
        for (size_t i = blocks_.size(); i-- != 0;)
            todo |= flow(blocks_[i]);
    }
    if (!solve)
        for (const auto& block : blocks_)
            for (auto s : block.targets)
                for (auto v : blocks_[s].live_in)
                    if (!block.live_out.contains(v))
                        blocks_[s]
                            .lam->blame("{} backend: `{}` is not closed over `{}`", target_->name(), blocks_[s].lam, v)
                            .bail();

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
        for (auto n : sorted(*scc))
            order(n, reach, parent);
}

void Liveness::chain(size_t b, Lam* fun) {
    auto lam  = blocks_[b].lam;
    auto term = lam->body()->as<App>();

    const Def* end = nullptr;
    for (auto arg : term->args())
        if (target_->is_mem(arg)) end = arg;
    if (!end) lam->blame("{} backend: `{}` has no `mem.M` chain", target_->name(), lam).bail();

    auto insns = fe::Vector<const App*>();
    for (auto m = end; !(m->isa<Extract>() && m->as<Extract>()->tuple() == lam->var()) && m != lam->var();) {
        auto node = m->isa<Extract>() ? m->as<Extract>()->tuple() : m;
        auto app  = node->isa<App>();
        auto prev = app ? target_->prev_mem(app) : nullptr;
        if (!prev) m->blame("{} backend: unexpected memory `{}` in `{}`", target_->name(), m, lam).bail();
        insns.emplace_back(app);
        m = prev;
    }
    std::ranges::reverse(insns);
    for (size_t i = 0; i != insns.size(); ++i)
        insn2block_.emplace(insns[i], std::pair(b, i));
    blocks_[b].insns = std::move(insns);

    for_each_succ(term, [&](Lam* bb) {
        if (bb == fun || !bb->is_closed()) blocks_[b].targets.emplace_back(lam2block_[bb]);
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
    if (def->isa_mut() || !done.emplace(def).second) return;

    if (local(def)) {
        if (target_->is_mem(def) || def->type()->isa<Pi>()) return;
        if (auto n = def->num_projs(); n == 1)
            res.emplace_back(def);
        else
            for (size_t i = 0; i != n; ++i)
                values(def->proj(n, i), res, done);
    } else {
        for (auto op : def->ops())
            values(op, res, done);
    }
}

void Liveness::values(Block& block) {
    auto run = [this](auto... defs) {
        auto res  = DefVec();
        auto done = DefSet();
        (values(defs, res, done), ...);
        return res;
    };

    block.params = run(block.lam->var());
    for (auto insn : block.insns) {
        block.defs.emplace_back(run(insn));
        block.uses.emplace_back(run(insn->callee(), insn->arg()));
    }
    auto term = block.lam->body()->as<App>();
    auto ex   = term->callee()->isa<Extract>();
    if (auto cc = ex ? target_->isa_sched_cc(ex->index()) : nullptr)
        block.term_uses = run(cc->arg());
    else
        block.term_uses = run(term);
}

bool Liveness::flow(Block& block) {
    auto live = DefSet();
    for (auto s : block.targets)
        live.insert(blocks_[s].live_in.begin(), blocks_[s].live_in.end());
    block.live_out = live;
    live.insert(block.term_uses.begin(), block.term_uses.end());
    for (size_t i = block.insns.size(); i-- != 0;) {
        for (auto d : block.defs[i])
            live.erase(d);
        live.insert(block.uses[i].begin(), block.uses[i].end());
    }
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

    auto gen = [&](const DefVec& values) {
        for (auto value : values)
            if (live.emplace(value).second) ++count[target_->cls(value)];
        for (size_t c = 0; c != Num_Classes; ++c)
            block.max_live[c] = std::max(block.max_live[c], count[c]);
    };
    auto kill = [&](const DefVec& values) {
        for (auto value : values)
            if (live.erase(value)) --count[target_->cls(value)];
    };

    gen(block.term_uses);
    for (size_t i = block.insns.size(); i-- != 0;) {
        const auto& ds = block.defs[i];
        // A dead result occupies a register nonetheless, unless it is a condition that only a branch consumes.
        if (!target_->is_sched_cc(block.insns[i])) gen(ds);
        kill(ds);
        gen(block.uses[i]);
    }
}

namespace {

/// The block that @p block should fall through to; @p ret is the return continuation of its function.
Lam* fall_through(const Liveness::Block& block, const Def* ret) {
    auto term   = block.lam->body()->as<App>();
    auto callee = term->callee();
    if (callee == ret) return nullptr;
    if (Lam::isa_mut_returning(callee)) {
        auto k = term->arg(term->num_args(), term->num_args() - 1);
        return k == ret ? nullptr : Lam::isa_mut_basicblock(k);
    }
    if (auto select = Select(callee)) return Lam::isa_mut_basicblock(select.ff());
    return Lam::isa_mut_basicblock(callee);
}

} // namespace

fe::Vector<const Liveness::Block*> layout(const Liveness& live, const LamMap<Lam*>& forward) {
    auto ret    = live.blocks().front().lam->ret_var();
    auto order  = fe::Vector<const Liveness::Block*>();
    auto placed = LamSet();
    auto fwd    = [&](Lam* lam) {
        auto i = forward.find(lam);
        return i == forward.end() ? lam : i->second;
    };
    for (auto queue = std::deque<Lam*>{live.blocks().front().lam}; !queue.empty(); queue.pop_front()) {
        for (auto lam = queue.front(); lam && placed.emplace(lam).second;) {
            auto b = live.block(lam);
            order.emplace_back(b);
            for (auto s : b->targets)
                queue.emplace_back(fwd(live.blocks()[s].lam));
            lam = fall_through(*b, ret);
            if (lam && !live.block(lam)) lam = nullptr;
            if (lam) lam = fwd(lam);
        }
    }
    return order;
}

fe::Vector<ArgLoc> arg_locs(const Target& target, const Def* arg, size_t n, size_t num, const ParamRegs* conv) {
    auto res   = fe::Vector<ArgLoc>(num);
    auto regs  = std::array<size_t, Target::Num_Classes>{};
    auto stack = size_t(0);
    for (size_t i = 0; i != num; ++i) {
        auto x = Target::strip(arg->proj(n, i));
        if (target.is_mem(x)) continue;
        if (conv)
            res[i].reg = (*conv)[i];
        else if (auto cls = target.cls(x); regs[cls] != target.num_arg_regs(cls))
            res[i].reg = target.arg_reg(cls, regs[cls]++);
        else
            res[i].stack = stack++;
    }
    return res;
}

ParamRegs param_regs(const Target& target, Lam* fun, const DefMap<size_t>& regs) {
    auto n     = fun->num_vars();
    auto res   = ParamRegs(num_params(fun));
    auto taken = std::array<fe::Vector<bool>, Target::Num_Classes>{};
    for (size_t c = 0; c != Target::Num_Classes; ++c)
        taken[c].resize(target.num_regs(Target::Class(c)));

    auto moved = fe::Vector<size_t>();
    for (size_t i = 0; i != res.size(); ++i) {
        auto x = fun->var(n, i);
        if (auto r = fe::lookup(regs, x); r && !target.is_mem(x)) {
            if (auto cls = target.cls(x); target.caller_saved(cls, *r))
                res[i] = *r, taken[cls][*r] = true;
            else
                moved.emplace_back(i);
        }
    }
    for (auto i : moved) {
        auto cls = target.cls(fun->var(n, i));
        auto& t  = taken[cls];
        auto r   = size_t(0);
        while (r != t.size() && (t[r] || !target.caller_saved(cls, r) || target.reserved(cls, r)))
            ++r;
        if (r == t.size()) fun->blame("{} backend: too many arguments are not supported yet", target.name()).bail();
        res[i] = r, t[r] = true;
    }
    return res;
}

void rewrite_blocks(const Liveness& live, Rewriter& rw) {
    for (const auto& block : live.blocks()) {
        auto lam    = block.lam;
        auto filter = rw.rewrite(lam->filter());
        auto body   = rw.rewrite(lam->body());
        lam->unset()->set(filter, body);
    }
}

const Def* Assign::rewrite(const Def* def) {
    auto& w = world();
    if (def->isa_mut() || def->is_closed()) return def;
    if (live_.target().is_in(def)) {
        auto app = def->as<App>();
        return w.app(rewrite(app->callee()), raw(app->arg()));
    }
    if (live_.local(def)) {
        if (auto r = fe::lookup(regs_, def)) return live_.target().in(live_.target().cls(def), *r, raw(def));
        // A tuple of values, e.g. the whole variable of a block or an instruction, is used through its projections.
        if (auto projs = def->projs(); projs.size() > 1 && std::ranges::any_of(projs, [&](const Def* d) {
                                           return regs_.contains(d) || d->num_projs() > 1;
                                       })) {
            auto ops = DefVec();
            for (auto d : projs)
                ops.emplace_back(rewrite(d));
            return w.tuple(ops);
        }
        return raw(def);
    }
    return Rewriter::rewrite(def);
}

const Def* Assign::raw(const Def* def) {
    if (auto ex = def->isa<Extract>()) return world().extract(raw(ex->tuple()), ex->index());
    if (def->isa<Var>()) return def;
    return Rewriter::rewrite(def);
}

} // namespace mim::plug::mach
