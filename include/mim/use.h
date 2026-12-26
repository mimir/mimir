#pragma once

#include <algorithm>
#include <ranges>

#include <fe/container.h>
#include <fe/vector.h>

#include "mim/nest.h"

namespace mim {

/// A Def `u` which uses Def `d` as `i^th` operand is a Use with Use::index `i` of Def `d`.
class Use {
public:
    static constexpr size_t Type = -1uz;

    Use() {}
    Use(const Def* def, size_t index)
        : def_(def)
        , index_(index) {}

    size_t index() const { return index_; }
    operator const Def*() const { return def_; }
    const Def* operator->() const { return def_; }
    bool operator==(const Use&) const = default;
    /// The App whose callee this is, if any.
    const App* isa_call() const;

private:
    const Def* def_;
    size_t index_;
};

using Uses = fe::Vector<Use>;

/// The users of each Def reachable from a set of roots through Def::deps: a snapshot that a rewrite invalidates.
/// Being computed from roots, it never sees dead code.
class UseMap {
public:
    UseMap() = default;
    /// The uses within @p nest; its mutables are roots, and no use of a mutable is recorded.
    explicit UseMap(const Nest& nest);
    /// The uses of everything reachable from the externals of @p world, mutables included.
    explicit UseMap(const World& world);
    /// As above but starts at @p roots.
    explicit UseMap(Defs roots);

    fe::View<Use> uses(const Def* def) const {
        if (auto uses = fe::lookup(def2uses_, def)) return *uses;
        return {};
    }
    fe::View<Use> operator[](const Def* def) const { return uses(def); }
    size_t num_uses(const Def* def) const { return uses(def).size(); }
    /// Is @p def only ever a callee?
    bool is_known(const Def* def) const { return std::ranges::all_of(uses(def), &Use::isa_call); }
    auto defs() const { return def2uses_ | std::views::keys; } ///< Every Def with a use.

    /// @name Reads
    /// A Tuple or a Pack does not read its components but passes them on to whatever reads it.
    ///@{
    /// How often @p def is read; `f (x, x)`, whose argument is `‹2; x›`, reads `x` twice.
    size_t num_reads(const Def* def) const;
    /// The only Def that reads @p def, however often, if any.
    const Def* sole_reader(const Def* def) const;
    ///@}

private:
    DefMap<Uses> def2uses_;
};

} // namespace mim
