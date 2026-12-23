#pragma once

#include <algorithm>
#include <array>
#include <memory>
#include <ranges>

#include <fe/bitset.h>

#include <mim/def.h>
#include <mim/lam.h>
#include <mim/nest.h>
#include <mim/rewrite.h>

#include "mim/plug/mach/target.h"

namespace mim::plug::mach {

/// Calls @p f for each block, possibly repeatedly, that the jump @p term passes control or a return continuation to.
inline void for_each_succ(const App* term, auto f) {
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

/// Liveness of the values of one scheduled function, as a side table.
/// A *value* is a non-memory result of an instruction on a `mem.M 0` chain or a non-memory parameter.
/// A parameter is defined at the entry of its block and a jump uses its arguments, so a parameter is never live-in.
/// A branch on a condition code uses its flags; the `Bool` is a value only if something else uses it.
/// After `mach.close`, only a block nested in the one block that jumps to it has live-in values.
class Liveness {
public:
    using Class = Target::Class;
    using enum Target::Class;
    using Pressure = std::array<size_t, Num_Classes>;

    struct Block {
        Lam* lam;
        fe::Vector<const App*> insns;  ///< The `mem.M 0` chain in execution order.
        fe::Vector<DefVec> defs, uses; ///< Per instruction.
        DefVec params, term_uses;
        fe::Vector<size_t> targets; ///< The blocks its terminator jumps to.
        const Nest::Node* node;     ///< Its Node in nest().
        size_t parent;              ///< The block it is nested in, or `npos` for the entry.
        DefSet live_in, live_out;
        Pressure max_live = {}; ///< Maximum over all program points, per Class; Stack is unbounded.
    };

    static constexpr size_t npos = size_t(-1);

    /// An instruction or terminator that reads a value.
    struct Read {
        size_t block;
        size_t insn; ///< Its position in the block's chain, or `npos` for the block's terminator.
    };

    /// Bails unless the blocks of the function @p fun are closed; with @p solve, it iterates to the fixed point
    /// instead.
    Liveness(const Target& target, Lam* fun, bool solve = false);

    /// The late Nest of the function as it is now.
    const Nest& nest() const { return *nest_; }

    /// In pre-order of the Nest with siblings in topological order, so a block comes after the block it is nested in.
    const auto& blocks() const { return blocks_; }
    const Block* block(Lam* lam) const {
        auto i = lam2block_.find(lam);
        return i == lam2block_.end() ? nullptr : &blocks_[i->second];
    }

    const Target& target() const { return *target_; }
    /// Is @p def a parameter of a block or a result of an instruction on a chain, or a projection thereof?
    bool local(const Def* def) const;
    Defs params(const Block& block) const { return block.params; }
    Defs defs(const App* insn) const { return at(insn, &Block::defs); }
    Defs uses(const App* insn) const { return at(insn, &Block::uses); }
    /// The values the jump at the end reads.
    Defs term_uses(const Block& block) const { return block.term_uses; }
    /// Where the value @p value is read, in the order of blocks() and their chains.
    fe::View<Read> readers(const Def* value) const {
        if (auto reads = fe::lookup(readers_, value)) return *reads;
        return {};
    }
    bool is_read(const Def* value) const { return readers_.contains(value); }
    /// The position of @p value among the params() and defs() of all blocks(), which orders values by their definition.
    size_t index(const Def* value) const { return fe::assert_lookup(value2index_, value); }
    /// Sorts @p values by index().
    DefVec sorted(auto&& values) const {
        auto res = DefVec(values.begin(), values.end());
        std::ranges::sort(res, {}, [this](const Def* v) { return index(v); });
        return res;
    }

private:
    void order(const Nest::Node*, const LamSet& reach, size_t parent);
    void chain(size_t, Lam* fun);
    void values(const Def*, DefVec&, DefSet&) const;
    void values(size_t);
    Defs at(const App* insn, fe::Vector<DefVec> Block::* vecs) const {
        auto [b, i] = insn2block_.find(insn)->second;
        return (blocks_[b].*vecs)[i];
    }
    bool flow(Block&);
    void sweep(Block&);

    const Target* target_;
    std::unique_ptr<Nest> nest_;
    fe::Vector<Block> blocks_;
    LamMap<size_t> lam2block_;
    DefMap<std::pair<size_t, size_t>> insn2block_; ///< Block and position.
    DefMap<fe::Vector<Read>> readers_;
    DefMap<size_t> value2index_;
};

/// Is @p value a value of class @p cls?
inline bool is_value(const Def* value, Liveness::Class cls, const Target& target) {
    return !target.is_mem(value) && !Target::is_stk(value) && !value->type()->isa<Pi>() && target.cls(value) == cls;
}

/// Calls @p f for each use of a value in @p live.
void for_each_use(const Liveness& live, auto f) {
    for (const auto& block : live.blocks()) {
        for (const auto& uses : block.uses)
            for (auto u : uses)
                f(u);
        for (auto u : block.term_uses)
            f(u);
    }
}

/// Rewrites the blocks of a scheduled function into fresh blocks, which replace them everywhere and are set only once.
class BlockRewriter : public Rewriter {
public:
    explicit BlockRewriter(const Liveness& live)
        : Rewriter(live.blocks().front().lam->world())
        , live_(live) {}

    const Liveness& live() const { return live_; }
    const Target& target() const { return live_.target(); }
    /// An unset Lam of @p lam's type with the names of @p lam and its parameters.
    Lam* renew(Lam* lam) { return renamed(lam, world().mut_lam(lam->type())); }
    /// An unset continuation of the domain @p dom with the names of @p lam and its parameters.
    Lam* renew(Lam* lam, Defs dom) { return renamed(lam, world().mut_con(dom)); }
    Lam* fresh(Lam* lam) const { return fe::assert_lookup(fresh_, lam); }
    /// The filter is ff, since a jump would inline the block otherwise, e.g., once both targets of a branch are equal.
    Lam* set(Lam* lam, const Def* body) { return fresh(lam)->set(world().lit_ff(), body); }
    /// The new version of the function.
    Lam* fun() const { return fresh(live_.blocks().front().lam); }
    /// renew()s every block and sets it to its rewritten body; returns fun().
    Lam* rewrite_blocks();

    const Def* rewrite(const Def*) override;

protected:
    /// The tuple of the rewritten Target::num_values() of @p def.
    const Def* rewrite_projs(const Def* def) {
        return world().tuple(DefVec(target().num_values(def),
                                    [&](size_t i) { return rewrite(def->proj(target().num_values(def), i)); }));
    }
    [[noreturn]] void unavailable(const Def* insn) const {
        insn->blame("{} backend: instruction `{}` is not available here", target().name(), insn).bail();
    }

private:
    Lam* renamed(Lam* lam, Lam* new_lam);

    const Liveness& live_;
    LamMap<Lam*> fresh_;
};

/// Wraps every use of a value that @p regs assigns a register in `in`.
class Assign : public BlockRewriter {
public:
    Assign(const Liveness& live, const DefMap<size_t>& regs)
        : BlockRewriter(live)
        , regs_(regs) {}

    const Def* rewrite(const Def*) final;

private:
    /// @p def, a parameter, an instruction, or a projection thereof, without wrapping it.
    const Def* raw(const Def* def);

    const DefMap<size_t>& regs_;
};

/// The parameters of @p lam without its return continuation.
inline size_t num_params(Lam* lam) { return lam->num_vars() - (lam->ret_pi() ? 1 : 0); }

/// Where the known() function of @p live receives its parameters, given the registers @p regs that Color assigned.
/// A parameter in a callee-saved register arrives in a free caller-saved one, so the callee clobbers only those.
/// Without a free one, it arrives on the stack, as does one that a `mach.arg` loads.
ParamLocs param_locs(const Target& target, const Liveness& live, const DefMap<size_t>& regs);
/// Where the known() function of @p live returns the results that res_locs() puts in registers, given @p regs.
/// Each takes the caller-saved register of its value at the most deeply nested return, else its own or a free one.
ParamLocs result_locs(const Target& target, const Liveness& live, const DefMap<size_t>& regs);

/// The ArgLoc%s of the first @p num of the @p n arguments in @p arg under @p conv, or the ABI if it is `nullptr`.
fe::Vector<ArgLoc> arg_locs(const Target& target, const Def* arg, size_t n, size_t num, const ParamLocs* conv);
/// The stack slots that the ArgLoc%s @p locs take.
inline size_t num_stack(fe::View<ArgLoc> locs) {
    size_t n = 0;
    for (const auto& loc : locs)
        if (loc.stack) n = std::max(n, *loc.stack + loc.words);
    return n;
}
/// The ArgLoc of each of the values of type @p dom that a return passes: the result registers of its class in order,
/// then the stack slots below the arguments; none for the memory.
fe::Vector<ArgLoc> res_locs(const Target& target, const Def* dom);
/// The stack slots that the results of a call of @p callee take, below its stack arguments.
inline size_t res_slots(const Target& target, const Lam* callee) {
    return callee->ret_pi() ? num_stack(res_locs(target, callee->ret_dom())) : 0;
}
/// Each of the Target::num_values of @p arg but the memory with its ArgLoc in @p conv, or its res_locs() if it is
/// `nullptr`; @p arg is a return's argument or a return continuation's Var.
/// The Target::num_c_ret_regs come first, and mach::Abi rejects a function of the C ABI that returns more.
fe::Vector<std::pair<const Def*, ArgLoc>> ret_locs(const Target& target, const Def* arg, const ParamLocs* conv);

/// The convention of a known() function: its param_locs(), where it returns, and the registers a call of it clobbers,
/// all caller-saved.
struct Conv {
    ParamLocs params;
    ParamLocs results; ///< Its result_locs() if it has Funs::own_results(), else its res_locs().
    std::array<fe::Bitset, Target::Num_Classes> clobbers;
};

/// The results of the known() function of @p live, whose Conv::results they become.
inline ParamLocs
conv_results(const Target& target, const Liveness& live, const DefMap<size_t>& regs, bool own_results) {
    if (own_results) return result_locs(target, live, regs);
    auto fun = live.blocks().front().lam;
    return fun->ret_pi() ? res_locs(target, fun->ret_dom()) : ParamLocs();
}

/// The function that @p block calls at its end, if any.
inline Lam* called(const Liveness::Block& block) {
    return Lam::isa_mut_returning(block.lam->body()->as<App>()->callee());
}

/// The other function or bodyless continuation that @p block jumps to at its end, if any.
inline Lam* tail_callee(const Liveness& live, const Liveness::Block& block) {
    auto bb = Lam::isa_mut_basicblock(block.lam->body()->as<App>()->callee());
    return bb && !live.block(bb) ? bb : nullptr;
}

/// The Conv of the callee that the call at the end of @p block returns from, if it has one.
inline const Conv* callee_conv(const LamMap<Conv>& convs, const Liveness::Block& block) {
    auto f = called(block);
    return f ? fe::lookup(convs, f) : nullptr;
}

/// Does a call of a function with the convention @p conv, or of an ABI function if there is none, clobber @p r for a
/// value of @p bits bits?
inline bool clobbered(const Target& target, const Conv* conv, Target::Class cls, size_t r, u64 bits = 0) {
    if (target.saves_part(cls, r, bits)) return true;
    return conv ? conv->clobbers[cls].test(r) : target.caller_saved(cls, r);
}

/// The block that a call at the end of @p block returns to, if any.
inline const Liveness::Block* call_cont(const Liveness& live, const Liveness::Block& block) {
    if (!called(block)) return nullptr;
    auto term = block.lam->body()->as<App>();
    if (auto k = Lam::isa_mut_basicblock(term->arg(term->num_args(), term->num_args() - 1))) return live.block(k);
    return nullptr;
}

/// Calls @p f `(d, v)` for each value `v` that is live at the definition of `d` or defined along with it.
/// Only values that satisfy @p keep take part.
template<class Keep, class F>
void interferences(const Liveness& live, const Liveness::Block& block, Keep keep, F f) {
    auto alive = DefSet();
    auto gen   = [&](const auto& values) {
        for (auto v : values)
            if (keep(v)) alive.emplace(v);
    };
    auto def = [&](Defs defs) {
        auto ds = DefVec(std::from_range, defs | std::views::filter([&](const Def* d) { return keep(d); }));
        for (auto d : ds)
            alive.erase(d);
        for (size_t i = 0; i != ds.size(); ++i) {
            for (auto v : alive)
                f(ds[i], v);
            for (size_t j = i + 1; j != ds.size(); ++j)
                f(ds[i], ds[j]);
        }
    };

    gen(block.live_out);
    gen(live.term_uses(block));
    for (auto insn : block.insns | std::views::reverse) {
        def(live.defs(insn));
        gen(live.uses(insn));
    }
    def(live.params(block));
}

} // namespace mim::plug::mach
