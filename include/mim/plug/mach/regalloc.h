#pragma once

#include <optional>

#include <mim/plugin.h>

#include "mim/plug/mach/liveness.h"
#include "mim/plug/mach/phase.h"

namespace mim::plug::mach {

/// Prints the Liveness of every function to `-X <backend>:live=<file>` or stdout; a debugging and testing aid.
class Live : public FunWalk {
public:
    using FunWalk::FunWalk;

private:
    void visit(Lam*) final;
};

/// Spills and reloads until at most `k` values of each register class are live at every point of a scheduled function.
/// This is Belady's MIN per block with global next-use distances (Braun & Hack, CC 2009), summarized per block.
/// A jump reads its target's distances and tells the target which arguments it passes in registers.
/// A value is spilled right after its definition, and only if it is reloaded somewhere or flows into a memory φ.
/// A parameter that is not in a register at the entry of its block becomes a memory φ of the type Target::spill_type.
/// Expects the output of Close: a reload is a new version within its block, and a jump passes the current one.
/// A block nested in the one block that jumps to it starts from the versions at the end of that block.
/// Across a call of a function with a Conv in @p convs, only its clobber set is lost, else the caller-saved registers.
/// `k` is `-X <backend>:k=<n>`, at most the number of allocatable registers of a class, or that number.
/// Parameters beyond `k` at the entry become `mach.arg`s: any of a @p known function, else those on the ABI's stack.
/// Returns the Liveness of the new version of @p fun.
Liveness spill_fun(const Target&, Lam* fun, const LamMap<Conv>& convs, std::optional<size_t> k, bool known = false);

/// Copies fixed and live tied operands by a jump right before their instruction, keeping the graph chordal (Hack).
/// Likewise, the live fixed results of an instruction go to a fresh continuation right after it.
/// With @p full, all live values of a class can change their registers right before whatever restricts these registers.
/// So the jump there passes them, too, and each call that values live across gets such a jump.
/// Returns the new version of the function of @p live, or the function itself if nothing changed.
Lam* constrain_fun(const Liveness& live, bool full = false);

/// Assigns a register to every value by one PBQP per function and register class (Buchwald, Zwinkau, Bersch, CC 2011).
/// The result is in the graph: every use of a value `v` in register `r` becomes Target::in.
/// Expects the output of spill_fun() as @p spilled.
/// Splits it by constrain_fun() and, if a value then finds no register, once more in full, which always succeeds.
/// Removes chain instructions whose results are all dead, so its instruction implies the register of any unused result.
/// A checker verifies the assignment on a fresh Liveness.
/// A known() function passes itself as @p known, which gets a Conv in @p convs for its callers, colored after it.
/// With @p own_results, its results go where their values are (Conv::results), not in the result registers.
/// Writes the function to color by dot_fun() to @p in_dot and the PBQPs to @p dot, if given.
/// Returns the new version of the function of @p spilled.
Lam* color_fun(const Liveness& spilled,
               LamMap<Conv>& convs,
               Lam* known,
               bool own_results,
               std::ostream* in_dot,
               std::ostream* dot);

/// The `k` of spill_fun(): `-X <backend>:k=<n>`, if given.
std::optional<size_t> arg_k(const Target&);

/// spill_fun() alone, with the ABI at every call; a testing aid.
class Spilling : public FunPhase {
public:
    Spilling(World& world, flags_t annex, const Target& target)
        : FunPhase(world, annex, target)
        , k_(arg_k(target)) {}

private:
    Lam* visit(Lam*) final;

    std::optional<size_t> k_;
};

/// constrain_fun() alone; a testing aid.
class Constrain : public FunPhase {
public:
    using FunPhase::FunPhase;

private:
    Lam* visit(Lam*) final;
};

/// spill_fun() and color_fun() for one function after the other, bottom-up.
/// So a caller's spiller already knows the clobber set of a known() callee.
class RegAlloc : public FunPhase {
public:
    RegAlloc(World& world, flags_t annex, const Target& target)
        : FunPhase(world, annex, target)
        , k_(arg_k(target)) {}

private:
    Lam* visit(Lam*) final;
    /// The stream of `-X <backend>:<key>=<file>`, if requested; @p out keeps it open for the next function.
    std::ostream* dot(std::string_view key, Out& out);

    std::optional<size_t> k_;
    Out in_dot_, dot_;
    LamMap<Conv> convs_;
};

} // namespace mim::plug::mach
