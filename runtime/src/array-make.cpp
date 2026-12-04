// The ways the interpreter makes a winrt.system.Array whose element type is a
// type code. array-make.h lists them.

#include <Python.h>

#include "array-arguments.h"
#include "array-elements.h"
#include "array-make.h"
#include "array-storage.h"
#include "array-type.h"
#include "dispatch.h"
#include "errors.h"
#include "table.h"
#include "type-codes.h"
#include "types.h"

#include <cstdint>
#include <memory>
#include <utility>

namespace py::interp
{
    namespace
    {
        /**
         * Whether a type code's traits are all an array of its values needs:
         * the size, the format and the name of a value.
         */
        constexpr bool says_everything(table::code_traits const& traits) noexcept
        {
            return traits.size != 0 && traits.format && traits.winrt_name;
        }

        /**
         * What @p element's type code does not say about it, for a code that
         * does not say everything. What it does say is not copied: the array
         * reads it from the code's traits.
         *
         * @returns @c false with a Python error set.
         */
        bool describe(
            projection& owner,
            arg_desc& element,
            std::shared_ptr<element_text const>& text) noexcept
        {
            auto const& traits = table::traits_of(element.code);

            try
            {
                auto described = std::make_shared<element_text>();

                if (!traits.format)
                {
                    if (!append_format(owner, element, described->format))
                    {
                        return false;
                    }
                }

                if (!traits.winrt_name)
                {
                    if (!element_name(owner, element, described->name))
                    {
                        return false;
                    }
                }

                text = std::move(described);
                return true;
            }
            catch (...)
            {
                to_PyErr();
                return false;
            }
        }

        /**
         * An empty array of @p element's type, with everything the buffer
         * protocol and the element conversions need worked out.
         *
         * @returns @c nullptr with a Python error set.
         */
        std::unique_ptr<py::Array> make_table_array(
            projection& owner, arg_desc& element) noexcept
        {
            // A code whose traits say everything, such as int32 or guid, has
            // nothing to work out.
            auto const& traits = table::traits_of(element.code);
            auto value_size = traits.size;
            std::shared_ptr<element_text const> text;

            if (!says_everything(traits))
            {
                if (!element_size(owner, element, value_size))
                {
                    return nullptr;
                }

                if (!describe(owner, element, text))
                {
                    return nullptr;
                }
            }

            try
            {
                return std::make_unique<py::Array>(
                    owner, element, value_size, std::move(text));
            }
            catch (...)
            {
                to_PyErr();
                return nullptr;
            }
        }

        /**
         * The element of an array of values of @p info's type, which is what a
         * winrt.system.Array named after a projected type holds.
         *
         * @returns @c false with a Python error set.
         */
        bool element_of(type_entry& info, arg_desc& element) noexcept
        {
            switch (info.category)
            {
            case table::category::enum_:
            {
                // A flags enum is read unsigned and every other one signed,
                // which is the same split that makes one class enum.IntFlag
                // and the other enum.IntEnum.
                auto const record = info.owner->table->type(info.index);
                auto const is_flags
                    = (record.flags() & table::type_flags::flags_enum) != 0;

                element.code
                    = is_flags ? table::type_code::enum_u32 : table::type_code::enum32;
                break;
            }
            case table::category::struct_:
                element.code = table::type_code::struct_;
                break;
            case table::category::class_:
                element.code = table::type_code::class_;
                break;
            case table::category::interface_:
                element.code = table::type_code::interface_;
                break;
            case table::category::delegate:
                element.code = table::type_code::delegate;
                break;
            default:
                PyErr_Format(
                    PyExc_TypeError,
                    "'%s' is not an element type a WinRT array can hold",
                    info.winrt_name);
                return false;
            }

            element.type = info.index;
            element.info = &info;

            return true;
        }

        /**
         * The element of an array of values of @p code, which is the type code
         * of a type no table names, so that the element has no type reference.
         */
        arg_desc bare_element(table::type_code code) noexcept
        {
            arg_desc element{};
            element.code = code;
            element.type = table::no_ref;

            return element;
        }
    } // namespace

    /**
     * Takes over the elements a call allocated and hands them to Python as a
     * winrt.system.Array.
     *
     * @p received is emptied whether or not this succeeds: what it named is
     * either owned by the array or given back here.
     *
     * @returns @c nullptr with a Python error set.
     */
    PyObject* array_take_python(
        projection& owner, arg_desc& element, array_out& received) noexcept
    {
        auto array = make_table_array(owner, element);
        if (!array)
        {
            release_array(element, received);
            return nullptr;
        }

        array->attach(received.count, received.data);
        received = {};

        return cpp::_winrt::Array_New(std::move(array));
    }

