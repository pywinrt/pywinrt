// Resolving a type reference in a projection table to the type entry that
// describes it. resolve.cpp says more.

#pragma once

#include "dispatch.h"

#include <cstdint>

namespace py::interp
{
    type_entry* resolve(projection& owner, uint32_t type, type_entry*& cache) noexcept;
} // namespace py::interp
