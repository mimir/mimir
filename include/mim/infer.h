#pragma once

#include "mim/tuple.h"

namespace mim {

/// How World::call finds the implicit arguments of the axiom family @p Id; a plugin's `autogen.h` specializes it.
template<class Id>
struct Implicits {
    static constexpr size_t Num_Args = size_t(-1);
};

} // namespace mim

/// Reads the implicit arguments of an Axm off the types of its explicit ones, without any Hole.
/// The generated Implicits::solve of a plugin's `autogen.h` compose these functions.
/// Each one yields `nullptr` if its argument is `nullptr` or of another shape; World::call then infers with Hole%s.
namespace mim::infer {

const Def* type(const Def*);                               ///< The type of an argument, unless it has a Hole.
const Def* idx(const Def*);                                ///< `s` of `Idx s`.
const Def* arg(const Def*, flags_t axm, size_t depth = 0); ///< The argument of @p axm, @p depth groups before the last.
const Def* arg(const Def*, const Def* head, size_t depth); ///< As above but for the callee @p head.
const Def* arity(const Def*);                              ///< `n` of `«n; T»`, unless it has several axes.
const Def* elem(const Def*);                               ///< `T` of `«n; T»`.
const Def* elems(const Def*);                              ///< `Ts` of `«i: n; Ts#i»`.
const Def* dom(const Def*);                                ///< `T` of `T → U`.
const Def* codom(const Def*);                              ///< `U` of `T → U`.
const Def* component(const Def*, size_t n, size_t i);      ///< `T_i` of `[T_0, …, T_n-1]`.
const Def* proj(const Def*, size_t n, size_t i);           ///< `x_i` of `(x_0, …, x_n-1)`.
const Def* tuple(std::initializer_list<const Def*>);

} // namespace mim::infer
