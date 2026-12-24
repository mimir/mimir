#include <optional>

#include "pbqp/solver.h"

namespace pbqp {

std::optional<Solution> solve_exhaustive(const Graph& graph, size_t max_combinations) {
    size_t combinations = 1;
    for (const auto n : graph.nodes()) {
        if (combinations > max_combinations / graph.num_options(n)) return std::nullopt;
        combinations *= graph.num_options(n);
    }

    Choices choices(graph.num_nodes(), 0);
    auto best = Solution{.choices = choices, .cost = Cost::inf(), .conflicts = {}, .statistics = {}};
    for (; combinations != 0; --combinations) {
        if (const auto cost = evaluate(graph, choices); cost < best.cost) {
            best.choices = choices;
            best.cost    = cost;
        }
        for (const auto n : graph.nodes()) {
            if (++choices[n] < graph.num_options(n)) break;
            choices[n] = 0;
        }
    }
    if (!best.feasible()) best.conflicts = conflicts(graph, best.choices);
    return best;
}

} // namespace pbqp
