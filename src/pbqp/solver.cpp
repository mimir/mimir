#include "pbqp/solver.h"

#include <cassert>
#include <cstddef>
#include <cstdint>

#include <algorithm>
#include <array>
#include <queue>
#include <ranges>
#include <stack>
#include <tuple>
#include <utility>

#include <ankerl/unordered_dense.h>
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
/// An option that costs inf is forbidden but stays where it is, so an option has the same id everywhere.
/// Everything lives until the solver is done: once a node is removed, nothing writes to it or its edges anymore, so
/// choose() finds them as they were.
class Solver {
public:
    Solver(const Graph& graph, fe::View<size_t> rn_priority) {
        assert((rn_priority.empty() || rn_priority.size() >= graph.num_nodes())
               && "solve: rn_priority does not cover every node");
        for (const auto n : graph.nodes()) {
            const auto costs = graph.node_costs(n);
            Node& node       = nodes_.emplace_back();
            node.costs.assign(costs.begin(), costs.end());
            node.num_allowed = costs.size();
            if (!rn_priority.empty()) node.priority = rn_priority[n];
        }
        ankerl::unordered_dense::map<std::pair<const Cost*, size_t>, Traits> traits; // the graph shares equal matrices
        for (const auto e : graph.edges()) {
            const auto [src, dst]   = graph.edge(e);
            const MatrixView matrix = graph.edge_matrix(e);
            const auto [i, fresh]   = traits.try_emplace(std::pair(matrix.data(), matrix.rows()));
            if (fresh) i->second = analyze(matrix);
            link(src, dst, matrix).traits = i->second;
        }
        for (const auto e : graph.edges())
            normalize_edge(e, Cost::min());
        for (const auto n : graph.nodes())
            touch(n);
    }

