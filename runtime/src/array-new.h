// What winrt.system.Array(spelling, initializer) makes. array-new.cpp says
// more.

#pragma once

#include <Python.h>

#include "array-storage.h"

#include <memory>

namespace py::cpp::_winrt
{
    bool make_array(
        PyObject* spelling,
        PyObject* initializer,
        std::unique_ptr<py::Array>& array) noexcept;
} // namespace py::cpp::_winrt
