#pragma once

#include <map>

#include <mim/phase.h>
#include <mim/use.h>

#include "mim/plug/mach/target.h"

namespace mim::plug::mach {

/// Replaces a parameter `j` of a loop that always equals `i * c + d`, for another parameter `i` and a scale `c` of the
/// Target or `c = 1`, by that product, so isel folds it into an address and the loop carries one register less.
/// It undoes the strength reduction of `mem.seo` where every use of `j` is an address or a sum, which isel folds alike;
/// `compile.adce` then drops the dead `j`.
class Rescale : public RWPhase {
public:
    Rescale(World& world, flags_t annex, const Target& target)
        : RWPhase(world, annex)
        , target_(target) {}

private:
    struct Scaled {
        size_t i;
        const Def* c;
        const Def* d;
    };

    bool analyze() final;
    const Def* rewrite_imm_Extract(const Extract*) final;

    /// Is @p y `x * c + d`, given that each parameter in scaled_ is?
    bool scales(const Def* y, const Def* x, const Def* c, const Def* d);
    bool holds(Lam* lam, size_t j, Scaled s);
    /// Is every use of @p def an address of a load or store, a sum, a product with a literal if @p d is zero, or a
    /// parameter in scaled_?
    bool folds(const Def* def, const Def* d);
    std::pair<Lam*, const Scaled*> scaled_of(const Def*) const;

    const Target& target_;
    UseMap uses_;
    LamMap<fe::Vector<const App*>> calls_;
    LamMap<std::map<size_t, Scaled>> scaled_;
};

} // namespace mim::plug::mach
