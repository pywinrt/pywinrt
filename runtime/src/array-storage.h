// The elements a winrt.system.Array holds when their type is a type code
// rather than a C++ type, which is the one thing py::ComArray<T> in
// com_array.h cannot be, and the ways the interpreter makes them: from the
// elements a call hands back, from the elements a WinRT caller passes or
// lends, empty for a call that asks for an array to fill, and for Array(type)
// of a projected type or of a type that a type code alone names, such as
// Int32 or str. array-storage.cpp says more.

#pragma once

#include <Python.h>

#include "wrappers.h"

#include "dispatch.h"
#include "table.h"

#include <cstdint>
#include <memory>

namespace py::interp
{
    struct array_out;

    PyObject* array_take_python(
        projection& owner, arg_desc& element, array_out& received) noexcept;

    PyObject* array_take_python(
        projection& owner, table::type_code code, array_out& received) noexcept;

    PyObject* array_to_python(
        projection& owner,
        arg_desc& element,
        uint32_t count,
        void const* data) noexcept;

    /**
     * The array behind a winrt.system.Array that the interpreter made.
     *
     * Opaque here because only a lent array has to be named again: it points
     * at memory a WinRT caller owns, so it has to be taken back before the
     * call it was lent for returns.
     */
    struct table_array;

    PyObject* array_lend_python(
        projection& owner,
        arg_desc& element,
        uint32_t count,
        void* data,
        table_array*& lent) noexcept;

    void take_back_array(table_array& lent) noexcept;

    PyObject* new_array(projection& owner, arg_desc& element, uint32_t count) noexcept;

    bool make_array_of(PyTypeObject* type, std::unique_ptr<py::Array>& array) noexcept;

    bool make_array_of(
        projection& owner,
        table::type_code code,
        std::unique_ptr<py::Array>& array) noexcept;
} // namespace py::interp