    [[nodiscard]] Choices run() {
        while (step()) {}

        Choices choices(nodes_.size(), 0);
        for (const auto n : std::views::reverse(removed_))
            choices[n] = choose(n, choices);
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

    /// Merging `m` into `n`, neighbours across `edge`, commits both to `partners`.
    struct Match {
        EdgeId edge = 0;
        NodeId n    = 0;
        NodeId m    = 0;
        fe::Vector<OptionId> partners; ///< The only option of `m` that costs nothing along with one of `n`, or npos.
        size_t num_partners = 0;       ///< How many options of `n` have a partner.
        Cost regret         = 0;       ///< How much more both have to pay at least if they pick no partners.
    };

    /// RM takes the highest regret, then the lowest loss, then the least effect on the end that RN decides first.
    struct Rank {
        Cost regret     = 0;
        Cost loss       = 0;
        size_t num_lost = 0; ///< How many options that end loses; the other one gives up its place.
        EdgeId edge     = 0;

        auto operator<=>(const Rank& other) const {
            return std::tie(regret, other.loss, other.num_lost, edge)
               <=> std::tie(other.regret, loss, num_lost, other.edge);
        }
        bool operator==(const Rank&) const = default;
    };

    struct Node {
        Costs costs;
        Edges edges;
        size_t priority    = 0;
        size_t num_allowed = 0; ///< As of the last propagate().
        Candidate queued;       ///< Its valid entry in `high_`, never below its candidate().
        bool alive = true;
        bool low   = false;
        bool dirty = false;
    };

    /// Properties of a matrix that its ends cannot change by losing options.
    struct Traits {
        bool hard                     = false; ///< It forbids pairs of options, and all others cost nothing.
        bool symmetric                = false;
        std::array<size_t, 2> forbids = {}; ///< An option of the other end forbids at most that many of `src`/`dst`.
    };

    struct Edge {
        NodeId src = 0;
        NodeId dst = 0;
        MatrixView matrix;   ///< Row-major with the options of `src` as rows; the Graph's unless `own`.
        MatrixSpan own = {}; ///< The same as `matrix`, but to write to.
        Traits traits  = {};
        Rank queued    = {}; ///< Its valid entry in `pairs_`.
        bool alive     = true;
    };

    /// @name Working Copy
    ///@{
    [[nodiscard]] size_t degree(NodeId n) const { return nodes_[n].edges.size(); }
    [[nodiscard]] size_t num_options(NodeId n) const { return nodes_[n].costs.size(); }
    [[nodiscard]] bool allows(NodeId n, OptionId x) const { return !nodes_[n].costs[x].is_inf(); }
    [[nodiscard]] NodeId other_end(EdgeId e, NodeId n) const {
        return edges_[e].src == n ? edges_[e].dst : edges_[e].src;
    }

    /// Whether RN decides `m` before `n`.
    [[nodiscard]] bool before(NodeId m, NodeId n) const { return nodes_[m].priority > nodes_[n].priority; }
    [[nodiscard]] std::pair<NodeId, NodeId> ordered_ends(EdgeId e) const {
        const NodeId src = edges_[e].src, dst = edges_[e].dst;
        return before(dst, src) ? std::pair(dst, src) : std::pair(src, dst);
    }

    /// An option of its neighbour across `e` forbids at most that many of `n`.
    [[nodiscard]] size_t forbidden(EdgeId e, NodeId n) const { return edges_[e].traits.forbids[edges_[e].src != n]; }

    /// Entry `(r, c)` is `f(r, c)`.
    template<class F>
    [[nodiscard]] MatrixSpan make_matrix(size_t rows, size_t cols, F f) {
        const MatrixSpan matrix(arena_.allocate<Cost>(rows * cols), rows, cols);
        for (size_t r = 0; r < rows; ++r)
            for (size_t c = 0; c < cols; ++c)
                matrix[r, c] = f(r, c);
        return matrix;
    }

    [[nodiscard]] MatrixSpan copy(MatrixView matrix) {
        return make_matrix(matrix.rows(), matrix.cols(), [matrix](size_t r, size_t c) { return matrix[r, c]; });
    }

    /// The options of `n`, an end of `e`, are the rows.
    [[nodiscard]] MatrixView matrix(EdgeId e, NodeId n) const {
        const Edge& edge = edges_[e];
        return edge.src == n || edge.traits.symmetric ? edge.matrix : edge.matrix.transposed();
    }

    /// Like matrix(), but row-major.
    [[nodiscard]] MatrixView rows(EdgeId e, NodeId n) {
        const MatrixView costs = matrix(e, n);
        return costs.row_major() ? costs : copy(costs);
    }

    /// Like matrix(), but to write to; the Traits are unknown until normalize_edge().
    [[nodiscard]] MatrixSpan own(EdgeId e, NodeId n) {
        Edge& edge = edges_[e];
        if (edge.own.data() == nullptr) edge.matrix = edge.own = copy(edge.matrix);
        edge.traits = {};
        return edge.src == n ? edge.own : edge.own.transposed();
    }

    [[nodiscard]] static Traits analyze(MatrixView matrix) {
        Traits result{.hard = true, .symmetric = matrix.rows() == matrix.cols()};
        fe::Vector<size_t> rows(matrix.rows(), 0), cols(matrix.cols(), 0);
        for (OptionId x = 0; x < matrix.rows(); ++x) {
            for (OptionId y = 0; y < matrix.cols(); ++y) {
                const Cost cost = matrix[x, y];
                result.hard &= cost == 0 || cost.is_inf();
                result.symmetric = result.symmetric && cost == matrix[y, x];
                if (cost.is_inf()) ++rows[x], ++cols[y];
            }
        }
        result.forbids = {std::ranges::max(cols), std::ranges::max(rows)};
        result.hard &= result.forbids[0] != 0;
        return result;
    }

    Edge& link(NodeId m, NodeId n, MatrixView matrix) {
        assert(matrix.row_major() && matrix.rows() == num_options(m) && matrix.cols() == num_options(n));
        nodes_[m].edges.emplace_back(edges_.size());
        nodes_[n].edges.emplace_back(edges_.size());
        return edges_.emplace_back(Edge{.src = m, .dst = n, .matrix = matrix});
    }

    void unlink(EdgeId e) {
        edges_[e].alive = false;
        for (const auto n : {edges_[e].src, edges_[e].dst}) {
            erase(nodes_[n].edges, e);
            touch(n);
        }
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
            e                     = edges_.size();
            link(m, n, costs).own = costs;
        } else {
            const MatrixSpan sum = own(e, m);
            for (size_t r = 0; r < sum.rows(); ++r)
                for (size_t c = 0; c < sum.cols(); ++c)
                    sum[r, c] = add_normalized(sum[r, c], costs[r, c]);
        }
        normalize_edge(e);
    }
    ///@}

