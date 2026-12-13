#pragma once

#include <mim/world.h>

#include "mim/plug/refly/autogen.h"

namespace mim::plug::refly {

/// Decides the assertion `refly.alpha.e` or `refly.alpha.ne` of @p arg and reports an error if it fails.
/// @returns `nullptr` while undecided - or, if @p final, reports that as an error, too.
const Def* assert_alpha(alpha id, const Def* arg, bool final);

} // namespace mim::plug::refly
