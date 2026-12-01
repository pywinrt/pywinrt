// What one element of a WinRT array is in the buffer that holds it, when its
// type is a type code: the buffer format, the WinRT name, the width and, for a
// numerics struct, the shape as a block of floats, and the copying of a run of
// elements. array-elements.cpp says more.

#pragma once

#include <Python.h>

#include "dispatch.h"

#include <cstddef>
#include <cstdint>
#include <span>
#include <string>

namespace py::interp
{
    bool append_format(projection& owner, arg_desc& value, std::string& out) noexcept;

    bool element_name(projection& owner, arg_desc& value, std::wstring& out) noexcept;

    bool element_size(projection& owner, arg_desc& value, uint32_t& out) noexcept;

    std::span<Py_ssize_t const> element_shape(arg_desc const& value) noexcept;

    void copy_values(
        arg_desc const& value,
        uint8_t* destination,
        uint8_t const* source,
        uint32_t count,
        size_t width);
} // namespace py::interp
