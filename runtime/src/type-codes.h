// What a value of each type code is, apart from how it is converted: its size
// and alignment, the PEP 3118 format of an array of it, the WinRT name of its
// type, and what a copy of it has to duplicate.
//
// A type code that names a type, such as an enum or a class, has no WinRT name
// here, because the type record is what names it. A struct has no layout here,
// because its layout is computed from its fields.

#pragma once

#include "table.h"

#include <cstddef>
#include <cstdint>
#include <iterator>

namespace py::table
{
    /**
     * What a value holds that a copy of it has to duplicate and a release of
     * it has to give back.
     */
    enum class resources : uint8_t
    {
        /// Bytes and nothing else.
        none,
        /// An HSTRING.
        string,
        /// An interface pointer.
        interface_,
        /// A struct, whose type entry says what its fields hold.
        struct_,
    };

    /**
     * What one type code says about a value of it.
     */
    struct code_traits
    {
        /// The size of a value, or 0 when the code has no layout of its own.
        uint32_t size;
        uint32_t align;
        /// The PEP 3118 format of a value, or @c nullptr for none.
        char const* format;
        /// The WinRT name of the value's type, or @c nullptr when a type
        /// record names it.
        wchar_t const* winrt_name;
        table::resources resources;
    };

    /**
     * How wide a pointer is on this architecture.
     */
    inline constexpr uint32_t pointer_size = static_cast<uint32_t>(sizeof(void*));

    /**
     * One row of the table, with the code it is for.
     */
    struct code_row
    {
        type_code code;
        code_traits traits;
    };

    // In the order of the codes, which is checked below, so that a code is
    // its own index.
    inline constexpr code_row code_rows[] = {
        {type_code::void_, {0, 0, nullptr, nullptr, resources::none}},
        {type_code::boolean, {1, 1, "?", L"Boolean", resources::none}},
        {type_code::int8, {1, 1, "b", L"Int8", resources::none}},
        {type_code::uint8, {1, 1, "B", L"UInt8", resources::none}},
        {type_code::int16, {2, 2, "h", L"Int16", resources::none}},
        {type_code::uint16, {2, 2, "H", L"UInt16", resources::none}},
        {type_code::int32, {4, 4, "i", L"Int32", resources::none}},
        {type_code::uint32, {4, 4, "I", L"UInt32", resources::none}},
        {type_code::int64, {8, 8, "q", L"Int64", resources::none}},
        {type_code::uint64, {8, 8, "Q", L"UInt64", resources::none}},
        {type_code::single, {4, 4, "f", L"Single", resources::none}},
        {type_code::double_, {8, 8, "d", L"Double", resources::none}},
        {type_code::char16, {2, 2, "u", L"Char16", resources::none}},
        {type_code::string,
         {pointer_size, pointer_size, "P", L"String", resources::string}},
        // sixteen bytes of four byte fields, so four byte aligned
        {type_code::guid, {16, 4, "T{I2H8B}", L"Guid", resources::none}},
        {type_code::hresult,
         {4, 4, "i", L"Windows.Foundation.HResult", resources::none}},
        {type_code::event_token,
         {8, 8, "q", L"Windows.Foundation.EventRegistrationToken", resources::none}},
        {type_code::object,
         {pointer_size, pointer_size, "P", L"Object", resources::interface_}},
        {type_code::datetime,
         {8, 8, "q", L"Windows.Foundation.DateTime", resources::none}},
        {type_code::timespan,
         {8, 8, "q", L"Windows.Foundation.TimeSpan", resources::none}},
        {type_code::enum32, {4, 4, "i", nullptr, resources::none}},
        {type_code::enum_u32, {4, 4, "I", nullptr, resources::none}},
        {type_code::struct_, {0, 0, nullptr, nullptr, resources::struct_}},
        {type_code::interface_,
         {pointer_size, pointer_size, "P", nullptr, resources::interface_}},
        {type_code::class_,
         {pointer_size, pointer_size, "P", nullptr, resources::interface_}},
        {type_code::delegate,
         {pointer_size, pointer_size, "P", nullptr, resources::interface_}},
        {type_code::generic,
         {pointer_size, pointer_size, "P", nullptr, resources::interface_}},
        {type_code::reference,
         {pointer_size, pointer_size, "P", nullptr, resources::interface_}},
    };

    static_assert(std::size(code_rows) == static_cast<size_t>(type_code::count));

    consteval bool code_rows_in_order() noexcept
    {
        for (size_t i = 0; i < std::size(code_rows); i++)
        {
            if (static_cast<size_t>(code_rows[i].code) != i)
            {
                return false;
            }
        }

        return true;
    }

    static_assert(code_rows_in_order());

    /**
     * What a code this runtime does not know says, which is nothing.
     */
    inline constexpr code_traits unknown_code_traits{
        0, 0, nullptr, nullptr, resources::none};

    /**
     * What @p code says about a value of it, or nothing for a code this
     * runtime does not know.
     */
    constexpr code_traits const& traits_of(type_code code) noexcept
    {
        auto const index = static_cast<size_t>(code);
        if (index >= std::size(code_rows))
        {
            return unknown_code_traits;
        }

        return code_rows[index].traits;
    }

    value_layout get_value_layout(type_code code);
} // namespace py::table
