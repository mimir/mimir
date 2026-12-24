#include <algorithm>
#include <optional>
#include <thread>
#include <utility>

#include <fe/vector.h>

#include "pbqp/solver.h"

namespace pbqp {
namespace {

/// Mixed-radix layout of the assignment space; digit n belongs to node n.
struct Enumeration {
    fe::Vector<size_t, 16> options;
    size_t combinations = 1;
};

std::optional<Enumeration> make_enumeration(const Graph& graph, size_t max_combinations) {
    Enumeration enumeration;
    for (const auto n : graph.nodes())
        enumeration.options.emplace_back(graph.num_options(n));
    for (const auto options : enumeration.options) {
        if (enumeration.combinations > max_combinations / options) return std::nullopt;
        enumeration.combinations *= options;
    }
    return enumeration;
}

/// The smallest index wins ties so that the result does not depend on the partitioning.
Solution search_range(const Graph& graph, const Enumeration& enumeration, size_t begin, size_t end) {
    Choices choices(enumeration.options.size(), 0);
    for (size_t n = 0, rest = begin; n < choices.size(); ++n) {
        choices[n] = rest % enumeration.options[n];
        rest /= enumeration.options[n];
    }

    auto best = Solution{.choices = choices, .cost = Cost::inf(), .conflicts = {}, .statistics = {}};
    for (size_t index = begin; index < end; ++index) {
        const auto cost = evaluate(graph, choices);
        if (cost < best.cost) {
            best.choices = choices;
            best.cost    = cost;
        }
        for (NodeId n = 0; n < choices.size(); ++n) {
            if (++choices[n] < enumeration.options[n]) break;
            choices[n] = 0;
        }
    }
    return best;
}

Solution finish(const Graph& graph, Solution solution) {
    if (!solution.feasible()) solution.conflicts = conflicts(graph, solution.choices);
    return solution;
}

} // namespace

std::optional<Solution> solve_exhaustive(const Graph& graph, size_t max_combinations, unsigned num_threads) {
    const auto made = make_enumeration(graph, max_combinations);
    if (!made) return std::nullopt;
    const Enumeration& enumeration = *made;
    if (enumeration.options.empty()) return Solution{};

    unsigned requested = num_threads;
    if (requested == 0) requested = std::thread::hardware_concurrency();
    if (requested == 0) requested = 1;
    const size_t workers = std::min<size_t>(requested, enumeration.combinations);

    if (workers <= 1) return finish(graph, search_range(graph, enumeration, 0, enumeration.combinations));

    fe::Vector<Solution> partials(workers);
    {
        fe::Vector<std::jthread> threads;
        threads.reserve(workers);

        const size_t base  = enumeration.combinations / workers;
        const size_t extra = enumeration.combinations % workers;
        size_t begin       = 0;
        for (size_t i = 0; i < workers; ++i) {
            const size_t end = begin + base + (i < extra ? 1 : 0);
            threads.emplace_back([&graph, &enumeration, &partials, i, begin, end] {
                partials[i] = search_range(graph, enumeration, begin, end);
            });
            begin = end;
        }
    }

    // Ranges ascend, so the first minimum is the one with the smallest index.
    return finish(graph, std::move(*std::ranges::min_element(partials, {}, &Solution::cost)));
}

} // namespace pbqp
