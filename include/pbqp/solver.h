#pragma once

#include <cstddef>

#include <optional>

#include <fe/bitset.h>
#include <fe/span.h>

#include "pbqp/graph.h"

namespace pbqp {

/// A complete assignment of options to nodes.
struct Solution {
    /// choices[n] is the option chosen for node `n`.
    Choices choices;
    /// Total cost of the assignment under the original graph.
    Cost cost = 0;
    /// Nodes whose choice hits a Cost::inf entry, see `conflicts`; empty iff feasible.
    fe::Bitset conflicts;

    [[nodiscard]] bool feasible() const { return !cost.is_inf(); }
};

/// All solver functions are safe to call concurrently on a graph that nobody mutates meanwhile.
///
/// Cost of `choices` under `graph`; Cost::inf if it picks a Cost::inf entry or the total saturates.
/// Requires a valid option for every node.
[[nodiscard]] Cost evaluate(const Graph& graph, fe::View<OptionId> choices);

/// Nodes whose choice is Cost::inf in their cost vector or, given the neighbour's choice, in an incident matrix.
/// These are the candidates to spill or split when an assignment is infeasible.
/// Requires a valid option for every node.
[[nodiscard]] fe::Bitset conflicts(const Graph& graph, fe::View<OptionId> choices);

/// Heuristic PBQP solver.
///
/// Reduces degree 0, 1 (RI) and 2 (RII) nodes exactly.
/// Among nodes of a higher degree, RM first merges neighbours that lose most unless they choose matching options, such
/// as the same register for both ends of a copy; then RN decides a node by its locally best option.
/// Normalization keeps intermediate costs relative, so they saturate only where option costs differ by Cost::inf.
/// Short of that, the result is optimal whenever RI and RII suffice, e.g. on trees.
///
/// RN decides the node with the highest `rn_priority[n]` first; ties go to the highest degree, then the widest cost
/// spread.
/// The result is feasible if no choice of its neighbours of a higher priority leaves a node without an option.
/// So coloring cannot fail if SSA-based register allocation passes distinct PEO positions (Buchwald et al. 2011).
/// Requires `rn_priority` to be empty or to cover every node id.
[[nodiscard]] Solution solve(const Graph& graph, fe::View<size_t> rn_priority = {});

/// Brute-force optimum, useful to cross-check small instances.
/// Returns nothing if there are more than `max_combinations` candidate assignments.
[[nodiscard]] std::optional<Solution> solve_exhaustive(const Graph& graph, size_t max_combinations = 10'000'000);

} // namespace pbqp