    /// @name Normalization
    /// Among the allowed options, each node and each row and column of a matrix has a zero.
    ///@{
    void normalize_node(NodeId n) {
        Costs& costs       = nodes_[n].costs;
        const Cost minimum = std::ranges::fold_left(costs, Cost::inf(), min);
        if (minimum == 0 || minimum.is_inf()) return;
        for (auto& cost : costs)
            cost = sub_normalized(cost, minimum);
    }

    /// Moves the cheapest cost that `e` charges each option of `n` into `n`; no cost of `e` is below `floor`.
    /// Whatever `e` charges a forbidden option becomes 0.
    void move_minima(EdgeId e, NodeId n, Cost floor = 0) {
        const NodeId m = other_end(e, n);
        bool moved     = false;
        for (OptionId x = 0; x < num_options(n); ++x) {
            const MatrixView costs = matrix(e, n);
            Cost minimum           = Cost::inf();
            if (allows(n, x))
                for (OptionId y = 0; y < costs.cols() && minimum != floor; ++y)
                    if (allows(m, y)) minimum = min(minimum, costs[x, y]);
            if (minimum == 0) continue;
            moved |= allows(n, x);
            nodes_[n].costs[x] += minimum;
            if (edges_[e].traits.hard) continue;
            const MatrixSpan row = own(e, n);
            for (OptionId y = 0; y < row.cols(); ++y)
                row[x, y] = allows(m, y) ? sub_normalized(row[x, y], minimum) : 0;
        }
        if (moved) touch(n);
    }

    /// An edge without costs leaves its ends independent.
    bool drop_if_zero(EdgeId e) {
        const NodeId src = edges_[e].src, dst = edges_[e].dst;
        const MatrixView costs = edges_[e].matrix;
        for (OptionId x = 0; x < costs.rows(); ++x)
            if (allows(src, x))
                for (OptionId y = 0; y < costs.cols(); ++y)
                    if (costs[x, y] != 0 && allows(dst, y)) return false;
        unlink(e);
        return true;
    }

    /// Whether each option of either end leaves the other one a choice that costs nothing.
    [[nodiscard]] bool is_loose(EdgeId e) const {
        const auto loose = [&](NodeId n) { return nodes_[n].num_allowed > forbidden(e, n) + 1; };
        return edges_[e].traits.hard && loose(edges_[e].src) && loose(edges_[e].dst);
    }

    void normalize_edge(EdgeId e, Cost floor = 0) {
        if (!is_loose(e)) {
            move_minima(e, edges_[e].src, floor);
            move_minima(e, edges_[e].dst);
        }
        if (drop_if_zero(e)) return;
        if (edges_[e].own.data() != nullptr) edges_[e].traits = analyze(edges_[e].matrix);
        if (!is_loose(e)) pairs_.push(edges_[e].queued = {.regret = Cost::inf(), .edge = e});
    }

