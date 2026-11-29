// The layout of a value of each type code, for the table reader.

#include "table.h"
#include "type-codes.h"

#include <cstdint>
#include <string>

namespace py::table
{
    /**
     * The size and alignment of a value of @p code, where a pointer is as wide
     * as it is on this architecture.
     *
     * @throws format_error for a code with no layout of its own: a struct,
     * whose layout is computed from its fields, void, or a code this runtime
     * does not know.
     */
    value_layout get_value_layout(type_code code)
    {
        auto const& traits = traits_of(code);
        if (traits.size == 0)
        {
            throw format_error(
                "no layout for type code "
                + std::to_string(static_cast<uint32_t>(code)));
        }

        return {traits.size, traits.align};
    }
} // namespace py::table
