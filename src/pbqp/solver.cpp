#include "pbqp/solver.h"

#include <cassert>
#include <cstddef>
#include <cstdint>
#include <cstring>

#include <algorithm>
#include <queue>
#include <ranges>
#include <stack>
#include <utility>

#include <fe/arena.h>
#include <fe/container.h>
#include <fe/vector.h>

namespace pbqp {
namespace {

/// By value, as GCC fails to vectorize `std::min` over references to a class.
Cost min(Cost lhs, Cost rhs) { return lhs.value() < rhs.value() ? lhs : rhs; }

/// Only valid for normalized, hence non-negative, costs: their sum fits into 32 unsigned bits.
Cost add_normalized(Cost lhs, Cost rhs) {
    const auto sum = static_cast<std::uint32_t>(lhs.value()) + static_cast<std::uint32_t>(rhs.value());
    return static_cast<Cost::Rep>(std::min(sum, static_cast<std::uint32_t>(Cost::inf().value())));
}

/// Requires `minimum <= value`; an inf minimum means the whole row was moved elsewhere.
Cost sub_normalized(Cost value, Cost minimum) {
    if (minimum.is_inf()) return 0;
    if (value.is_inf()) return Cost::inf();
    return static_cast<Cost::Rep>(std::min<int64_t>(int64_t{value.value()} - minimum.value(), Cost::inf().value()));
}

void add_into(Cost* __restrict dst, const Cost* __restrict src, size_t count) {
    for (size_t i = 0; i < count; ++i)
        dst[i] = add_normalized(dst[i], src[i]);
}

void fold_row(Cost* __restrict dst, const Cost* __restrict row, Cost cost, size_t count) {
    for (size_t i = 0; i < count; ++i)
        dst[i] = min(dst[i], add_normalized(cost, row[i]));
}

/// Reduces a normalized working copy of a Graph to nothing and then decides the nodes in reverse.
///
/// Everything lives until the solver is done: each edge has a matrix of its own, and once a node is removed, nothing
/// writes to it or its edges anymore, so choose() finds them as they were.
class Solver {
public:
    Solver(const Graph& graph, fe::View<size_t> rn_priority)
        : rn_priority_(rn_priority) {
        assert((rn_priority.empty() || rn_priority.size() >= graph.num_nodes())
               && "solve: rn_priority does not cover every node");
        for (const auto n : graph.nodes()) {
            const auto costs = graph.node_costs(n);
            nodes_.emplace_back().costs.assign(costs.begin(), costs.end());
        }
        for (const auto e : graph.edges()) {
            const auto [src, dst]   = graph.edge(e);
            const MatrixView matrix = graph.edge_matrix(e);
            link(src, dst, {arena_.copy(matrix).data(), matrix.rows(), matrix.cols()});
        }
        for (const auto e : graph.edges())
            normalize_edge(e, Cost::min());
        for (const auto n : graph.nodes())
            touch(n);
    }

    [[nodiscard]] const Statistics& statistics() const { return statistics_; }

    [[nodiscard]] Choices run() {
        for (NodeId n = next(); n != Graph::npos; n = next()) {
            bool merged = false;
            if (!is_low(n))
                while (merge_neighbour(n))
                    merged = true;
            if (!merged) reduce(n);
        }

        Choices choices(nodes_.size(), 0);
        for (const auto& [n, kept] : std::views::reverse(steps_))
            choices[n] = kept.empty() ? choose(n, choices) : kept[choices[n]];
        return choices;
    }

private:
    /// RN takes the highest priority, then degree, then cost spread per incident edge: what a wrong decision may cost.
    struct Candidate {
        size_t priority = 0;
        size_t degree   = 0;
        double score    = 0.0;
        NodeId node     = 0;

        auto operator<=>(const Candidate&) const = default;
    };

    struct Node {
        Costs costs;
        Edges edges;
        Candidate queued; ///< Its valid entry in `high_`, never below its candidate().
        bool alive = true;
        bool low   = false;
        bool dirty = false;
    };

    struct Edge {
        NodeId src = 0;
        NodeId dst = 0;
        MatrixSpan matrix; ///< Row-major with the options of `src` as rows.
    };

