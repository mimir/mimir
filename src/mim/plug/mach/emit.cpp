#include "mim/plug/mach/emit.h"

#include <bit>
#include <ranges>

#include "mim/plug/mach/liveness.h"

namespace mim::plug::mach {

namespace {

/// Assigns each spilled value its first slot and yields how many slots they take and the widest alignment in bytes.
/// A memory φ shares its argument's slot unless their groups interfere.
/// Groups take the lowest free slots in definition order, which is optimal on the chordal graph of single-slot values.
/// A group of 2, 4, or 8 slots starts at a multiple of its size.
std::tuple<DefMap<size_t>, size_t, size_t> spill_slots(const Target& target, const Liveness& live) {
    auto keep      = [&](const Def* v) { return target.cls(v) == Target::Stack; };
    auto interfere = DefMap<DefSet>();
    for (const auto& block : live.blocks())
        interferences(live, block, keep, [&](const Def* a, const Def* b) {
            interfere[a].emplace(b);
            interfere[b].emplace(a);
        });

    auto root    = Def2Def();
    auto members = DefMap<DefVec>();
    auto order   = DefVec();
    auto find    = [&](const Def* v) {
        auto [i, ins] = root.emplace(v, v);
        if (ins) members[v] = {v}, order.emplace_back(v);
        while (root[v] != v)
            v = root[v];
        return v;
    };
    auto unite = [&](const Def* a, const Def* b) {
        a = find(a), b = find(b);
        if (a == b) return;
        for (auto x : members[a])
            if (auto is = fe::lookup(interfere, x))
                for (auto y : members[b])
                    if (is->contains(y)) return;
        root[b]  = a;
        auto& ms = members[a];
        ms.insert(ms.end(), members[b].begin(), members[b].end());
        members.erase(b);
    };

    for (const auto& block : live.blocks()) {
        for (auto x : block.params)
            if (keep(x)) find(x);
        for (auto insn : block.insns)
            for (auto d : live.defs(insn))
                if (keep(d)) find(d);
        auto term = block.lam->body()->as<App>();
        for_each_succ(term, [&](Lam* s) {
            auto n = s->num_vars();
            if (term->num_args() != n) return;
            for (size_t i = 0; i != n; ++i)
                if (auto x = s->var(n, i), a = term->arg(n, i); keep(x) && live.local(a) && keep(a)) unite(x, a);
        });
    }

    auto slots   = DefMap<size_t>();
    size_t num   = 0;
    size_t align = 16;
    auto used    = fe::Vector<std::pair<size_t, size_t>>();
    for (auto v : order) {
        auto ms = fe::lookup(members, v);
        if (!ms) continue;
        size_t size = 0;
        used.clear();
        for (auto x : *ms) {
            size = std::max(size, mach::num_slots(x->type()));
            if (auto is = fe::lookup(interfere, x))
                for (auto y : *is)
                    if (auto first = fe::lookup(slots, y))
                        used.emplace_back(*first, *first + mach::num_slots(y->type()));
        }
        auto al = std::has_single_bit(size) ? size : 1;
        align   = std::max(align, 8 * al);
        std::ranges::sort(used);
        size_t first = 0;
        for (auto [b, e] : used) {
            if (first + size <= b) break;
            if (first < e) first = size_t(fe::pad(e, al));
        }
        for (auto x : *ms)
            slots[x] = first;
        num = std::max(num, first + size);
    }
    return {std::move(slots), num, align};
}

void collect(const Def* def, DefSet& done, DefMap<size_t>& regs) {
    if (def->isa_mut() || def->is_closed() || Target::is_mem(def) || !done.emplace(def).second) return;
    if (Target::is_in(def)) {
        regs.emplace(Target::strip(def), Target::in_reg(def));
        return;
    }
    for (auto op : def->ops())
        collect(op, done, regs);
}

DefMap<size_t> collect(const Liveness& live) {
    auto regs = DefMap<size_t>();
    auto done = DefSet();
    for (const auto& b : live.blocks()) {
        for (auto insn : b.insns) {
            collect(insn->callee(), done, regs);
            collect(insn->arg(), done, regs);
        }
        collect(b.lam->body(), done, regs);
    }
    return regs;
}

} // namespace

const ParamRegs* Emitter::params(Lam* lam) {
    if (!emit_.known().contains(lam)) return nullptr;
    auto res = fe::lookup(emit_.params(), lam);
    assert(res && "a known function is emitted before its callers");
    return res;
}

/// Sequentializes the parallel copies @p moves between registers and @p slot_moves between spill slots.
void Emitter::parallel(Moves moves, fe::Vector<std::pair<size_t, size_t>> slot_moves) {
    std::erase_if(slot_moves, [](auto m) { return m.first == m.second; });
    for (auto [_, from] : slot_moves)
        push_slot(from);
    for (auto [to, _] : slot_moves | std::views::reverse)
        pop_slot(to);

    auto imms = Moves();
    for (auto& m : moves)
        if (m.second.imm) imms.emplace_back(m);
    std::erase_if(moves, [](const auto& m) { return m.second.imm || m.first == m.second.reg; });

    while (!moves.empty()) {
        auto free = std::ranges::find_if(moves, [&](const auto& m) {
            return std::ranges::none_of(moves, [&](const auto& n) { return n.second.reg == m.first; });
        });
        if (free != moves.end()) {
            move(free->first, free->second.reg, free->second.bits);
            moves.erase(free);
            continue;
        }
        // Only cycles are left.
        auto [d, s] = moves.back();
        moves.pop_back();
        auto next   = std::ranges::find(moves, d, [](const auto& m) { return m.second.reg; });
        auto bits_d = next != moves.end() ? next->second.bits : 0;
        if (auto tmp = scratch(d.cls)) {
            move(*tmp, d, bits_d);
            for (auto& [_, from] : moves)
                if (from.reg == d) from.reg = *tmp;
            move(d, s.reg, s.bits);
        } else {
            swap(s.reg, d, std::max(s.bits, bits_d));
            for (auto& [_, from] : moves)
                if (from.reg == d)
                    from.reg = s.reg;
                else if (from.reg == s.reg)
                    from.reg = d;
            std::erase_if(moves, [](const auto& m) { return m.first == m.second.reg; });
        }
    }

    for (auto [dst, s] : imms)
        mov_imm(dst, s.imm);
}

std::pair<Moves, Emitter::SlotMoves> Emitter::moves(Lam* target, const Def* arg) {
    auto moves      = Moves();
    auto slot_moves = SlotMoves();
    auto n          = target->num_vars();
    for (size_t i = 0; i != n; ++i) {
        auto x = target->var(n, i);
        auto a = arg->proj(n, i);
        if (Target::is_mem(x)) continue;
        if (auto cls = target_.cls(x); cls == Target::Stack) {
            if (auto from = spill_slot(a), to = spill_slot(x); from != to)
                for (size_t k = 0, e = mach::num_slots(x->type()); k != e; ++k)
                    slot_moves.emplace_back(to + k, from + k);
        } else if (auto r = fe::lookup(regs_, x)) {
            if (auto src = source(a); src.imm || src.reg != Reg{*r, cls}) moves.emplace_back(Reg{*r, cls}, src);
        }
    }
    return {std::move(moves), std::move(slot_moves)};
}

void Emitter::copy(Lam* target, const Def* arg) {
    auto [moves, slot_moves] = this->moves(target, arg);
    parallel(std::move(moves), std::move(slot_moves));
}

void Emitter::enter(const Liveness::Block& block) {
    if (flags_ && !block.live_in.contains(flags_)) flags_ = nullptr;
}

void Emitter::jump(Lam* target) {
    target = forward(target);
    if (target != next_) jmp(label(target));
}

std::array<size_t, Target::Num_Classes> Emitter::pass(const Def* arg, size_t num_args, const ParamRegs* conv) {
    auto n     = target_.num_values(arg);
    auto locs  = arg_locs(target_, arg, n, num_args, conv);
    auto moves = Moves();
    auto num   = std::array<size_t, Target::Num_Classes>{};
    for (size_t i = 0; i != num_args; ++i) {
        auto x   = arg->proj(n, i);
        auto cls = target_.cls(Target::strip(x));
        if (locs[i].stack) arg->blame("{} backend: too many arguments are not supported yet", backend()).bail();
        if (auto r = locs[i].reg) moves.emplace_back(Reg{*r, cls}, source(x)), ++num[cls];
    }
    parallel(std::move(moves), {});
    return num;
}

void Emitter::call(Lam* callee, const Def* arg) {
    auto n    = arg->num_projs();
    auto conv = params(callee);
    auto num  = pass(arg, n - 1, conv);
    if (!conv) to_abi(widest_vec(arg->type()));
    call_insn(symbol(callee), conv ? std::nullopt : std::optional(num));
    clobber_flags();

    auto ret = arg->proj(n, n - 1);
    if (ret == ret_) return epilogue();

    auto k    = Lam::isa_mut_basicblock(ret);
    auto back = Moves();
    for (auto [x, loc] : ret_locs(target_, k->var())) {
        auto cls = target_.cls(x);
        if (auto r = fe::lookup(regs_, x))
            back.emplace_back(Reg{*r, cls}, Src{.reg = {loc, cls}, .bits = target_.value_bits(x)});
    }
    parallel(std::move(back), {});
    jump(k);
}

void Emitter::insn(const App* app) {
    if (Axm::isa<sched>(app)) {
        auto f   = Target::sched_insn(app);
        auto res = app->proj(2, 1);
        if (Axm::isa<mach::spill, 1>(f)) return spill(source(app->arg()), app->arg()->type(), spill_slot(res));
        if (Axm::isa<mach::reload, 1>(f))
            return reload(Reg{def_reg(res), target_.cls(res)}, res->type(), spill_slot(app->arg()));
    } else if (Axm::isa<slot>(app)) {
        return slot_addr(def_reg(app->proj(2, 1)), fe::assert_lookup(areas_, app));
    }

    auto c = target_.constraint(app);
    for (auto op : c.ops)
        if (target_.cls(op) == Target::Flags) use_flags(op);
    if (c.clobbers_flags) clobber_flags();
    step(app);
    if (Axm::isa<sched>(app)) {
        auto res = Target::sched_flags(app);
        if (target_.cls(res) == Target::Flags) set_flags(res);
    }
}

void Emitter::block(Lam* lam, const fe::Vector<const App*>& insns) {
    for (auto app : insns)
        insn(app);

    auto term   = lam->body()->as<App>();
    auto arg    = term->arg();
    auto callee = term->callee();
    if (callee == ret_) {
        auto moves = Moves();
        for (auto [a, loc] : ret_locs(target_, arg))
            moves.emplace_back(Reg{loc, target_.cls(Target::strip(a))}, source(a));
        parallel(std::move(moves), {});
        epilogue();
    } else if (auto f = Lam::isa_mut_returning(callee)) {
        call(f, arg);
    } else if (auto ex = callee->isa<Extract>()) {
        auto targets = ex->tuple();
        if (targets->num_projs() != 2)
            lam->blame("{} backend: only two-way branches are supported yet", backend()).bail();
        auto [e, t] = targets->projs<2>([](const Def* d) { return Lam::isa_mut_basicblock(d); });
        if (!e || !t) lam->blame("{} backend: `{}` branches to something other than blocks", backend(), lam).bail();
        auto c = ex->index();
        // Branch away from the block that comes next, else into the deeper loop, whose iterations skip the jump.
        auto depth = [&](Lam* bb) {
            auto b = live_->block(forward(bb));
            return b ? b->node->loop_depth() : 0;
        };
        auto flip  = forward(t) == next_ ? forward(e) != next_ : forward(e) != next_ && depth(e) > depth(t);
        auto taken = label(forward(flip ? e : t));
        if (auto cond = target_.isa_cond(callee)) {
            use_flags(cond->arg());
            auto cc = cond->axm()->sub();
            branch_cc(flip ? target_.negate_cc(cc) : cc, taken);
        } else if (Lit::isa(c)) {
            c->blame("{} backend: a branch on the literal `{}`", backend(), c).bail();
        } else {
            branch_if(use_reg(c), taken, flip);
        }
        jump(flip ? t : e);
    } else if (auto bb = Lam::isa_mut_basicblock(callee); bb && live_->block(bb)) {
        copy(bb, arg);
        if (auto to = forward(bb); to != next_ && layout_.dup.contains(to)) {
            enter(*live_->block(to));
            block(to, live_->block(to)->insns);
        } else {
            jump(bb);
        }
    } else if (bb) {
        // Another function or a bodyless one; this function's frame is dead from here on.
        auto conv = params(bb);
        pass(arg, target_.num_values(arg), conv);
        if (!conv) to_abi(widest_vec(arg->type()));
        leave();
        jmp(symbol(bb));
    } else {
        lam->blame("{} backend: cannot emit the jump to `{}`", backend(), callee).bail();
    }
}

void Emitter::run(bool global) {
    auto live                                 = Liveness(target_, fun_);
    live_                                     = &live;
    std::tie(slots_, num_slots_, slot_align_) = spill_slots(target_, live);
    for (const auto& b : live.blocks()) {
        for (auto insn : b.insns) {
            if (!Axm::isa<slot>(insn)) continue;
            auto n = size_t((nat(insn->callee()->as<App>()->arg()) + 7) / 8);
            if (n > 1) num_slots_ = size_t(fe::pad(num_slots_, 2));
            areas_[insn] = num_slots_;
            num_slots_ += n;
        }
        if (Lam::isa_mut_returning(b.lam->body()->as<App>()->callee())) calls_ = true;
    }

    regs_ = collect(live);
    for (const auto& b : live.blocks())
        for (auto insn : b.insns)
            for (auto [j, r] : target_.constraint(insn).results)
                regs_.emplace(Target::result(insn, j), r);
    for (auto [def, _] : regs_)
        if (target_.cls(def) == Target::Vec) widest_vec_ = std::max(widest_vec_, vec_width(def->type()));
    auto used = std::array<fe::Vector<bool>, Target::Num_Classes>{};
    for (size_t c = 0; c != Target::Num_Classes; ++c)
        used[c].resize(target_.num_regs(Target::Class(c)));
    for (auto [def, r] : regs_)
        if (auto& u = used[target_.cls(def)]; r < u.size()) u[r] = true;
    for (size_t c = 0; c != Target::Num_Classes; ++c) {
        auto cls = Target::Class(c);
        for (size_t r = 0; r != used[c].size(); ++r)
            if (used[c][r] && !target_.caller_saved(cls, r) && !target_.reserved(cls, r)) saved_[c].emplace_back(r);
    }

    auto skip = LamSet();
    for (const auto& b : live.blocks() | std::views::drop(1)) {
        auto term = b.lam->body()->as<App>();
        auto bb   = Lam::isa_mut_basicblock(term->callee());
        if (b.insns.empty() && bb && live.block(bb)) {
            auto [moves, slot_moves] = this->moves(bb, term->arg());
            if (moves.empty() && slot_moves.empty()) skip.emplace(b.lam);
        }
    }
    layout_ = layout(live, skip);

    auto n     = fun_->num_vars();
    auto moves = Moves();
    if (emit_.known().contains(fun_)) emit_.params()[fun_] = param_regs(target_, fun_, regs_);
    auto locs  = arg_locs(target_, fun_->var(), n, num_params(fun_), params(fun_));
    auto loads = fe::Vector<std::tuple<Reg, const Def*, size_t>>();
    for (size_t i = 0; i != locs.size(); ++i) {
        auto x = fun_->var(n, i);
        auto r = fe::lookup(regs_, x);
        if (!r) continue;
        auto cls = target_.cls(x);
        if (auto a = locs[i].reg)
            moves.emplace_back(Reg{*r, cls}, Src{.reg = {*a, cls}, .bits = target_.value_bits(x)});
        else if (auto s = locs[i].stack)
            loads.emplace_back(Reg{*r, cls}, x->type(), *s);
    }
    parallel(std::move(moves), {});
    // The argument registers are free once their parameters are in place.
    for (auto [dst, type, i] : loads) {
        if (mach::num_slots(type) != 1)
            fun()->blame("{} backend: a vector argument on the stack is not supported", backend()).bail();
        load_arg(dst, type, i);
    }

    const auto& order = layout_.order;
    for (size_t i = 0; i != order.size(); ++i) {
        auto b = order[i];
        next_  = i + 1 != order.size() ? order[i + 1]->lam : nullptr;
        if (i != 0) label_here(label(b->lam));
        enter(*b);
        block(b->lam, b->insns);
    }

    auto sym = symbol(fun_);
    if (global) std::println(os_, "\t.globl {}", sym);
    if (Target::is_elf()) std::println(os_, "\t.type {}, {}", sym, function_type());
    std::println(os_, "{}:", sym);
    prologue(os_);
    os_ << body_.view();
    if (Target::is_elf()) std::println(os_, "\t.size {}, .-{}", sym, sym);
}

void mim_mach_emit(Emitter& emitter, bool global) { emitter.run(global); }

} // namespace mim::plug::mach
