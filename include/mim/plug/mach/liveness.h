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
        fe::Vector<size_t> targets; ///< The blocks its terminator jumps to, never the entry.
        const Nest::Node* node;     ///< Its Node in the late Nest of the function.
        size_t parent;              ///< The block it is nested in, or `npos` for the entry.
        DefSet live_in, live_out;
        Pressure max_live = {}; ///< Maximum over all program points, per Class; Stack is unbounded.

        /// The jump at its end.
        const App* term() const { return lam->body()->as<App>(); }
        /// Calls @p f `(i, after)` for each of its #insns from last to first, where `after` holds the values that are
        /// live after it and satisfy @p keep; returns those that are live after its #params.
        DefSet backwards(auto keep, auto f) const {
            auto alive = DefSet();
            auto gen   = [&](const auto& values) {
                for (auto v : values)
                    if (keep(v)) alive.emplace(v);
            };
            gen(live_out);
            gen(term_uses);
            for (size_t i = insns.size(); i-- != 0;) {
                f(i, alive);
                for (auto d : defs[i])
                    alive.erase(d);
                gen(uses[i]);
            }
            return alive;
        }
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

    /// In pre-order of the Nest with siblings in topological order, so a block comes after the block it is nested in.
    const auto& blocks() const { return blocks_; }
    Lam* fun() const { return blocks_.front().lam; }
    const Block* block(Lam* lam) const {
        auto i = fe::lookup(lam2block_, lam);
        return i ? &blocks_[*i] : nullptr;
    }

    const Target& target() const { return *target_; }
    /// Is @p def a parameter of a block or a result of an instruction on a chain, or a projection thereof?
    bool local(const Def* def) const;
    Defs defs(const App* insn) const { return at(insn, &Block::defs); }
    Defs uses(const App* insn) const { return at(insn, &Block::uses); }
    /// Where the value @p value is read, in the order of blocks() and their chains.
    fe::View<Read> readers(const Def* value) const {
        if (auto reads = fe::lookup(readers_, value)) return *reads;
        return {};
    }
    /// Does a terminator or an instruction other than those in @p except read @p value?
    bool is_read(const Def* value, const DefSet& except = {}) const {
        return std::ranges::any_of(
            readers(value), [&](Read r) { return r.insn == npos || !except.contains(blocks_[r.block].insns[r.insn]); });
    }
    /// Does any block have a value of class @p cls?
    bool has(Class cls) const {
        return std::ranges::any_of(blocks_, [cls](const Block& block) { return block.max_live[cls] != 0; });
    }
    /// The parameters and defs() of all blocks().
    size_t num_values() const { return value2index_.size(); }
    /// The position of @p value among the num_values(), which orders values by their definition.
    size_t index(const Def* value) const { return fe::assert_lookup(value2index_, value); }
    /// Sorts @p values by index().
    DefVec sorted(auto&& values) const {
        auto res = DefVec(values.begin(), values.end());
        std::ranges::sort(res, {}, [this](const Def* v) { return index(v); });
        return res;
    }

