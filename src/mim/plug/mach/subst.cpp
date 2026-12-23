#include "mim/plug/mach/subst.h"

namespace mim::plug::mach {

void Subst::set_version(const Def* def, const Def* new_def) {
    if (auto n = target().num_values(def); n != 1) {
        for (size_t i = 0; i != n; ++i)
            set_version(def->proj(n, i), new_def->proj(n, i));
    } else {
        reset();
        versions_[def] = new_def;
    }
}

const Def* Subst::rewrite(const Def* def) {
    if (target().is_mem(def)) return mem_;
    if (auto new_def = version(def)) return new_def;
    if (live().local(def)) {
        if (target().num_values(def) != 1) return rewrite_projs(def);
        // Only a lane has no version of its own.
        if (auto ex = def->isa<Extract>(); !ex || target().num_values(ex->tuple()) != 1) unavailable(def);
    }
    return BlockRewriter::rewrite(def);
}

} // namespace mim::plug::mach
