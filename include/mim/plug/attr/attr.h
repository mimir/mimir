#pragma once

#include <mim/axm.h>
#include <mim/lam.h>

#include "mim/plug/attr/autogen.h"

namespace mim::plug::attr {

/// The attributes that @p def carries through attr.on, or `nullptr` if it carries none.
inline const Def* of(const Def* def) {
    if (auto wrapped = Axm::isa<on>(def)) return wrapped->decurry()->decurry()->arg();
    return nullptr;
}

/// The attribute of kind @p Id among @p attrs: an attribute is its axiom or an application of it, and
/// attr.all holds several.
/// @p attrs may be `nullptr`, so that `find<Id>(of(def))` asks whether @p def carries one.
template<class Id>
const Def* find(const Def* attrs) {
    if (!attrs) return nullptr;
    if (auto both = Axm::isa<all>(attrs)) {
        for (auto op : both->args<2>())
            if (auto res = find<Id>(op)) return res;
        return nullptr;
    }
    if (auto axm = attrs->isa<Axm>()) return axm->base() == Annex::base<Id>() ? attrs : nullptr;
    return Axm::isa<Id>(attrs) ? attrs : nullptr;
}

} // namespace mim::plug::attr
