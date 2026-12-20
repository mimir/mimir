#pragma once

#include <functional>
#include <optional>

#include <fe/bitset.h>

#include <mim/def.h>
#include <mim/tuple.h>
#include <mim/world.h>

namespace mim::plug::clos {

/// Decides which non-closed Def%s an analysis treats as atoms, like a Var; it must be deterministic.
using IsAtom = std::function<bool(const Def*)>;

/// Tracks which projections of each Var a Def extracts; an empty Bitset means all of them.
class EXAnalysis {
private:
    using Map   = DefMap<fe::Bitset>;
    using State = GIDNodeMap<const Var*, Map>;

public:
    EXAnalysis(const Def* def, IsAtom is_atom = {})
        : is_atom_(std::move(is_atom)) {
        include(def);
    }

    /// Is @p def an atom according to @p pred? Var%s, their extractions and closed Def%s never are.
    static bool is_atom(const IsAtom& pred, const Def* def) {
        if (!pred || def->isa<Var>() || def->is_closed()) return false;
        if (auto ext = def->isa<Extract>(); ext && getVarOfExt(ext)) return false;
        return pred(def);
    }

    bool is_atom(const Def* def) const { return is_atom(is_atom_, def); }

    bool include(const EXAnalysis& other) {
        bool anychange = false;

        for (const auto& [var, map] : other.getState())
            for (const auto& [tuple, exstate] : map) {
                if (tuple->isa<Var>()) {
                    assert(tuple == var);
                    if (state_[var].contains(tuple) && state_[var].at(tuple).none()) continue;
                    if (exstate.none()) {
                        state_[var][tuple].clear();
                        anychange = true;
                        continue;
                    }

                    auto old_count = state_[var][tuple].count();
                    state_[var][tuple] |= exstate;
                    auto count = state_[var][tuple].count();

                    if (old_count != count) {
                        if (count >= tuple->num_tprojs()) state_[var][tuple].clear();
                        anychange = true;
                    }
                } else {
                    auto ext = tuple->isa<Extract>();
                    assert(ext);
                    if (isExtCovered(ext, state_[var])) continue;

                    auto old_count = state_[var][tuple].count();
                    state_[var][tuple] |= exstate;
                    auto count = state_[var][tuple].count();

                    if (old_count != count) {
                        // all projections of tuple are extracted: promote them to tuple
                        if (count >= tuple->num_tprojs()) {
                            auto it = state_[var].find(tuple);
                            assert(it != state_[var].end());
                            state_[var].erase(it);
                            include(tuple);
                        }
                        anychange = true;
                    }
                }
            }

        return anychange;
    }

    void include(const Def* def) {
        DefSet done;
        return include(def, done);
    }

    void include(const Def* def, DefSet& done) {
        if (auto a = done.emplace(def); !a.second) return;

        if (auto var = def->isa<Var>()) {
            auto& map = (state_[var] = {});
            map[var]  = {};
            return;
        }

        // an atom hides its ops, but its type is still part of it
        if (is_atom(def)) return include(def->type(), done);

        auto ext = def->isa<Extract>();
        auto var = ext ? getVarOfExt(ext) : nullptr;

        if (var) {
            auto& map = state_[var];

            if (isExtCovered(ext, map)) return;

            auto idx = getExtIdx(ext);

            if (idx)
                if (!map.contains(ext->tuple()) || !map[ext->tuple()].none()) map[ext->tuple()].set(*idx);

            // a dynamic index or a complete set of indices extracts all of tuple
            if (!idx || map[ext->tuple()].count() >= ext->tuple()->num_tprojs()) {
                if (ext->tuple()->isa<Var>()) {
                    assert(ext->tuple() == var);
                    map[ext->tuple()].clear();
                } else {
                    auto it = map.find(ext->tuple());
                    if (it != map.end()) map.erase(it);
                    return include(ext->tuple(), done);
                }
            }
        } else
            for (auto dep : def->deps())
                include(dep, done);
    }

    /// The Var, Extract, or atom in the state that covers @p def, if any.
    template<bool fast = false>
    std::optional<const Def*> getCovering(const Def* def) const {
        if (is_atom(def)) return def;

        if (auto var = def->isa<Var>()) {
            if (!state_.contains(var)) return {};
            if (!state_.at(var).contains(def)) return {};
            if (!state_.at(var).at(def).none()) return {};
            return def;
        }

        if (auto ext = def->isa<Extract>()) {
            auto var = getVarOfExt(ext);
            assert(var);
            if (!state_.contains(var)) return {};
            auto map = state_.at(var);
            return getCovering<fast>(ext, map, {});
        }

        return {};
    }

    /// The outermost covering of @p ext; with @p fast, the first one found, which may itself be covered.
    template<bool fast = false>
    std::optional<const Def*> getCovering(const Extract* ext, const Map& map, std::optional<const Def*> prev) const {
        auto idx = getExtIdx(ext);

        if (auto v = ext->tuple()->isa<Var>()) {
            if (!map.contains(v)) return prev;
            if (map.at(v).none()) return ext->tuple();
            auto found = getExt(ext->tuple(), map.at(v), idx);
            if (!found) return prev;
            return found;
        }

        auto tuple = ext->tuple()->isa<Extract>();
        assert(tuple);
        if (!idx || !map.contains(ext->tuple())) return getCovering<fast>(tuple, map, prev);

        auto found = getExt(ext->tuple(), map.at(ext->tuple()), idx);
        if constexpr (!fast) {
            if (!found) return prev;
            return getCovering<fast>(tuple, map, found);
        } else
            return found;
    }

    bool isExtCovered(const Extract* ext, const Map& map) { return getCovering<true>(ext, map, {}).has_value(); }

    /// Replaces every Def of @p old by its covering.
    template<bool fast = false>
    DefSet getCovering(const DefSet& old) const {
        DefSet set;

        for (auto d : old) {
            auto c = getCovering<fast>(d);
            assert(c && "the def in the given set must be in the current state");
            set.insert(c.value_or(d));
        }

        return set;
    }

    /// The index of @p ext if it is a literal and the tuple has more than one projection.
    static std::optional<size_t> getExtIdx(const Extract* ext) {
        auto a = Lit::isa<size_t>(ext->index());
        auto i = ext->tuple()->num_tprojs();

        if (a && i > 1) {
            assert(*a < i);
            return a;
        }
        return {};
    }

    static const Var* getVarOfExt(const Extract* ext) {
        const Def* tmp = ext->tuple();
        while (auto t = tmp->isa<Extract>())
            tmp = t->tuple();
        auto var = tmp->isa<Var>();
        return var;
    }

    std::optional<const Def*> getExt(const Def* tuple, const fe::Bitset& idx_map, std::optional<size_t> idx) const {
        // hash-conses to an existing Extract as long as idx_map stems from this analysis
        if (idx && idx_map[*idx]) return tuple->world().extract(tuple, *idx);
        return {};
    }

    const GIDNodeMap<const Var*, Map>& getState() const { return state_; }

private:
    IsAtom is_atom_;
    State state_ = {};
};

} // namespace mim::plug::clos
