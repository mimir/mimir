#include "mim/plug/mach/emit.h"

#include <bit>
#include <ranges>

#include "mim/plug/mach/liveness.h"

namespace mim::plug::mach {

namespace {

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
        collect(b.term(), done, regs);
    }
    return regs;
}

/// The `w` of the instruction `cont w k`.
const Def* cont_word(const App* insn) { return Target::sched_insn(insn)->as<App>()->decurry()->arg(); }

bool is_spill(const App* app) { return Target::isa_sched<mach::spill>(app); }

/// Does anything but the address operand of a load or store, such as a call, read the address @p p of a `slot`?
bool escapes(const Liveness& live, const Def* p) {
    return std::ranges::any_of(live.readers(p), [&](Liveness::Read read) {
        if (read.insn == Liveness::npos) return true;
        auto insn = live.blocks()[read.block].insns[read.insn];
        return !live.target().is_mem_insn(insn) || std::ranges::any_of(insn->args(), [p](const Def* arg) {
            return !Axm::isa<Addr>(arg->type()) && Target::strip(arg) == p;
        });
    });
}

} // namespace

// A memory φ shares its argument's slot unless their groups interfere.
// Groups take the lowest free slots in definition order, which is optimal on the chordal graph of single-slot values.
// A group of 2, 4, or 8 slots starts at a multiple of its size, an area of several slots at a multiple of 2.
// Nothing tells how long an area's address lives, so it interferes with everything.
// Areas go last, so that the values' slots stay within an 8-bit displacement.
void Emitter::lay_out(const Liveness& live) {
    auto keep      = [&](const Def* v) { return target_.cls(v) == Target::Stack; };
    auto key       = [&](const Def* v) { return keep(v) ? std::optional(live.index(v)) : std::nullopt; };
    auto interfere = fe::Vector<fe::Bitset>(live.num_values());
    for (const auto& block : live.blocks())
        interferences(block, key, [&](auto a, auto b) {
            interfere[a.second].set(b.second);
            interfere[b.second].set(a.second);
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
            for (auto y : members[b])
                if (interfere[live.index(x)].test(live.index(y))) return;
        root[b]  = a;
        auto& ms = members[a];
        ms.insert(ms.end(), members[b].begin(), members[b].end());
        members.erase(b);
    };

    auto env  = std::pair(size_t(0), size_t(1)); // the size and alignment of the environments
    auto word = [&](const Def* w, size_t n) {
        env = {std::max(env.first, size_t(nat(w)) + n), std::max(env.second, std::has_single_bit(n) ? n : 1)};
    };
    for (const auto& block : live.blocks()) {
        for (auto x : block.params)
            if (keep(x)) find(x);
        for (auto insn : block.insns) {
            if (Axm::isa<slot>(insn)) order.emplace_back(insn);
            if (auto put = Axm::isa<put_env>(insn))
                word(put->decurry()->arg(), mach::num_slots(put->arg(2, 1)->type()));
            else if (auto k = Target::isa_landing(insn))
                word(cont_word(insn), 1), lands_[k] = size_t(nat(cont_word(insn)));
            for (auto d : live.defs(insn))
                if (keep(d)) find(d);
        }
        for (auto [x, a] : block.cfg->passes())
            if (keep(x) && live.local(a) && keep(a)) unite(x, a);
    }

    std::ranges::stable_partition(order, [](const Def* v) { return !Axm::isa<slot>(v); });
    auto mark = [](fe::Bitset& slots, size_t first, size_t size) {
        for (size_t s = first; s != first + size; ++s)
            slots.set(s);
    };
    auto used  = fe::Bitset();
    auto place = [&](const fe::Bitset& busy, size_t size, size_t al) {
        size_t first = 0;
        while (busy.next(first) < first + size)
            first += al;
        slot_align_ = std::max(slot_align_, 8 * al);
        num_slots_  = std::max(num_slots_, first + size);
        mark(used, first, size);
        return first;
    };
    auto placed = fe::Vector<std::pair<size_t, size_t>>(live.num_values()); // the first slot and the size
    for (auto v : order)
        if (auto area = Axm::isa<slot>(v)) {
            auto size = size_t((nat(area->decurry()->arg()) + 7) / 8);
            areas_[v] = place(used, size, size > 1 ? 2 : 1);
        } else if (auto ms = fe::lookup(members, v)) {
            auto busy = fe::Bitset();
            auto size = size_t(0);
            for (auto x : *ms) {
                size = std::max(size, mach::num_slots(x->type()));
                for (auto y : interfere[live.index(x)])
                    mark(busy, placed[y].first, placed[y].second);
            }
            auto first = place(busy, size, std::has_single_bit(size) ? size : 1);
            for (auto x : *ms)
                slots_[x] = first, placed[live.index(x)] = {first, mach::num_slots(x->type())};
        }
    if (env.first != 0) env_ = place(used, env.first, env.second);
}

Emitter::SlotMoves Emitter::sequence(SlotMoves moves) {
    std::erase_if(moves, [](auto m) { return m.first == m.second; });
    auto res  = SlotMoves();
    auto read = [&](size_t s) { return std::ranges::any_of(moves, [s](auto m) { return m.second == s; }); };
    while (!moves.empty()) {
        if (auto i = std::ranges::find_if(moves, [&](auto m) { return !read(m.first); }); i != moves.end()) {
            res.emplace_back(*i);
            moves.erase(i);
        } else {
            // Every slot that a move overwrites is still read, so the moves form cycles.
            auto to = moves.front().first;
            res.emplace_back(temp_, to);
            for (auto& m : moves)
                if (m.second == to) m.second = temp_;
        }
    }
    return res;
}

fe::Bitset Emitter::free_regs(Target::Class cls, const CFG::Block* target) const {
    auto free = clobberable_[cls];
    auto take = [&](const Def* v) {
        if (target_.cls(v) == cls)
            if (auto r = fe::lookup(regs_, v)) free.clear(*r);
    };
    if (target) {
        for (auto v : (*live_)[target].live_in)
            take(v);
        // A parameter may already be in its register, which no move then names.
        for (auto x : target->lam->vars())
            take(x);
    }
    return free;
}

std::optional<size_t> Emitter::free_gpr(const CFG::Block* target, const Moves& moves, const Stores& stores) const {
    auto free = free_regs(Target::Gpr, target);
    auto mark = [&](const Src& src) {
        if (!src.imm && src.reg.cls == Target::Gpr) free.clear(src.reg.num);
    };
    for (const auto& [_, src] : moves)
        mark(src);
    for (const auto& store : stores)
        mark(store.src);
    if (auto r = free.next(0); r != fe::Bitset::npos) return r;
    return {};
}

void Emitter::parallel(Moves moves, const CFG::Block* target) {
    auto imms = Moves();
    // The immediates go last, so their destinations are free until then.
    auto busy = std::array<fe::Bitset, Target::Num_Classes>{};
    for (const auto& [dst, src] : moves)
        if (src.imm)
            imms.emplace_back(dst, src);
        else
            busy[dst.cls].set(dst.num).set(src.reg.num);
    auto spare = [&](Target::Class cls) -> std::optional<Reg> {
        if (auto r = scratch(cls)) return r;
        auto free = free_regs(cls, target);
        free -= busy[cls];
        if (auto r = free.next(0); r != fe::Bitset::npos) return Reg{r, cls};
        return {};
    };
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
        if (auto tmp = spare(d.cls)) {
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

// A parameter that its block only spills on entry needs no register: each jump stores the argument into the slot.
void Emitter::fold_spills(const Liveness& live) {
    [[maybe_unused]] auto shared = [&](const Liveness::Block& b, size_t slot, size_t n) {
        return std::ranges::any_of(b.live_in, [&](const Def* z) {
            auto s = fe::lookup(slots_, z);
            return s && *s < slot + n && slot < *s + mach::num_slots(z->type());
        });
    };

    for (const auto& b : live.blocks() | std::views::drop(1)) {
        // A block that a branch or a call reaches takes its parameters without a copy at the jump.
        const auto& preds = b.cfg->preds;
        if (b.cfg->landing || std::ranges::any_of(preds, [&](const CFG::Block* p) { return p->target != b.cfg; }))
            continue;
        auto lam = b.lam;
        auto n   = lam->num_vars();
        for (size_t i = 0; i != n; ++i) {
            auto x = lam->var(n, i);
            if (Target::is_mem(x) || !fe::lookup(regs_, x)) continue;
            auto reads = live.readers(x);
            if (reads.size() != 1 || reads.front().block != b.cfg->index || reads.front().insn == Liveness::npos)
                continue;
            auto pos = reads.front().insn;
            auto app = b.insns[pos];
            // A view may differ in size, and only the jump at the end of a block spills it.
            if (!is_spill(app) || Target::is_view(app->arg())) continue;
            assert(std::ranges::all_of(b.insns | std::views::take(pos), is_spill)
                   && "an entry spill must sit at the top of its block");
            auto slot = spill_slot(app->proj(2, 1));
            assert(!shared(b, slot, mach::num_slots(x->type())) && "lay_out keeps a live-in value out of the slot");
            // A vector literal is cheaper through a register from the pool than as one store per word.
            if (std::ranges::any_of(preds, [&](const CFG::Block* p) {
                    auto a = p->term()->arg(n, i);
                    return is_lit(a) && mach::num_lanes(a->type()) > 1;
                }))
                continue;
            folded_[x] = slot;
            folded_spills_.emplace(app);
            regs_.erase(x);
        }
    }
}

std::tuple<Moves, Emitter::SlotMoves, Stores> Emitter::moves(const CFG::Block* b) {
    auto moves      = Moves();
    auto slot_moves = SlotMoves();
    auto stores     = Stores();
    for (auto [x, a] : b->passes()) {
        if (Target::is_mem(x)) continue;
        if (auto cls = target_.cls(x); cls == Target::Stack) {
            if (auto from = spill_slot(a), to = spill_slot(x); from != to)
                for (size_t k = 0, e = mach::num_slots(x->type()); k != e; ++k)
                    slot_moves.emplace_back(to + k, from + k);
        } else if (auto slot = fe::lookup(folded_, x)) {
            stores.emplace_back(Store{*slot, source(a), x->type()});
        } else if (auto r = fe::lookup(regs_, x)) {
            if (auto src = source(a); src.imm || src.reg != Reg{*r, cls}) moves.emplace_back(Reg{*r, cls}, src);
        }
    }
    return {std::move(moves), std::move(slot_moves), std::move(stores)};
}

void Emitter::copy(const CFG::Block* b) {
    auto [moves, slot_moves, stores] = this->moves(b);
    // The slot copies read a value that a store may overwrite.
    if (auto copies = sequence(std::move(slot_moves)); !copies.empty())
        copy_slots(copies, free_gpr(b->target, moves, stores));
    for (auto [slot, src, type] : stores)
        store_slot(src, type, {FrameLoc::Slot, slot});
    parallel(std::move(moves), b->target);
}

void Emitter::jump(const CFG::Block* target) {
    target = layout_.target(target);
    if (target != next_) jmp(label(target->lam));
}

size_t Emitter::pass(const Locs& locs, const CFG::Block* ret, const Def* addr, bool tail) {
    auto moves = Moves();
    for (auto [x, loc] : locs)
        if (loc.reg) moves.emplace_back(Reg{*loc.reg, target_.cls(Target::strip(x))}, source(x));
    auto res = size_t(0);
    if (addr) {
        auto src  = source(Target::unview(addr));
        auto lost = src.imm || std::ranges::contains(moves, src.reg, &Moves::value_type::first)
                 || (tail && !target_.caller_saved(Target::Gpr, src.reg.num));
        res       = lost ? addr_reg() : src.reg.num;
        // Even if it stays, no copy may go through its register.
        moves.emplace_back(Reg{res}, src);
    }
    parallel(std::move(moves), ret);
    return res;
}

Moves Emitter::receive(const Locs& locs) const {
    auto res = Moves();
    for (auto [x, loc] : locs) {
        auto cls = target_.cls(x);
        if (auto r = fe::lookup(regs_, x); r && loc.reg)
            res.emplace_back(Reg{*r, cls}, Src{.reg = {*loc.reg, cls}, .bits = target_.value_bits(x)});
    }
    return res;
}

void Emitter::call(const CFG::Block* b) {
    auto arg  = b->term()->arg();
    auto conv = this->conv(b->callee);
    auto k    = b->cont;
    auto locs = arg_locs(target_, arg, conv);
    auto addr = pass(locs, k, b->addr);
    to_callee(conv, arg);
    b->addr ? call_addr(addr) : call_insn(symbol(b->callee));

    if (b->end == CFG::Tail) {
        // Should it return anyway, it returns to this function's caller, as after a tail jump.
        if (auto n = pops(b->callee, num_stack(locs | std::views::values))) take_back(n);
        leave();
        return ret(own_);
    }
    if (!k) {
        for (size_t i = 0; i != out_res_; ++i)
            copy_word({FrameLoc::In, i}, {FrameLoc::Out, i});
        return epilogue();
    }
    parallel(receive(ret_locs(target_, k->lam->var(), conv)), k);
    jump(k);
}

void Emitter::branch(const CFG::Block* b) {
    if (b->succs.size() != 2) b->lam->blame("{} backend: only two-way branches are supported yet", backend()).bail();
    auto e = layout_.target(b->succs[0]), t = layout_.target(b->succs[1]);
    // Branch away from the block that comes next, else into the deeper loop, whose iterations skip the jump.
    auto flip   = t == next_ ? e != next_ : e != next_ && e->loop_depth() > t->loop_depth();
    auto taken  = label((flip ? e : t)->lam);
    auto callee = b->term()->callee();
    if (auto cond = target_.isa_cond(callee)) {
        auto cc = cond->axm()->sub();
        branch_cc(flip ? target_.negate_cc(cc) : cc, taken);
    } else {
        branch_if(use_reg(callee->as<Extract>()->index()), taken, flip);
    }
    jump(flip ? t : e);
}

// The callee may be a bodyless function; this function's frame is dead from here on.
void Emitter::tail(const CFG::Block* b) {
    auto arg  = b->term()->arg();
    auto conv = this->conv(b->callee);
    auto locs = arg_locs(target_, arg, conv);
    auto pop  = s64(own_) - s64(pops(b->callee, num_stack(locs | std::views::values)));
    if (pop != 0) move_ret(pop);
    for (auto [_, loc] : locs)
        for (size_t j = 0; loc.stack && j != loc.words; ++j)
            copy_word({FrameLoc::In, out_res_ + size_t(pop / 8) + *loc.stack + j},
                      {FrameLoc::Out, out_res_ + *loc.stack + j});
    auto addr = pass(locs, nullptr, b->addr, true);
    to_callee(conv, arg);
    leave(pop);
    b->addr ? jmp_addr(addr) : jmp(symbol(b->callee));
}

void Emitter::land(const CFG::Block* b) {
    auto locs = arg_locs(target_, b->lam->var(), nullptr);
    auto env  = std::ranges::find_if(locs, [](const auto& x) { return Axm::isa<Env>(x.first->type()) != nullptr; });
    restore_sp(*env->second.reg, {FrameLoc::Slot, env_ + fe::assert_lookup(lands_, b->lam)});
    parallel(receive(locs), b);
}

void Emitter::insn(const App* app) {
    if (folded_spills_.contains(app)) return;
    auto load  = [&](const Def* res, FrameLoc loc) { load_slot({def_reg(res), target_.cls(res)}, res->type(), loc); };
    auto store = [&](const Def* x, FrameLoc loc) { store_slot(source(x), x->type(), loc); };
    auto nat   = [](const Def* i) { return Lit::as<size_t>(i); };
    auto in    = [&](const Def* i) { return FrameLoc{FrameLoc::In, num_res_ + *locs_[nat(i)].second.stack}; };
    auto env   = [&](const Def* w) { return FrameLoc{FrameLoc::Slot, env_ + Lit::as<size_t>(w)}; };

    if (Axm::isa<sched>(app)) {
        auto f = Target::sched_insn(app), x = app->arg(), res = app->proj(2, 1);
        if (Axm::isa<mach::spill, 1>(f)) return store(x, {FrameLoc::Slot, spill_slot(res)});
        if (Axm::isa<mach::reload, 1>(f)) return load(res, {FrameLoc::Slot, spill_slot(x)});
        if (Axm::isa<mach::arg, 1>(f)) return load(res, in(x));
        if (Axm::isa<mach::code, 1>(f)) {
            auto lam = x->as_mut<Lam>();
            return lam->is_set() ? label_addr(def_reg(res), symbol(lam)) : extern_addr(def_reg(res), symbol(lam));
        }
        if (Axm::isa<mach::cont, 1>(f)) {
            auto dst = Reg{def_reg(res), Target::Gpr};
            auto k   = x->as_mut<Lam>();
            if (!Target::is_landing(k)) return label_addr(dst.num, emit_.record(k));
            auto loc = env(cont_word(app));
            label_addr(dst.num, label(k));
            store_slot({.reg = dst}, res->type(), loc);
            return slot_addr(dst.num, loc);
        }
    } else if (Axm::isa<slot>(app)) {
        return slot_addr(def_reg(app->proj(2, 1)), {FrameLoc::Slot, fe::assert_lookup(areas_, app)});
    } else if (Axm::isa<argp>(app)) {
        return slot_addr(def_reg(app->proj(2, 1)), in(app->decurry()->arg()));
    } else if (Axm::isa<get_res>(app)) {
        return load(app->proj(2, 1), {FrameLoc::Out, nat(app->decurry()->arg())});
    } else if (Axm::isa<mach::put>(app)) {
        return store(app->arg(2, 1), {FrameLoc::Out, nat(app->decurry()->arg())});
    } else if (Axm::isa<put_res>(app)) {
        return store(app->arg(2, 1), {FrameLoc::In, nat(app->decurry()->arg())});
    } else if (Axm::isa<put_env>(app)) {
        return store(app->arg(2, 1), env(app->decurry()->arg()));
    } else if (Axm::isa<get_env>(app)) {
        return load(app->proj(2, 1), env(app->decurry()->arg()));
    }

    step(app);
}

void Emitter::block(const CFG::Block* cfg) {
    const auto& b = (*live_)[cfg];
    out_res_      = cfg->end == CFG::Call ? res_slots(target_, cfg->term()->callee()) : 0;

    auto is_flags = [&](const Def* v) { return target_.cls(v) == Target::Flags; };
    auto reads    = [&](const auto& values) { return std::ranges::any_of(values, is_flags); };
    auto live     = fe::Bitset();
    b.backwards(is_flags, [&](size_t i, const DefSet& after) { live[i] = !after.empty() || reads(b.uses[i]); });
    for (size_t i = 0; auto app : b.insns) {
        flags_live_ = live.test(i++);
        insn(app);
    }
    flags_live_ = reads(b.live_out) || reads(b.term_uses);

    switch (cfg->end) {
        case CFG::Jump:
            copy(cfg);
            if (auto to = layout_.target(cfg->target); to != next_ && layout_.dup.test(to->index)) return block(to);
            return jump(cfg->target);
        case CFG::Branch: return branch(cfg);
        case CFG::Call:
        case CFG::Tail: return tails_.test(cfg->index) ? tail(cfg) : call(cfg);
        case CFG::Return:
            // A `mach.put_res` has stored each result on the stack already.
            pass(ret_locs(target_, b.term()->arg(), conv(fun_)));
            return epilogue();
    }
}

void Emitter::run() {
    auto live  = Liveness(target_, fun_);
    auto known = emit_.known().contains(fun_);
    live_      = &live;
    num_res_   = res_slots(target_, fun_);
    lay_out(live);

    regs_ = collect(live);
    for (const auto& b : live.blocks())
        for (auto insn : b.insns)
            for (auto [j, r] : target_.constraint(insn).results)
                regs_.emplace(Target::result(insn, j), r);
    fold_spills(live);
    for (auto [def, r] : regs_) {
        clobberable_[target_.cls(def)].set(r);
        widest_vec_ = std::max(widest_vec_, target_.value_bits(def));
    }
    // Whoever jumps to a landing block has not restored what the calls in between saved.
    auto lands = std::ranges::any_of(live.cfg().blocks(), &CFG::Block::landing);
    for (size_t c = 0; c != Target::Num_Classes; ++c)
        for (auto r : target_.allocatable(Target::Class(c)))
            if (!target_.caller_saved(Target::Class(c), r)) {
                if (lands) clobberable_[c].set(r);
                if (clobberable_[c].test(r)) saved_[c].emplace_back(r);
            } else if (!known) {
                // A caller of a known() function keeps values in the caller-saved registers that it does not use.
                clobberable_[c].set(r);
            }

    auto runs_abi = false;
    for (const auto& b : live.cfg().blocks()) {
        // A Tail does not count, as a caller may keep a wide value across the paths that do return.
        if (b.end != CFG::Call || b.callee == fun_) continue;
        auto conv = this->conv(b.callee);
        runs_abi |= !conv || conv->runs_abi;
        if (conv) widest_vec_ = std::max(widest_vec_, conv->widest_vec);
    }
    if (known) {
        auto conv           = Conv(live, regs_, emit_.own_results().contains(fun_));
        conv.widest_vec     = widest_vec_;
        conv.runs_abi       = runs_abi && !dirty();
        emit_.convs()[fun_] = std::move(conv);
    }
    locs_ = arg_locs(target_, fun_->var(), conv(fun_));
    for (auto [x, loc] : locs_)
        if (auto r = fe::lookup(regs_, x); r && loc.stack)
            stack_args_.emplace_back(Reg{*r, target_.cls(x)}, x->type(), num_res_ + *loc.stack);

    auto num_in  = num_res_ + num_stack(locs_ | std::views::values);
    own_         = pops(fun_, num_in);
    auto escaped = lands || std::ranges::any_of(areas_ | std::views::keys, [&](const Def* area) {
                       return escapes(live, area->proj(2, 1));
                   });
    for (const auto& b : live.cfg().blocks()) {
        if (b.end != CFG::Tail && b.end != CFG::Call) continue;
        auto conv = this->conv(b.callee);
        auto locs = arg_locs(target_, b.term()->arg(), conv);
        auto num  = num_stack(locs | std::views::values) + res_slots(target_, b.term()->callee());
        auto pops = this->pops(b.callee, num);
        auto pop  = s64(own_) - s64(pops);
        auto fits = pops != 0 || num <= (own_ != 0 ? 0 : num_in);
        // A known() callee returns without a to_abi().
        auto tail = b.end == CFG::Tail || (b.forwards() && (known || !conv || !dirty()));
        tail &= !escaped && fits && ((num == 0 && pop == 0) || tail_args());
        if (tail) {
            tails_.set(b.index);
            gap_ = std::max(gap_, size_t(std::max(s64(0), -pop)));
        }
        calls_ |= !tail;
        out_ = std::max(out_, size_t(fe::pad(8 * num, std::max(size_t(16), slot_align()))));
    }

    temp_       = num_slots_;
    auto cycles = false;
    auto skip   = fe::Bitset();
    for (const auto& b : live.blocks()) {
        if (b.cfg->end != CFG::Jump) continue;
        auto [reg_moves, slot_moves, stores] = this->moves(b.cfg);
        if (b.lam != fun_ && !b.cfg->landing
            && std::ranges::all_of(b.insns, [this](auto app) { return folded_spills_.contains(app); })
            && reg_moves.empty() && slot_moves.empty() && stores.empty())
            skip.set(b.cfg->index);
        auto copies = sequence(std::move(slot_moves));
        borrows_ |= !copies.empty() && !free_gpr(b.cfg->target, reg_moves, stores);
        cycles |= std::ranges::contains(copies, temp_, &std::pair<size_t, size_t>::first);
    }
    num_slots_ += cycles;
    save_slot_ = num_slots_;
    num_slots_ += saves();

    layout_ = layout(live, skip);

    flags_live_ = false;
    parallel(receive(locs_));
    // The argument registers are free once their parameters are in place.
    for (auto [dst, type, i] : stack_args_)
        load_slot(dst, type, {FrameLoc::In, i});

    const auto& order = layout_.order;
    for (size_t i = 0; i != order.size(); ++i) {
        auto b = order[i];
        next_  = i + 1 != order.size() ? order[i + 1] : nullptr;
        if (i != 0) {
            auto prev = order[i - 1];
            // A loop's hot code would otherwise straddle fetch blocks wherever the function happens to land.
            if (b->loop_depth() > prev->loop_depth()) line(".p2align 4");
            // Nothing else refers to a block that only continues the previous one.
            if (prev->target != b || b->preds.size() != 1) label_here(label(b->lam));
        }
        if (b->landing) land(b);
        block(b);
    }

    auto sym = symbol(fun_);
    if (fun_->is_external()) std::println(os_, "\t.globl {}", sym);
    if (Target::is_elf()) std::println(os_, "\t.type {}, {}", sym, function_type());
    std::println(os_, "\t.p2align 4");
    std::println(os_, "{}:", sym);
    prologue(os_);
    os_ << body_.view();
    if (Target::is_elf()) std::println(os_, "\t.size {}, .-{}", sym, sym);
}

void mim_mach_emit(Emitter& emitter) { emitter.run(); }

bool mim_mach_print_insn(Emitter& emitter, const Def* res, const Def* f, const Def* x) {
    return emitter.print_by_kinds(res, f, x);
}

bool Emitter::print_by_kinds(const Def* res, const Def* f, const Def* x) {
    auto axm = std::get<0>(Axm::get(f));
    if (!axm) return false;
    auto id            = axm->base();
    const auto& tables = target_.tables();
    const auto& facts  = target_.facts(id);
    if (facts.num_ops == 0) return false;

    // Flags and the operands and results in fixed registers are implicit.
    auto values = [&](const Def* def, size_t n, Fixed::Kind kind) {
        auto res = DefVec();
        for (size_t i = 0; i != n; ++i) {
            auto v     = n == 1 ? def : def->proj(n, i);
            auto fixed = !is_lit(v) && std::ranges::any_of(tables.fixed, [&](const Fixed& fx) {
                return fx.base == id && fx.kind == kind && fx.index == i;
            });
            if (!fixed && !Axm::isa<mach::Flags>(v->type())) res.emplace_back(v);
        }
        return res;
    };
    auto ins  = values(x, facts.num_ops, Fixed::Operand);
    auto outs = values(res, facts.num_res, Fixed::Result);

    auto rows  = std::ranges::equal_range(tables.opcodes, id, {}, &Opcodes::base);
    auto by_op = sized_by_op(facts, res->type());
    auto conv  = by_op ? std::string() : std::format("rr{}", width(res->type()));
    auto mem   = std::optional<std::string>();
    auto lit   = !ins.empty() && is_lit(ins.back());
    auto form
        = pick_form(rows, &Opcodes::form, lit, [&](auto) { return (mem = lit_mem(ins.back())).has_value(); }, conv);
    if (form.empty()) return false;
    by_op |= form == conv;

    auto type = by_op ? x->proj(facts.num_ops, 0)->type() : res->type();
    auto fmt  = is_vinsn(tables.opcodes, id) ? lane_format(type) : Format{};
    auto w    = fmt == Format{} ? reg_width_bits(width(type)) : width(type);
    auto row  = mach::lookup(tables.opcodes, id, form, fmt);
    auto name = row ? (*row)[w] : std::string_view();
    auto op   = name.contains('+') ? nullptr : mach::lookup(tables.catalog, name);
    if (!op) return false;

    auto kinds = operands(op->ins);
    auto cc    = !kinds.empty() && kinds.back().first == "ccode";
    // A type cannot tell a vector from the operands of a scalar instruction, so the opcode decides.
    if (kinds.size() - cc == 1 && ins.size() > 1 && has_vec_width(x->type())) ins = {x};
    if (operands(op->outs).size() != outs.size() || kinds.size() - cc != ins.size()) return false;
    for (size_t i = 0; i != ins.size(); ++i)
        if (mach::lookup(tables.kinds, kinds[i].first).imm && !is_lit(ins[i])) return false;
    assert(op->tied < 0 || outs.empty() || use_reg(ins[size_t(op->tied)]) == def_reg(outs.front())
           || target_.untied(id));

    auto list = fe::Vector<Operand>();
    for (auto out : outs)
        list.emplace_back(def_reg(out));
    for (size_t i = 0, l = 0; i != ins.size(); ++i)
        if (!is_lit(ins[i]))
            list.emplace_back(use_reg(ins[i]));
        else if (mach::lookup(tables.kinds, kinds[i].first).imm)
            list.emplace_back(imm(ins[i], kinds[i].first, w));
        else if (mem && i + 1 == ins.size())
            list.emplace_back(*mem);
        else
            list.emplace_back(lit_reg(ins[i], l++));
    if (cc) list.emplace_back(Imm{axm->sub()});
    print(twin(*op), list);
    return true;
}

} // namespace mim::plug::mach