    /**
     * Takes over elements of @p code, which is the type code of a type no
     * table names, such as guid, and hands them to Python as a
     * winrt.system.Array.
     *
     * @p owner is the module state's projection that has no table, as for
     * make_array_of(). @p received is emptied whether or not this succeeds.
     *
     * @returns @c nullptr with a Python error set.
     */
    PyObject* array_take_python(
        projection& owner, table::type_code code, array_out& received) noexcept
    {
        auto element = bare_element(code);

        return array_take_python(owner, element, received);
    }

    /**
     * Copies @p count elements that belong to a WinRT caller into a
     * winrt.system.Array of its own.
     *
     * A call that arrives from WinRT lends its arrays for the length of the
     * call only, and nothing says how long the Python object made of one will
     * live, so this is the one place an array is copied.
     *
     * @returns @c nullptr with a Python error set.
     */
    PyObject* array_to_python(
        projection& owner, arg_desc& element, uint32_t count, void const* data) noexcept
    {
        auto array = make_table_array(owner, element);
        if (!array)
        {
            return nullptr;
        }

        if (!array->Alloc(count))
        {
            return nullptr;
        }

        if (count == 0)
        {
            return cpp::_winrt::Array_New(std::move(array));
        }

        try
        {
            copy_values(
                element,
                static_cast<uint8_t*>(array->Data()),
                static_cast<uint8_t const*>(data),
                count,
                array->ValueSize());
        }
        catch (...)
        {
            to_PyErr();
            return nullptr;
        }

        return cpp::_winrt::Array_New(std::move(array));
    }

    /**
     * Lends @p count elements that a WinRT caller owns to Python for the
     * length of one call.
     *
     * A lent array - a fill array - is the one the callee writes, so it has to
     * be the caller's own memory and not a copy of it. What that costs is that
     * the array has to be handed back the moment the call is over, which is
     * what @p lent is for: the object is an ordinary winrt.system.Array and
     * nothing stops a callback from keeping it.
     *
     * @returns @c nullptr with a Python error set.
     */
    PyObject* array_lend_python(
        projection& owner,
        arg_desc& element,
        uint32_t count,
        void* data,
        py::Array*& lent) noexcept
    {
        auto array = make_table_array(owner, element);
        if (!array)
        {
            return nullptr;
        }

        array->lend(count, data);
        lent = array.get();

        auto const object = cpp::_winrt::Array_New(std::move(array));
        if (!object)
        {
            lent = nullptr;
        }

        return object;
    }

    /**
     * Takes back what array_lend_python() lent, leaving the Python object it
     * was lent through empty.
     */
    void take_back_array(py::Array& lent) noexcept
    {
        lent.take_back();
    }

    /**
     * A new winrt.system.Array of @p count default elements, which is what a
     * caller lends to a member that fills one.
     *
     * @returns @c nullptr with a Python error set.
     */
    PyObject* new_array(projection& owner, arg_desc& element, uint32_t count) noexcept
    {
        auto array = make_table_array(owner, element);
        if (!array)
        {
            return nullptr;
        }

        if (!array->Alloc(count))
        {
            return nullptr;
        }

        return cpp::_winrt::Array_New(std::move(array));
    }

    /**
     * The storage of a winrt.system.Array named after @p type, which is a
     * class that has instances, the public type of an interface, a struct or
     * an enum. Any other type, such as a static class or the wrapper an
     * interface's instances are returned as, leaves @p array empty.
     *
     * @returns @c false with a Python error set.
     */
    bool make_array_of(PyTypeObject* type, std::unique_ptr<py::Array>& array) noexcept
    {
        auto const info = find_type_entry(type);
        if (!info)
        {
            return true;
        }

        switch (info->category)
        {
        case table::category::class_:
            if (type != info->py_type.get())
            {
                return true;
            }

            if (!info->guid)
            {
                return true;
            }

            break;
        case table::category::interface_:
            if (type != info->implements.get())
            {
                return true;
            }

            break;
        case table::category::struct_:
        case table::category::enum_:
            if (type != info->py_type.get())
            {
                return true;
            }

            break;
        default:
            return true;
        }

        arg_desc element{};
        if (!element_of(*info, element))
        {
            return false;
        }

        array = make_table_array(*info->owner, element);

        return array != nullptr;
    }

    /**
     * The storage of a winrt.system.Array of @p code, which is the type code
     * of a type no table names, such as int32 or string.
     *
     * @p owner is the module state's projection that has no table, so a code
     * that does name a type, which only a table could say more about, raises
     * rather than reading one.
     *
     * @returns @c false with a Python error set.
     */
    bool make_array_of(
        projection& owner,
        table::type_code code,
        std::unique_ptr<py::Array>& array) noexcept
    {
        auto element = bare_element(code);

        array = make_table_array(owner, element);

        return array != nullptr;
    }
} // namespace py::interp