    /// What happened to `node`: it was removed, or it lost all options but `kept`, which renumbers them.
    struct Step {
        NodeId node = 0;
        fe::View<OptionId> kept;
    };

    /// @name Working Copy
    ///@{
    [[nodiscard]] size_t degree(NodeId n) const { return nodes_[n].edges.size(); }
    [[nodiscard]] size_t num_options(NodeId n) const { return nodes_[n].costs.size(); }
    [[nodiscard]] NodeId other_end(EdgeId e, NodeId n) const {
        return edges_[e].src == n ? edges_[e].dst : edges_[e].src;
    }

    /// The options of `n`, an end of `e`, are the rows.
    [[nodiscard]] MatrixSpan matrix(EdgeId e, NodeId n) const {
        return edges_[e].src == n ? edges_[e].matrix : edges_[e].matrix.transposed();
    }

    [[nodiscard]] MatrixSpan allocate_matrix(size_t rows, size_t cols, Cost fill) {
        const MatrixSpan matrix(arena_.allocate<Cost>(rows * cols), rows, cols);
        std::ranges::fill(matrix, fill);
        return matrix;
    }

    void link(NodeId m, NodeId n, MatrixSpan matrix) {
        assert(matrix.row_major() && matrix.rows() == num_options(m) && matrix.cols() == num_options(n));
        edges_.emplace_back(Edge{.src = m, .dst = n, .matrix = matrix});
        nodes_[m].edges.emplace_back(edges_.size() - 1);
        nodes_[n].edges.emplace_back(edges_.size() - 1);
    }

    [[nodiscard]] EdgeId find_edge(NodeId m, NodeId n) const {
        if (degree(n) < degree(m)) std::swap(m, n);
        for (const auto e : nodes_[m].edges)
            if (other_end(e, m) == n) return e;
        return Graph::npos;
    }

    /// Adds `costs` to the edge between `m` and `n`; it becomes the matrix of a new edge if there is none.
    void add_edge_costs(NodeId m, NodeId n, MatrixSpan costs) {
        EdgeId e = find_edge(m, n);
        if (e == Graph::npos) {
            e = edges_.size();
            link(m, n, costs);
        } else {
            const MatrixSpan sum = matrix(e, m);
            for (size_t r = 0; r < sum.rows(); ++r)
                for (size_t c = 0; c < sum.cols(); ++c)
                    sum[r, c] = add_normalized(sum[r, c], costs[r, c]);
        }
        normalize_edge(e);
    }

    /// Makes `n` the `src` of its edges, so that its options are contiguous rows.
    void make_src(NodeId n) {
        for (const auto e : nodes_[n].edges) {
            Edge& edge = edges_[e];
            if (edge.src == n) continue;
            const MatrixSpan flipped = allocate_matrix(edge.matrix.cols(), edge.matrix.rows(), 0);
            for (size_t r = 0; r < flipped.rows(); ++r)
                for (size_t c = 0; c < flipped.cols(); ++c)
                    flipped[r, c] = edge.matrix[c, r];
            edge = {.src = n, .dst = edge.src, .matrix = flipped};
        }
    }

    /// Deletes all options of `n` but `kept` from it and its edges.
    void keep_options(NodeId n, fe::View<OptionId> kept) {
        for (const auto e : nodes_[n].edges) {
            Edge& edge           = edges_[e];
            const MatrixSpan old = edge.matrix;
            Cost* out            = old.data();
            if (edge.src == n) {
                for (const auto r : kept) {
                    std::memmove(out, old.row(r), old.cols() * sizeof(Cost));
                    out += old.cols();
                }
                edge.matrix = {old.data(), kept.size(), old.cols()};
            } else {
                for (size_t r = 0; r < old.rows(); ++r)
                    for (const auto c : kept)
                        *out++ = old[r, c];
                edge.matrix = {old.data(), old.rows(), kept.size()};
            }
        }
        Costs& costs = nodes_[n].costs;
        for (size_t i = 0; i < kept.size(); ++i)
            costs[i] = costs[kept[i]];
        costs.resize(kept.size());
        steps_.emplace_back(Step{.node = n, .kept = kept});
    }
    ///@}

