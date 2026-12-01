#pragma once

#include <nanobind/nanobind.h>

#include "mim/axm.h"
#include "mim/check.h"
#include "mim/def.h"
#include "mim/lam.h"
#include "mim/nom.h"
#include "mim/rule.h"
#include "mim/single.h"
#include "mim/tuple.h"
#include "mim/variant.h"

namespace nanobind::detail {

/// Tells nanobind which Python class a `mim::Def*` should surface as.
///
/// nanobind normally recovers the most-derived type via `typeid(*ptr)`, but that only works for
/// *polymorphic* C++ types - and mim::Def deliberately has no vtable, since a vptr would cost 8 bytes on
/// every single node in the World (its former `virtual`s are dispatched on Def::node() instead; see the
/// dispatchers in def.cpp). Def carries its own type tag, so map Def::node() back to the matching
/// `std::type_info`. Without this hook every Def reaches Python as the base `Def` instead of as `App`,
/// `Lam`, ... - which is exactly what py/tests/nodes.py::test_every_node_constructs checks.
///
/// This is sound because Def is the *first* (and only non-empty) base of every node class, so a
/// `Def*` and the derived pointer share one address.
template<>
struct type_hook<mim::Def> {
    static const std::type_info* get(mim::Def* def) {
        if (!def) return &typeid(mim::Def);
        switch (def->node()) {
#define CODE(n, _) \
    case mim::Node::n: return &typeid(mim::n);
            MIM_NODE(CODE)
#undef CODE
            default: return &typeid(mim::Def);
        }
    }
};

/// Converts a fe::u128 - the type of mim::flags_t and mim::nat_t - from and to a Python `int`.
/// nanobind only knows integers of up to 64 bits, and fe::u128 may even be the class fe::UInt128.
template<>
struct type_caster<fe::u128> {
    NB_TYPE_CASTER(fe::u128, const_name("int"))

    bool from_python(handle src, uint8_t, cleanup_list*) noexcept {
        if (!PyLong_Check(src.ptr())) return false;
        auto hi = steal(PyNumber_Rshift(src.ptr(), steal(PyLong_FromLong(64)).ptr()));
        auto h  = hi.is_valid() ? PyLong_AsUnsignedLongLong(hi.ptr()) : 0; // rejects a negative or too large `src`
        if (PyErr_Occurred()) {
            PyErr_Clear();
            return false;
        }
        value = fe::make_u128(h, PyLong_AsUnsignedLongLongMask(src.ptr()));
        return true;
    }

    static handle from_cpp(fe::u128 v, rv_policy, cleanup_list*) noexcept {
        auto hi   = steal(PyLong_FromUnsignedLongLong(uint64_t(v >> 64)));
        auto lo   = steal(PyLong_FromUnsignedLongLong(uint64_t(v)));
        auto bits = steal(PyLong_FromLong(64));
        auto sh   = steal(PyNumber_Lshift(hi.ptr(), bits.ptr()));
        return PyNumber_Or(sh.ptr(), lo.ptr());
    }
};

} // namespace nanobind::detail
