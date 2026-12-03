// winrt.system.Array, the Python type of a WinRT array whose elements the
// array owns.

#pragma once

#include <Python.h>

#include "array-storage.h"

#include <cstddef>
#include <cstdint>
#include <memory>

namespace py::cpp::_winrt
{
    extern PyType_Spec Array_type_spec;

    PyObject* Array_New(std::unique_ptr<py::Array> array) noexcept;

    py::Array* Array_Get(PyObject* obj) noexcept;

    bool Array_CheckSize(uint32_t count, size_t width) noexcept;
} // namespace py::cpp::_winrt