    /// @name Normalization
    /// Each node and each row and column of a matrix has a zero, unless all options of the node are forbidden.
    ///@{
    void normalize_node(NodeId n) {
        Costs& costs       = nodes_[n].costs;
        const Cost minimum = std::ranges::fold_left(costs, Cost::inf(), min);
        if (minimum == 0 || minimum.is_inf()) return;
        for (auto& cost : costs)
            cost = sub_normalized(cost, minimum);
    }

    /// Moves the cheapest cost that `e` charges each option of `n` into `n`; no cost of `e` is below `floor`.
    void move_minima(EdgeId e, NodeId n, Cost floor = 0) {
        const MatrixSpan costs = matrix(e, n);
        for (size_t r = 0; r < costs.rows(); ++r) {
            Cost minimum = Cost::inf();
            for (size_t c = 0; c < costs.cols() && minimum != floor; ++c)
                minimum = min(minimum, costs[r, c]);
            if (minimum == 0) continue;
            nodes_[n].costs[r] += minimum;
            for (size_t c = 0; c < costs.cols(); ++c)
                costs[r, c] = sub_normalized(costs[r, c], minimum);
        }
    }

    /// An edge without costs leaves its ends independent.
    void drop_if_zero(EdgeId e) {
        const auto& [src, dst, costs] = edges_[e];
        if (std::ranges::any_of(costs, [](Cost cost) { return cost != 0; })) return;
        erase(nodes_[src].edges, e);
        erase(nodes_[dst].edges, e);
        ++statistics_.dropped_edges;
    }

    void normalize_edge(EdgeId e, Cost floor = 0) {
        move_minima(e, edges_[e].src, floor);
        move_minima(e, edges_[e].dst);
        drop_if_zero(e);
    }

    /// Deletes forbidden options, always keeping at least one.
    void prune(NodeId n) {
        const Costs& costs    = nodes_[n].costs;
        const auto forbidden  = size_t(std::ranges::count(costs, Cost::inf()));
        const auto num_kept   = std::max<size_t>(1, costs.size() - forbidden);
        const auto num_pruned = costs.size() - num_kept;
        if (num_pruned == 0) return;
        statistics_.forbidden_options += num_pruned;

        const fe::Span<OptionId> kept(arena_.allocate<OptionId>(num_kept), num_kept);
        kept.front() = costs.size() - 1;
        for (size_t i = 0, k = 0; i < costs.size(); ++i)
            if (!costs[i].is_inf()) kept[k++] = i;
        keep_options(n, kept);

        // The remaining options of `n` keep their zeros, whereas an option of a neighbour may have lost its own.
        const Edges incident = nodes_[n].edges;
        for (const auto e : incident) {
            move_minima(e, other_end(e, n));
            drop_if_zero(e);
        }
        touch(n);
        for (const auto e : incident)
            touch(other_end(e, n));
    }
    ///@}

    /// @name Worklists
    ///@{

    /// Has to follow any change to the costs or edges of `n`.
    void touch(NodeId n) {
        normalize_node(n);
        Node& node = nodes_[n];
        if (!std::exchange(node.dirty, true)) dirty_.push(n);
        if (is_low(n) && !std::exchange(node.low, true)) low_.push(n);
    }

    /// A node with a single option has no edges, since normalization moves all of their costs to the neighbours.
    [[nodiscard]] bool is_low(NodeId n) const {
        assert(num_options(n) > 1 || degree(n) == 0);
        return degree(n) <= 2;
    }

    [[nodiscard]] Candidate candidate(NodeId n) const {
        const auto spread = std::ranges::max(nodes_[n].costs).value();
        return {.priority = rn_priority_.empty() ? 0 : rn_priority_[n],
                .degree   = degree(n),
                .score    = static_cast<double>(spread) / static_cast<double>(degree(n)),
                .node     = n};
    }

