#include "mim/plug/mach/liveness.h"

#include <algorithm>
#include <ranges>

#include <fe/bitset.h>

#include <mim/tuple.h>
#include <mim/world.h>

namespace mim::plug::mach {

Liveness::Liveness(const Target& target, Lam* fun, bool solve)
    : target_(&target) {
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
        for (auto n : *scc)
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
    auto run    = [this](auto... defs) {
        auto res  = DefVec();
        auto done = DefSet();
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

} // namespace

fe::Vector<ArgLoc> arg_locs(const Target& target, const Def* arg, size_t n, size_t num, const ParamLocs* conv) {
    auto res   = fe::Vector<ArgLoc>(num);
    auto regs  = std::array<size_t, Target::Num_Classes>{};
    auto stack = size_t(0);
    for (size_t i = 0; i != num; ++i) {
        auto a = arg->proj(n, i);
        auto x = Target::strip(a);
        if (target.is_mem(x)) continue;
        if (conv)
            res[i] = (*conv)[i];
        else if (Axm::isa<Sret>(a->type())) // strip() drops the view that makes it one
            res[i].reg = *target.sret_reg();
        else if (Target::is_stk(x))
            push(res[i], x->type(), stack);
        else if (auto cls = target.cls(x); regs[cls] != target.num_arg_regs(cls))
            res[i].reg = target.arg_reg(cls, regs[cls]++);
        else
            push(res[i], x->type(), stack);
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

fe::Vector<std::pair<const Def*, ArgLoc>> ret_locs(const Target& target, const Def* arg, const ParamLocs* conv) {
    auto n    = target.num_values(arg);
    auto locs = conv ? *conv : res_locs(target, arg->type());
    assert(locs.size() == n);
    auto res = fe::Vector<std::pair<const Def*, ArgLoc>>();
    for (size_t i = 0; i != n; ++i)
        if (auto a = arg->proj(n, i); !target.is_mem(Target::strip(a))) res.emplace_back(a, locs[i]);
    return res;
}

ParamLocs param_locs(const Target& target, const Liveness& live, const DefMap<size_t>& regs) {
    auto fun   = live.blocks().front().lam;
    auto n     = fun->num_vars();
    auto res   = ParamLocs(num_params(fun));
    auto stack = fe::Bitset();
    for (const auto& block : live.blocks())
        for (auto insn : block.insns)
            if (Target::isa_sched<mach::arg>(insn)) stack.set(Lit::as<size_t>(insn->arg()));
    auto taken = std::array<fe::Bitset, Target::Num_Classes>{};

    auto moved = fe::Vector<size_t>();
    for (size_t i = 0; i != res.size(); ++i) {
        auto x = fun->var(n, i);
        if (auto r = fe::lookup(regs, x); r && !target.is_mem(x)) {
            if (auto cls = target.cls(x); target.caller_saved(cls, *r))
                res[i].reg = *r, taken[cls].set(*r);
            else
                moved.emplace_back(i);
        }
    }
    for (auto i : moved) {
        auto cls = target.cls(fun->var(n, i));
        auto& t  = taken[cls];
        auto num = target.num_regs(cls);
        auto r   = size_t(0);
        while (r != num && (t.test(r) || !target.caller_saved(cls, r) || target.reserved(cls, r)))
            ++r;
        if (r == num)
            stack.set(i);
        else
            res[i].reg = r, t.set(r);
    }
    for (size_t i = 0, s = 0; i != res.size(); ++i)
        if (stack.test(i)) push(res[i], fun->var(n, i)->type(), s);
    return res;
}

ParamLocs result_locs(const Target& target, const Liveness& live, const DefMap<size_t>& regs) {
    auto fun  = live.blocks().front().lam;
    auto dom  = fun->ret_dom();
    auto res  = res_locs(target, dom);
    auto n    = res.size();
    auto rets = fe::Vector<const Liveness::Block*>();
    for (const auto& block : live.blocks())
        if (block.lam->body()->as<App>()->callee() == fun->ret_var()) rets.emplace_back(&block);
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
            if (auto r = fe::lookup(regs, Target::strip(ret->lam->body()->as<App>()->arg()->proj(n, i)));
                r && free(cls, *r)) {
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
        auto r   = *res[i].reg;
        if (!free(cls, r))
            for (r = 0; !free(cls, r); ++r)
                assert(r + 1 != target.num_regs(cls) && "more caller-saved registers than result registers");
        res[i].reg = r, taken[cls].set(r);
    }
    return res;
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
    for (const auto& block : live().blocks())
        renew(block.lam);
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