    /// Follows up on the options that `n` has lost since the last call.
    void propagate(NodeId n) {
        const auto num_allowed
            = size_t(std::ranges::count_if(nodes_[n].costs, [](Cost cost) { return !cost.is_inf(); }));
        if (std::exchange(nodes_[n].num_allowed, num_allowed) == num_allowed) return;
        for (const auto e : Edges(nodes_[n].edges))
            if (num_allowed != 0)
                normalize_edge(e);
            else
                unlink(e); // the graph has no solution, but the other nodes may still get along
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

    [[nodiscard]] bool is_low(NodeId n) const { return degree(n) <= 2; }

    [[nodiscard]] Candidate candidate(NodeId n) const {
        Cost spread = 0;
        for (const auto cost : nodes_[n].costs)
            if (!cost.is_inf()) spread = std::max(spread, cost);
        return {.priority = nodes_[n].priority,
                .degree   = degree(n),
                .score    = static_cast<double>(spread.value()) / static_cast<double>(degree(n)),
                .node     = n};
    }

    /// Applies an exact reduction if there is one, else RM, else RN; returns whether there was anything to do.
    bool step() {
        while (!dirty_.empty()) {
            const NodeId n  = fe::pop(dirty_);
            nodes_[n].dirty = false;
            if (!nodes_[n].alive) continue;
            propagate(n);
            if (nodes_[n].dirty || is_low(n)) continue;
            if (const auto c = candidate(n); nodes_[n].queued < c) high_.push(nodes_[n].queued = c);
        }
        while (!low_.empty()) {
            const NodeId n = fe::pop(low_);
            nodes_[n].low  = false;
            if (nodes_[n].alive && is_low(n)) return reduce(n), true; // a merge may have added edges since
        }
        while (!pairs_.empty()) {
            const Rank top = fe::pop(pairs_);
            Edge& edge     = edges_[top.edge];
            if (!edge.alive || edge.queued != top) continue;
            const Match match = this->match(top.edge);
            edge.queued       = rank(match);
            if (edge.queued >= top) {
                if (merge(match)) return true;
            } else if (edge.queued.regret != 0) {
                pairs_.push(edge.queued);
            }
        }
        while (!high_.empty()) {
            const Candidate top = fe::pop(high_);
            Node& node          = nodes_[top.node];
            if (!node.alive || node.queued != top) continue;
            const Candidate now = candidate(top.node);
            if (now == top) return node.queued = {}, reduce(top.node), true;
            high_.push(node.queued = now);
        }
        return false;
    }
    ///@}

    /// @name Reductions
    ///@{

    /// Charges the costs of `n` and its edges to its neighbours and removes it.
    void reduce(NodeId n) {
        switch (degree(n)) {
            case 0: break;
            case 1: fold_into_neighbour(n); break;
            case 2: contract(n); break;
            default: fold_locally_best_option(n); break;
        }

        nodes_[n].alive = false;
        for (const auto e : nodes_[n].edges) {
            const NodeId m  = other_end(e, n);
            edges_[e].alive = false;
            erase(nodes_[m].edges, e);
            touch(m);
        }
        removed_.emplace_back(n);
    }

    /// RI: c'_m(y) = c_m(y) + min_x ( c_n(x) + M(x, y) )
    void fold_into_neighbour(NodeId n) {
        const EdgeId e         = nodes_[n].edges.front();
        const MatrixView costs = rows(e, n);
        Costs best(costs.cols(), Cost::inf());
        for (size_t x = 0; x < costs.rows(); ++x)
            fold_row(best.data(), costs.row(x), nodes_[n].costs[x], costs.cols());
        add_into(nodes_[other_end(e, n)].costs.data(), best.data(), costs.cols());
    }

    /// RII: M'(i, j) = min_x ( c_n(x) + M_l(x, i) + M_r(x, j) )
    void contract(NodeId n) {
        const EdgeId l = nodes_[n].edges[0], r = nodes_[n].edges[1];
        const MatrixView left = matrix(l, n), right = rows(r, n);
        const MatrixSpan merged = make_matrix(left.cols(), right.cols(), [](size_t, size_t) { return Cost::inf(); });
        for (size_t x = 0; x < num_options(n); ++x)
            if (allows(n, x))
                for (size_t i = 0; i < merged.rows(); ++i)
                    fold_row(merged.row(i), right.row(x), add_normalized(nodes_[n].costs[x], left[x, i]),
                             merged.cols());
        add_edge_costs(other_end(l, n), other_end(r, n), merged);
    }

    /// RN: commit to the locally best option and charge its matrix rows to the neighbours.
    void fold_locally_best_option(NodeId n) {
        Costs totals = nodes_[n].costs;
        for (const auto e : nodes_[n].edges) {
            const MatrixView costs = matrix(e, n);
            const Costs& others    = nodes_[other_end(e, n)].costs;
            for (OptionId x = 0; x < costs.rows(); ++x) {
                if (totals[x].is_inf()) continue;
                Cost cheapest = Cost::inf();
                for (OptionId y = 0; y < costs.cols() && cheapest != 0; ++y)
                    cheapest = min(cheapest, add_normalized(others[y], costs[x, y]));
                totals[x] += cheapest;
            }
        }
        const auto best = size_t(std::ranges::min_element(totals) - totals.begin());
        for (const auto e : nodes_[n].edges) {
            const MatrixView costs = matrix(e, n);
            Costs& others          = nodes_[other_end(e, n)].costs;
            for (OptionId y = 0; y < costs.cols(); ++y)
                others[y] = add_normalized(others[y], costs[best, y]);
        }
    }

    [[nodiscard]] Match match(EdgeId e, NodeId n) const {
        const NodeId m         = other_end(e, n);
        const MatrixView costs = matrix(e, n);
        const Costs& others    = nodes_[m].costs;
        Match result{.edge = e, .n = n, .m = m, .partners = fe::Vector<OptionId>(costs.rows(), Graph::npos)};
        Cost with = Cost::inf(), without = Cost::inf();
        for (OptionId x = 0; x < costs.rows(); ++x) {
            if (!allows(n, x)) continue;
            size_t zeros     = 0;
            OptionId partner = Graph::npos;
            for (OptionId y = 0; y < costs.cols() && zeros < 2; ++y)
                if (costs[x, y] == 0 && allows(m, y)) partner = ++zeros == 1 ? y : Graph::npos;
            if (partner != Graph::npos) {
                ++result.num_partners;
                result.partners[x] = partner;
                with               = min(with, add_normalized(nodes_[n].costs[x], others[partner]));
            }
            Cost other = Cost::inf();
            for (OptionId y = 0; y < costs.cols(); ++y)
                if (y != partner) other = min(other, add_normalized(costs[x, y], others[y]));
            without = min(without, add_normalized(nodes_[n].costs[x], other));
        }
        if (with < without) result.regret = sub_normalized(without, with);
        return result;
    }

    /// The better way to merge the ends of `e`; the one with fewer edges goes if both are equally good.
    [[nodiscard]] Match match(EdgeId e) const {
        NodeId n = edges_[e].src, m = edges_[e].dst;
        if (degree(n) < degree(m)) std::swap(n, m);
        Match result = match(e, n);
        if (result.num_partners == nodes_[n].num_allowed && result.num_partners == nodes_[m].num_allowed)
            return result; // the other way round, the partners are the same
        Match other = match(e, m);
        return result.regret < other.regret ? other : result;
    }

    /// The regret of all edges that cannot save anything anymore once the ends of `e` are merged: they lead to a common
    /// neighbour that the other end interferes with.
    [[nodiscard]] Cost loss(EdgeId e) const {
        NodeId n = edges_[e].src, m = edges_[e].dst;
        if (degree(m) < degree(n)) std::swap(m, n);
        Cost result = 0;
        for (const auto f : nodes_[n].edges) {
            const EdgeId g = find_edge(m, other_end(f, n));
            if (g == Graph::npos || edges_[f].traits.hard == edges_[g].traits.hard) continue;
            const Cost regret = edges_[edges_[f].traits.hard ? g : f].queued.regret;
            if (!regret.is_inf()) result += regret;
        }
        return result;
    }

    [[nodiscard]] Rank rank(const Match& match) const {
        const size_t num_allowed = nodes_[ordered_ends(match.edge).first].num_allowed;
        return {.regret   = match.regret,
                .loss     = match.regret == 0 ? 0 : loss(match.edge),
                .num_lost = num_allowed - std::min(num_allowed, match.num_partners),
                .edge     = match.edge};
    }

    /// Whether the options of `m` across `e` have the same costs as those of `n` across `f`.
    [[nodiscard]] bool same(EdgeId e, NodeId m, EdgeId f, NodeId n) const {
        const MatrixView a = matrix(e, m), b = matrix(f, n);
        return a.data() == b.data() && a.row_major() == b.row_major();
    }

    /// How many options of `n` are gone at most once RN has decided all neighbours of a higher priority.
    [[nodiscard]] size_t threat(NodeId n) const {
        size_t result = 0;
        for (const auto e : nodes_[n].edges)
            if (before(other_end(e, n), n)) result += forbidden(e, n);
        return result;
    }

    /// Whether RN still finds an option for each node if the ends of `e` become one node with `num_allowed` options.
    /// An exact merge passes npos, as it takes no option from the ends that they could have chosen.
    [[nodiscard]] bool is_safe(EdgeId e, size_t num_allowed, bool identity) const {
        const auto [early, late] = ordered_ends(e);
        size_t threats           = threat(early);
        for (const auto f : nodes_[late].edges) {
            const NodeId n = other_end(f, late);
            if (n == early || !before(n, late)) continue;
            const EdgeId g = find_edge(n, early);
            if (identity && g != Graph::npos && edges_[f].traits.hard && same(f, late, g, early)) continue;
            if (before(n, early))
                threats += forbidden(f, late);
            else if (nodes_[n].num_allowed <= threat(n) + forbidden(f, n))
                return false;
        }
        return num_allowed > threats;
    }

    /// RM: commits two neighbours to their partners, so that one of them can take over the other's edges.
    /// This is exact if they have no other choice (Buchwald et al. 2011).
    /// Requires `queued` of the edge to be the rank() of `match`.
    bool merge(const Match& match) {
        const auto& [e, n, m, partners, num_partners, regret] = match;
        const bool exact                                      = regret.is_inf();
        bool identity = num_options(n) == num_options(m), one_to_one = true;
        for (OptionId x = 0; x < partners.size(); ++x) {
            if (partners[x] == Graph::npos) continue;
            identity &= partners[x] == x;
            one_to_one &= std::ranges::count(partners, partners[x]) == 1;
        }
        if (!exact && (!one_to_one || regret < edges_[e].queued.loss)) return false;
        // If each end determines the other one, RN decides both at once anyway.
        if (!(exact && one_to_one) && !is_safe(e, exact ? Graph::npos : num_partners, identity)) return false;

        const MatrixSpan fixed = own(e, n);
        for (OptionId x = 0; x < fixed.rows(); ++x)
            for (OptionId y = 0; y < fixed.cols(); ++y)
                if (y != partners[x]) fixed[x, y] = Cost::inf();

        for (const auto f : Edges(nodes_[m].edges)) {
            if (f == e) continue;
            const NodeId w = other_end(f, m);
            const EdgeId g = find_edge(n, w);
            if (identity && g == Graph::npos) {
                (edges_[f].src == m ? edges_[f].src : edges_[f].dst) = n;
                erase(nodes_[m].edges, f);
                nodes_[n].edges.emplace_back(f);
                continue;
            }
            if (!identity || !edges_[f].traits.hard || !same(f, m, g, n)) {
                const MatrixView costs = matrix(f, m);
                add_edge_costs(n, w, make_matrix(num_options(n), num_options(w), [&](OptionId x, OptionId y) {
                                   return partners[x] == Graph::npos ? Cost(0) : costs[partners[x], y];
                               }));
            }
            unlink(f);
        }
        nodes_[n].priority    = std::max(nodes_[n].priority, nodes_[m].priority);
        nodes_[n].num_allowed = Graph::npos; // propagate() has to visit the edges of `m`, too
        reduce(m);
        return true;
    }

    /// The best option of the removed `n`, whose neighbours have made their `choices`.
    [[nodiscard]] OptionId choose(NodeId n, const Choices& choices) const {
        Costs totals = nodes_[n].costs;
        for (const auto e : nodes_[n].edges)
            for (OptionId x = 0; x < totals.size(); ++x)
                totals[x] += matrix(e, n)[x, choices[other_end(e, n)]];
        return size_t(std::ranges::min_element(totals) - totals.begin());
    }
    ///@}

    fe::Arena arena_;
    fe::Vector<Node> nodes_;
    fe::Vector<Edge> edges_;
    fe::Vector<NodeId> removed_;
    std::stack<NodeId, fe::Vector<NodeId>> low_, dirty_;
    std::priority_queue<Rank, fe::Vector<Rank>> pairs_;
    std::priority_queue<Candidate, fe::Vector<Candidate>> high_;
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
    solution.choices = solver.run();
    solution.cost    = evaluate(graph, solution.choices);
    if (!solution.feasible()) solution.conflicts = conflicts(graph, solution.choices);
    return solution;
}

} // namespace pbqp