    /// Exact reductions first; RN takes the highest Candidate.
    NodeId next() {
        while (!dirty_.empty()) {
            const NodeId n  = fe::pop(dirty_);
            nodes_[n].dirty = false;
            if (!nodes_[n].alive) continue;
            prune(n);
            if (nodes_[n].dirty || is_low(n)) continue;
            if (const auto c = candidate(n); nodes_[n].queued < c) high_.push(nodes_[n].queued = c);
        }
        while (!low_.empty())
            if (const NodeId n = fe::pop(low_); nodes_[n].alive) return n;
        while (!high_.empty()) {
            const Candidate top = fe::pop(high_);
            Node& node          = nodes_[top.node];
            if (!node.alive || node.queued != top) continue;
            const Candidate now = candidate(top.node);
            if (now == top) return node.queued = {}, top.node;
            high_.push(node.queued = now);
        }
        return Graph::npos;
    }
    ///@}

    /// @name Reductions
    ///@{

    /// Charges the costs of `n` and its edges to its neighbours and removes it.
    void reduce(NodeId n) {
        make_src(n);
        switch (degree(n)) {
            case 0: ++statistics_.r0; break;
            case 1:
                ++statistics_.r1;
                fold_into_neighbour(n);
                break;
            case 2:
                ++statistics_.r2;
                contract(n);
                break;
            default:
                ++statistics_.rn;
                fold_locally_best_option(n);
                break;
        }

        nodes_[n].alive = false;
        for (const auto e : nodes_[n].edges) {
            erase(nodes_[edges_[e].dst].edges, e);
            touch(edges_[e].dst);
        }
        steps_.emplace_back(Step{.node = n, .kept = {}});
    }

    /// RI: c'_m(y) = c_m(y) + min_x ( c_n(x) + M(x, y) )
    void fold_into_neighbour(NodeId n) {
        const auto& [_, m, costs] = edges_[nodes_[n].edges.front()];
        const MatrixSpan best     = allocate_matrix(1, costs.cols(), Cost::inf());
        for (size_t x = 0; x < costs.rows(); ++x)
            fold_row(best.data(), costs.row(x), nodes_[n].costs[x], costs.cols());
        add_into(nodes_[m].costs.data(), best.data(), costs.cols());
    }

    /// RII: M'(i, j) = min_x ( c_n(x) + M_l(x, i) + M_r(x, j) )
    void contract(NodeId n) {
        const Edge l            = edges_[nodes_[n].edges[0]];
        const Edge r            = edges_[nodes_[n].edges[1]];
        const MatrixSpan merged = allocate_matrix(l.matrix.cols(), r.matrix.cols(), Cost::inf());
        for (size_t x = 0; x < num_options(n); ++x)
            for (size_t i = 0; i < merged.rows(); ++i)
                fold_row(merged.row(i), r.matrix.row(x), add_normalized(nodes_[n].costs[x], l.matrix[x, i]),
                         merged.cols());
        add_edge_costs(l.dst, r.dst, merged);
    }

    /// RN: commit to the locally best option and charge its matrix rows to the neighbours.
    void fold_locally_best_option(NodeId n) {
        OptionId best   = 0;
        Cost best_total = Cost::inf();
        for (OptionId x = 0; x < num_options(n); ++x) {
            Cost total = nodes_[n].costs[x];
            for (const auto e : nodes_[n].edges) {
                const auto& [_, m, costs] = edges_[e];
                Cost cheapest             = Cost::inf();
                for (OptionId y = 0; y < costs.cols(); ++y)
                    cheapest = min(cheapest, add_normalized(nodes_[m].costs[y], costs[x, y]));
                total += cheapest;
            }
            if (total < best_total) best_total = total, best = x;
        }
        for (const auto e : nodes_[n].edges) {
            const auto& [_, m, costs] = edges_[e];
            add_into(nodes_[m].costs.data(), costs.row(best), costs.cols());
        }
    }

