#pragma once

#include <ostream>
#include <set>
#include <string>
#include <vector>

#include "mim/ast/ast.h"

namespace mim::ast {

/// @p sym as a C++ identifier: a keyword gets a trailing `_`.
std::string cpp_id(Sym sym);

/// Reports each cycle of `norm` @p rules that normalize each other forever.
void check_norm_cycles(AST& ast, const std::vector<const LetDecl*>& rules);

/// Emits the C++ function @p name that the `norm` @p rules form.
/// If @p registered, an axiom names it as its normalizer, so it replaces a hand-written one.
/// Otherwise, it is a helper that the hand-written normalizer of the rules' axiom calls.
/// @p plugins receives every plugin whose annexes the generated code refers to.
void emit_norm(std::ostream& os,
               AST& ast,
               std::set<std::string>& plugins,
               Sym name,
               const std::vector<const LetDecl*>& rules,
               bool registered);

} // namespace mim::ast
