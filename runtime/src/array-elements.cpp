// What one element of a WinRT array is in the buffer that holds it, from its
// type code.
//
// The buffer format and the element width are what the table only says
// implicitly. A struct's are worked out from its fields, each of which is
// resolved the way every other type reference is.

#include <Python.h>

#include "array-elements.h"
#include "dispatch-convert.h"
#include "dispatch.h"
#include "errors.h"
#include "numerics-buffer.h"
#include "resolve.h"
#include "table.h"
#include "type-codes.h"

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <span>
#include <string>

namespace py::interp
{
    /**
     * Appends the PEP 3118 format of one value to @p out.
     *
     * A struct is spelled out field by field, each one named, which is
     * what memoryview shows.
     *
     * @returns @c false with a Python error set.
     */
    bool append_format(projection& owner, arg_desc& value, std::string& out) noexcept
    {
        if (auto const scalar = table::traits_of(value.code).format)
        {
            out += scalar;
            return true;
        }

        if (value.code != table::type_code::struct_)
        {
            PyErr_Format(
                PyExc_NotImplementedError,
                "no array element format for type code %d",
                static_cast<int>(value.code));
            return false;
        }

        auto const info = resolve(owner, value.type, value.info);
        if (!info)
        {
            return false;
        }

        out += "T{";

        for (auto& field : info->fields)
        {
            arg_desc member{};
            member.code = field.code;
            member.type = field.type;
            member.info = load_published(field.info);

            auto const cached = member.info;
            if (!append_format(owner, member, out))
            {
                return false;
            }

            if (member.info != cached)
            {
                publish(field.info, member.info);
            }

            auto const name = PyUnicode_AsUTF8(field.name);
            if (!name)
            {
                return false;
            }

            out += ':';
            out += name;
            out += ':';
        }

        out += '}';

        return true;
    }

    /**
     * The WinRT name of @p value's type.
     *
     * @returns @c false with a Python error set.
     */
    bool element_name(projection& owner, arg_desc& value, std::wstring& out) noexcept
    {
        if (auto const fundamental = table::traits_of(value.code).winrt_name)
        {
            out = fundamental;
            return true;
        }

        auto const info = resolve(owner, value.type, value.info);
        if (!info)
        {
            return false;
        }

        auto const name = info->winrt_name;
        out.assign(name, name + std::strlen(name));

        return true;
    }

    /**
     * How wide one element is in the buffer that holds it.
     *
     * @returns @c false with a Python error set.
     */
    bool element_size(projection& owner, arg_desc& value, uint32_t& out) noexcept
    {
        if (value.code == table::type_code::struct_)
        {
            auto const info = resolve(owner, value.type, value.info);
            if (!info)
            {
                return false;
            }

            out = info->size;

            return true;
        }

        try
        {
            out = table::get_value_layout(value.code).size;
            return true;
        }
        catch (...)
        {
            to_PyErr();
            return false;
        }
    }

    /**
     * The shape of one value of @p value's type as a block of floats, which
     * only a numerics struct has, once append_format() has resolved the
     * type.
     */
    std::span<Py_ssize_t const> element_shape(arg_desc const& value) noexcept
    {
        if (value.code != table::type_code::struct_)
        {
            return {};
        }

        auto const info = load_published(value.info);
        if (!info)
        {
            return {};
        }

        return numerics::element_shape(info->numerics_kind);
    }

    /**
     * Copies @p count values of @p value's type, each @p width bytes, from
     * @p source into @p destination, which is zeroed storage the caller
     * owns.
     *
     * A failure part way through leaves the value it failed on and the rest
     * of @p destination zeroed, so that it holds exactly what has been
     * duplicated. It sets no Python error, so that an array can copy under
     * its lock.
     *
     * @throws what duplicating a string throws.
     */
    void copy_values(
        arg_desc const& value,
        uint8_t* destination,
        uint8_t const* source,
        uint32_t count,
        size_t width)
    {
        if (!owns_resources(value.code, value.info))
        {
            std::memcpy(destination, source, count * width);
            return;
        }

        auto const held = table::traits_of(value.code).resources;

        for (uint32_t i = 0; i < count; i++)
        {
            std::memcpy(destination + i * width, source + i * width, width);
            copy_value_resources(held, value.info, destination + i * width);
        }
    }
} // namespace py::interp