    /// The option of its neighbour across `e` that each option of `n` forces, or empty if one leaves it a choice.
    [[nodiscard]] fe::View<OptionId> implied_options(EdgeId e, NodeId n) {
        const MatrixView costs = matrix(e, n);
        const Costs& m_costs   = nodes_[other_end(e, n)].costs;
        const fe::Span<OptionId> implied(arena_.allocate<OptionId>(costs.rows()), costs.rows());
        std::ranges::fill(implied, Graph::npos);
        for (OptionId i = 0; i < costs.rows(); ++i) {
            if (nodes_[n].costs[i].is_inf()) continue;
            for (OptionId j = 0; j < costs.cols(); ++j) {
                if (add_normalized(costs[i, j], m_costs[j]).is_inf()) continue;
                if (implied[i] != Graph::npos) return {};
                implied[i] = j;
            }
        }
        return implied;
    }

    /// RM (Buchwald et al. 2011): moves the other edges of a neighbour whose option `n` determines onto `n`.
    bool merge_neighbour(NodeId n) {
        for (const auto e : nodes_[n].edges) {
            const NodeId m = other_end(e, n);
            if (degree(m) < 2) continue;
            const auto implied = implied_options(e, n);
            if (implied.empty()) continue;

            for (const auto f : Edges(nodes_[m].edges)) {
                if (f == e) continue;
                const NodeId w          = other_end(f, m);
                const MatrixView costs  = matrix(f, m);
                const MatrixSpan merged = allocate_matrix(num_options(n), num_options(w), 0);
                for (OptionId i = 0; i < merged.rows(); ++i)
                    if (implied[i] != Graph::npos)
                        for (OptionId j = 0; j < merged.cols(); ++j)
                            merged[i, j] = costs[implied[i], j];
                erase(nodes_[m].edges, f);
                erase(nodes_[w].edges, f);
                add_edge_costs(n, w, merged);
                normalize_node(n); // reduce(m) only touches it once all edges have added up
                touch(w);
            }
            ++statistics_.rm;
            reduce(m);
            return true; // the edges of `n` changed
        }
        return false;
    }

    /// The best option of the removed `n`, whose neighbours have made their `choices`.
    [[nodiscard]] OptionId choose(NodeId n, const Choices& choices) const {
        Costs totals = nodes_[n].costs;
        for (const auto e : nodes_[n].edges)
            for (OptionId x = 0; x < totals.size(); ++x)
                totals[x] += edges_[e].matrix[x, choices[edges_[e].dst]];
        return size_t(std::ranges::min_element(totals) - totals.begin());
    }
    ///@}

    fe::Arena arena_;
    fe::Vector<Node> nodes_;
    fe::Vector<Edge> edges_;
    fe::Vector<Step> steps_;
    std::stack<NodeId, fe::Vector<NodeId>> low_, dirty_;
    std::priority_queue<Candidate, fe::Vector<Candidate>> high_;
    fe::View<size_t> rn_priority_;
    Statistics statistics_;
};

} // namespace

Cost evaluate(const Graph& graph, fe::View<OptionId> choices) {
    Cost total = 0;

    for (const auto n : graph.nodes()) {
        assert(n < choices.size() && "evaluate: choices is too short");
        const auto costs = graph.node_costs(n);
        assert(choices[n] < costs.size() && "evaluate: option index out of range");
        total += costs[choices[n]];
    }
    for (const auto e : graph.edges()) {
        const auto [src, dst] = graph.edge(e);
        total += graph.edge_matrix(e)[choices[src], choices[dst]];
    }
    return total;
}

fe::Bitset conflicts(const Graph& graph, fe::View<OptionId> choices) {
    fe::Bitset result;
    for (const auto n : graph.nodes()) {
        assert(n < choices.size() && "conflicts: choices is too short");
        if (graph.node_costs(n)[choices[n]].is_inf()) result.set(n);
    }
    for (const auto e : graph.edges()) {
        const auto [src, dst] = graph.edge(e);
        if (graph.edge_matrix(e)[choices[src], choices[dst]].is_inf()) result.set(src).set(dst);
    }
    return result;
}

Solution solve(const Graph& graph, fe::View<size_t> rn_priority) {
    Solver solver{graph, rn_priority};
    Solution solution;
    solution.choices    = solver.run();
    solution.cost       = evaluate(graph, solution.choices);
    solution.statistics = solver.statistics();
    if (!solution.feasible()) solution.conflicts = conflicts(graph, solution.choices);
    return solution;
}

} // namespace pbqp
