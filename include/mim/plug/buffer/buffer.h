#pragma once

#include <mim/axm.h>
#include <mim/world.h>

#include "mim/plug/buffer/autogen.h"

namespace mim::plug::buffer {

/// The buffer type `buffer.Buf (r, s, T)`.
inline const Def* type_buf(const Def* r, const Def* s, const Def* T) {
    auto& w = r->world();
    return w.app(w.annex<Buf>(), {r, s, T});
}

/// `buffer.read (r, s, T) mem (buf, idx)` ↦ `[mem.M 0, T]` with `(r, s, T)` read off the type of @p buf.
inline const Def* op_read(const Def* mem, const Def* buf, const Def* idx) {
    return mem->world().call<read>(Axm::as<Buf>(buf->type())->arg(), mem, Defs{buf, idx});
}

/// `buffer.write (r, s, T) mem (buf, idx, val)` ↦ `[mem.M 0, buffer.Buf (r, s, T)]` with `(r, s, T)` read off the type
/// of @p buf.
inline const Def* op_write(const Def* mem, const Def* buf, const Def* idx, const Def* val) {
    return mem->world().call<write>(Axm::as<Buf>(buf->type())->arg(), mem, Defs{buf, idx, val});
}

/// `buffer.copy (r, s, T) mem (dst, src)` ↦ `mem.M 0` (copies the whole buffer `src` into `dst`) with `(r, s, T)` read
/// off the type of @p dst.
inline const Def* op_copy(const Def* mem, const Def* dst, const Def* src) {
    return mem->world().call<copy>(Axm::as<Buf>(dst->type())->arg(), mem, Defs{dst, src});
}

} // namespace mim::plug::buffer
