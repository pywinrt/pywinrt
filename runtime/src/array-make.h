// The ways the interpreter makes a winrt.system.Array whose element type is a
// type code: from the elements a call hands back, from the elements a WinRT
// caller passes or lends, empty for a call that asks for an array to fill, for
// Array(type) of a projected type or of a type that a type code alone names,
// such as Int32 or str, and for the GUIDs _iids_ returns.

#pragma once

#include <Python.h>

#include "array-storage.h"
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

    PyObject* array_lend_python(
        projection& owner,
        arg_desc& element,
        uint32_t count,
        void* data,
        py::Array*& lent) noexcept;

    void take_back_array(py::Array& lent) noexcept;

    PyObject* new_array(projection& owner, arg_desc& element, uint32_t count) noexcept;

    bool make_array_of(PyTypeObject* type, std::unique_ptr<py::Array>& array) noexcept;

    bool make_array_of(
        projection& owner,
        table::type_code code,
        std::unique_ptr<py::Array>& array) noexcept;
} // namespace py::interp
