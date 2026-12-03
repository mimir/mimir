#pragma once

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
    const Def* def() const { return def_; }
    operator const Def*() const { return def_; }
    const Def* operator->() const { return def_; }
    bool operator==(Use other) const { return this->def_ == other.def_ && this->index_ == other.index_; }

private:
    const Def* def_;
    size_t index_;
};

struct UseHash {
    using is_avalanching = void;

    inline size_t operator()(Use use) const {
        return fe::hash_combine(0, u64(use.index()) << 32_u64 | u64(use->gid()));
    }
};

struct UseEq {
    bool operator()(Use u1, Use u2) const { return u1 == u2; }
};

using Uses = ankerl::unordered_dense::set<Use, UseHash, UseEq>;

/// The users of each Def reachable from a set of roots: a snapshot that a rewrite invalidates.
/// Being computed from roots, it never sees dead code.
class UseMap {
public:
    UseMap() = default;
    /// The uses within @p nest, types included; its mutables are roots, and no use of a mutable is recorded.
    explicit UseMap(const Nest& nest);
    /// The uses as an operand of everything reachable from the externals of @p world, mutables included.
    explicit UseMap(const World& world);

    const Uses& uses(const Def* def) const {
        if (auto uses = fe::lookup(def2uses_, def)) return *uses;
        return empty_;
    }
    const Uses& operator[](const Def* def) const { return uses(def); }
    size_t num_uses(const Def* def) const { return uses(def).size(); }
    auto defs() const { return def2uses_ | std::views::keys; } ///< Every Def with a use.

private:
    Uses empty_;
    DefMap<Uses> def2uses_;
};

} // namespace mim