private:
    void order(const Nest::Node*, const LamSet& reach, size_t parent);
    void chain(size_t);
    void values(const Def*, DefVec&, DefSet&) const;
    void values(size_t);
    Defs at(const App* insn, fe::Vector<DefVec> Block::* vecs) const {
        auto [b, i] = fe::assert_lookup(insn2block_, insn);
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

/// Rewrites the blocks of a scheduled function into fresh blocks, which replace them everywhere and are set only once.
class BlockRewriter : public Rewriter {
public:
    explicit BlockRewriter(const Liveness& live)
        : Rewriter(live.fun()->world())
        , live_(live) {}

    const Liveness& live() const { return live_; }
    const Target& target() const { return live_.target(); }
    /// An unset Lam of @p lam's type with the names of @p lam and its parameters.
    Lam* renew(Lam* lam) { return renamed(lam, world().mut_lam(lam->type())); }
    /// An unset continuation of the domain @p dom with the names of @p lam and its parameters.
    Lam* renew(Lam* lam, Defs dom) { return renamed(lam, world().mut_con(dom)); }
    /// renew()s every block, the last one first: Liveness orders independent blocks by descending gid.
    void renew_blocks() {
        for (const auto& block : live().blocks() | std::views::reverse)
            renew(block.lam);
    }
    Lam* fresh(Lam* lam) const { return fe::assert_lookup(fresh_, lam); }
    /// The filter is ff, since a jump would inline the block otherwise, e.g., once both targets of a branch are equal.
    Lam* set(Lam* lam, const Def* body) { return fresh(lam)->set(world().lit_ff(), body); }
    /// The new version of the function.
    Lam* fun() const { return fresh(live_.fun()); }
    /// renew_blocks() and sets each to its rewritten body; returns fun().
    Lam* rewrite_blocks();

    const Def* rewrite(const Def*) override;

protected:
    /// The tuple of the rewritten Target::num_values() of @p def.
    const Def* rewrite_projs(const Def* def) {
        auto n = target().num_values(def);
        return world().tuple(DefVec(n, [&](size_t i) { return rewrite(def->proj(n, i)); }));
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

/// Where the values of an argument go.
using Locs = fe::Vector<std::pair<const Def*, ArgLoc>>;

/// The convention of the known() function of @p live, given the registers @p regs that Color assigned.
/// A parameter in a callee-saved register arrives in a free caller-saved one, so the callee clobbers only those.
/// Without a free one, it arrives on the stack, as does one that a `mach.arg` loads.
/// With @p own_results (Funs::own_results()), a result that res_locs() puts in a register takes the caller-saved
/// register of its value at the most deeply nested return, else its own or a free one.
struct Conv {
    Conv() = default;
    Conv(const Liveness& live, const DefMap<size_t>& regs, bool own_results);

    fe::Vector<ArgLoc> params; ///< Without the return continuation.
    fe::Vector<ArgLoc> results;
    std::array<fe::Bitset, Target::Num_Classes> clobbers; ///< What a call clobbers, all caller-saved; left to Color.
};

/// The values of @p arg, the Var of a function or the argument of a call or tail jump, without the return continuation,
/// each with its ArgLoc under @p conv, or the ABI if it is `nullptr`.
Locs arg_locs(const Target& target, const Def* arg, const Conv* conv);
/// The stack slots that the ArgLoc%s @p locs take.
inline size_t num_stack(auto&& locs) {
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
/// The values of @p arg, a return's argument or a return continuation's Var, each with its ArgLoc in Conv::results of
/// @p conv, or its res_locs() if it is `nullptr`.
/// The Target::num_c_ret_regs come first, and mach::Abi rejects a function of the C ABI that returns more.
Locs ret_locs(const Target& target, const Def* arg, const Conv* conv);

/// @name Block Ends
///@{
/// Does @p block return from its function?
inline bool returns(const Liveness& live, const Liveness::Block& block) {
    return block.term()->callee() == live.fun()->ret_var();
}
/// The block of the same function that @p block jumps to with arguments, if any.
/// A jump to the function itself is a tail jump, since its entry takes its parameters by the calling convention.
inline const Liveness::Block* jump_target(const Liveness& live, const Liveness::Block& block) {
    auto bb = Lam::isa_mut_basicblock(block.term()->callee());
    return bb && bb != live.fun() ? live.block(bb) : nullptr;
}
/// The function that @p block calls, if any.
inline Lam* called(const Liveness::Block& block) { return Lam::isa_mut_returning(block.term()->callee()); }
/// The function that @p block calls or jumps to, possibly a bodyless continuation, if any.
inline Lam* callee(const Liveness& live, const Liveness::Block& block) {
    auto lam = Lam::isa_mut_cn(block.term()->callee());
    return lam && !jump_target(live, block) ? lam : nullptr;
}
/// The block that a call at the end of @p block returns to, if any.
inline const Liveness::Block* call_cont(const Liveness& live, const Liveness::Block& block) {
    if (!called(block)) return nullptr;
    auto term = block.term();
    if (auto k = Lam::isa_mut_basicblock(term->arg(term->num_args(), term->num_args() - 1))) return live.block(k);
    return nullptr;
}
///@}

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

/// Calls @p f `(d, v)` for each value `v` that is live at the definition of `d` or defined along with it.
/// Only values with a @p key take part, each as a pair with its key.
void interferences(const Liveness::Block& block, auto key, auto f) {
    auto alive = DefMap<size_t>();
    auto gen   = [&](const auto& values) {
        for (auto v : values)
            if (auto k = key(v)) alive.emplace(v, *k);
    };
    auto def = [&](Defs defs) {
        auto ds = fe::Vector<std::pair<const Def*, size_t>>();
        for (auto d : defs)
            if (auto k = key(d)) ds.emplace_back(d, *k), alive.erase(d);
        for (size_t i = 0; i != ds.size(); ++i) {
            for (const auto& v : alive)
                f(ds[i], v);
            for (size_t j = i + 1; j != ds.size(); ++j)
                f(ds[i], ds[j]);
        }
    };
    gen(block.live_out);
    gen(block.term_uses);
    for (size_t i = block.insns.size(); i-- != 0;) {
        def(block.defs[i]);
        gen(block.uses[i]);
    }
    def(block.params);
}

} // namespace mim::plug::mach
