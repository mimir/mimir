#include "mim/plug/clos/autogen.h"

using namespace mim;
using namespace mim::plug;

namespace mim::plug::clos {
template<anno a>
const Def* normalize_anno(const Def*, const Def*, const Def*) {
    return nullptr; // always decline
}

MIM_clos_NORMALIZER_IMPL

} // namespace mim::plug::clos
