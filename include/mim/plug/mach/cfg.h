#pragma once

#include <deque>
#include <memory>
#include <utility>

#include <mim/lam.h>
#include <mim/nest.h>
#include <mim/tuple.h>

#include "mim/plug/mach/target.h"

namespace mim::plug::mach {

/// Calls @p f for each Lam that the jump @p term names as a branch target or as a return continuation, and for each
/// Target::is_landing() block that it mentions.
/// Such a Lam is a block of the function that jumps, even if it is closed; `mach.schedule` makes this its only use.
void for_each_cont(const App* term, auto f) {
    auto visit = [&](const Def* def) {
        if (auto lam = Lam::isa_mut_basicblock(def)) f(lam);
    };
    if (auto dispatch = Dispatch(term))
        for (size_t i = 0, n = dispatch.num_targets(); i != n; ++i)
            visit(dispatch.target(i));
    else if (auto n = term->num_args(); Pi::isa_returning(term->callee()->type()))
        visit(term->arg(n, n - 1));
    for (auto mut : term->local_muts())
        if (auto lam = Lam::isa_mut_basicblock(mut); lam && Target::is_landing(lam)) f(lam);
}

/// The control flow of one function and the only place in the native backends that derives any.
/// A phase asks a Block what its jump does, where control goes and comes from, and which loops contain it.
/// The blocks are the function itself, all Lam%s nested in it, and the closed ones of for_each_cont(), each with those
/// nested in it; any other closed Lam is a function of its own.
class CFG {
public:
    /// What the jump at the end of a Block does.
    enum End : u8 {
        Jump,   ///< Passes arguments to the parameters of Block::target.
        Branch, ///< Goes to one of the Block::succs, which are its targets in order: the else target comes first.
        Call,   ///< Calls a function, which returns to Block::cont or, without one, to the caller of this function.
        Tail,   ///< Jumps to a function that never returns: another one, a bodyless one, or this function itself.
        Return, ///< Returns from the function.
    };

    class Block {
    public:
        Block(size_t index, Lam* lam, const Nest::Node* node);

        size_t index; ///< Its position in blocks().
        Lam* lam;
        End end             = Return;
        Lam* callee         = nullptr; ///< The function that a Call or Tail names, or none if it goes to #addr.
        const Def* addr     = nullptr; ///< The `view` of the address that a Call or Tail goes to instead.
        const Block* target = nullptr;
        const Block* cont   = nullptr;
        /// Is it a continuation that is a value, so that any call may end in a jump to it? Then it has no #preds.
        bool landing;
        fe::Vector<const Block*> succs; ///< The targets of a Branch, or else its #target or #cont, if any.
        fe::Vector<const Block*> preds; ///< The blocks it is one of the #succs of, in the order of blocks().
        fe::Vector<const Block*> lands; ///< The #landing blocks directly in it, whose `mach.cont` is on its chain.

        const App* term() const { return lam->body()->as<App>(); }
        /// Does its Call pass on the return continuation of this function?
        bool forwards() const { return end == Call && !cont; }
        /// The parameters of its #target, each with the argument that it receives.
        fe::Vector<std::pair<const Def*, const Def*>> passes() const;

        /// @name Loops
        ///@{
        uint32_t loop_depth() const { return node_->loop_depth(); }
        bool is_loop_header() const { return node_->is_recursive(); }
        bool in_loop(const Block* header) const { return node_->in_loop(header->node_); }
        ///@}

    private:
        const Nest::Node* node_; ///< In the late Nest of the function or of the closed block around it.
    };

    CFG(const Target&, Lam* fun);

    /// In pre-order of the late Nest with siblings in topological order, so a block comes after the one around it.
    /// The closed blocks that a jump names come right after its block.
    const auto& blocks() const { return blocks_; }
    const Block* entry() const { return &blocks_.front(); }
    Lam* fun() const { return entry()->lam; }
    /// The block @p lam or `nullptr`.
    const Block* block(Lam* lam) const {
        auto i = fe::lookup(lam2block_, lam);
        return i ? &blocks_[*i] : nullptr;
    }

private:
    /// Adds the function or closed block @p root and the blocks nested in it, all within the block @p outer.
    void add(const Target&, Lam* root, Block* outer);
    void add(const Target&, const Nest::Node*, Block* outer);
    void link(const Target&, Block&);

    fe::Vector<std::unique_ptr<const Nest>> nests_; ///< Of the function and of each closed block.
    std::deque<Block> blocks_;                      ///< Blocks point to each other.
    LamMap<size_t> lam2block_;
};

} // namespace mim::plug::mach
