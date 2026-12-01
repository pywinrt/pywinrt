// Passing, lending and receiving a WinRT array as call arguments, from a type
// code.
//
// The elements a caller passes or lends are never copied: they are borrowed
// from a Python object that exports a buffer whose format and item size match
// the element type exactly. The elements a call hands back are taken over by a
// table_array, in array-storage.cpp, and the ones a Python implementation hands
// back are duplicated into storage the WinRT caller frees.
//
// The allocator is the one winrt::com_array uses, spelled the way C++/WinRT
// spells it, because an array crossing the ABI has to be freed by whichever
// side did not allocate it and CoTaskMemAlloc is what that means.

#include <Python.h>

#include "array-arguments.h"
#include "array-elements.h"
#include "array-storage.h"
#include "array-type.h"
#include "dispatch-convert.h"
#include "dispatch.h"
#include "errors.h"
#include "handles.h"
#include "numerics-buffer.h"
#include "prelude.h"
#include "runtime.h"
#include "table.h"
#include "type-codes.h"
#include "wrappers.h"

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <span>
#include <string>
#include <string_view>

namespace py::interp
{
    namespace
    {
        /**
         * Checks that @p obj is a winrt.system.Array of @p element's type.
         *
         * An element that holds references is a pointer, or a struct with
         * one, and the buffer format says no more than that, so a buffer of
         * such elements is only taken from an array whose element type is
         * the one the parameter is declared with: the pointers in any other
         * buffer could point at anything.
         *
         * @returns @c false with a Python error set.
         */
        bool is_array_of(projection& owner, arg_desc& element, PyObject* obj) noexcept
        {
            std::wstring name;
            if (!element_name(owner, element, name))
            {
                return false;
            }

            auto const array = py::cpp::_winrt::Array_Get(obj);

            if (array && array->WinrtElementTypeName() == name)
            {
                return true;
            }

            pyobj_handle expected{PyUnicode_FromWideChar(
                name.c_str(), static_cast<Py_ssize_t>(name.size()))};
            if (!expected)
            {
                return false;
            }

            if (!array)
            {
                PyErr_Format(
                    PyExc_TypeError,
                    "elements of type %U can only be passed in a "
                    "winrt.system.Array, not in %s",
                    expected.get(),
                    Py_TYPE(obj)->tp_name);
                return false;
            }

            auto const actual_name = array->WinrtElementTypeName();

            pyobj_handle actual{PyUnicode_FromWideChar(
                actual_name.data(), static_cast<Py_ssize_t>(actual_name.size()))};
            if (!actual)
            {
                return false;
            }

            PyErr_Format(
                PyExc_TypeError,
                "requires a winrt.system.Array of %U, not of %U",
                expected.get(),
                actual.get());
            return false;
        }
    } // namespace

    /**
     * Borrows the elements an array argument passes or lends from @p obj.
     *
     * Nothing is copied: the callee reads, and for a lent array writes, the
     * memory the Python object exports, so the buffer has to hold exactly the
     * elements the parameter is declared with and stays borrowed until the
     * call is over. The fill array a Python handler is given refuses the
     * export, so it cannot be passed on to another call.
     *
     * An array of numerics structs is also borrowed from a block of float32
     * values with the element's shape as its trailing dimensions, or flat,
     * which is what a winrt.system.Array of them exports and what a NumPy
     * array of them is.
     *
     * @param writable Whether the callee writes the elements, which is what a
     * lent array - a fill array - is for.
     * @param count Set to how many elements the buffer holds.
     * @returns @c false with a Python error set.
     */
    bool borrow_array(
        projection& owner,
        arg_desc& element,
        PyObject* obj,
        bool writable,
        Py_buffer* view,
        uint32_t& count) noexcept
    {
        uint32_t value_size{};
        if (!element_size(owner, element, value_size))
        {
            return false;
        }

        std::string format;
        if (!append_format(owner, element, format))
        {
            return false;
        }

        auto const holds_references = owns_resources(element.code, element.info);

        if (holds_references)
        {
            if (!is_array_of(owner, element, obj))
            {
                return false;
            }
        }

        // An array of numerics structs is borrowed from the block of floats an
        // Array of them exports, or from plain floats in that shape, but not
        // from a value of the numerics types that means something else.
        auto const shape = element_shape(element);
        std::wstring name;

        if (!shape.empty())
        {
            if (!element_name(owner, element, name))
            {
                return false;
            }

            if (!numerics::check_array_source(name, obj))
            {
                return false;
            }
        }

        // A list of numbers is what a caller most often tries, and all
        // PyObject_GetBuffer() would say about it is that it is not bytes-like.
        if (!PyObject_CheckBuffer(obj))
        {
            std::wstring type;
            if (!element_name(owner, element, type))
            {
                return false;
            }

            pyobj_handle expected{PyUnicode_FromWideChar(
                type.c_str(), static_cast<Py_ssize_t>(type.size()))};
            if (!expected)
            {
                return false;
            }

            PyErr_Format(
                PyExc_TypeError,
                "elements of type %U can only be passed in a winrt.system.Array or "
                "a buffer, not in %s",
                expected.get(),
                Py_TYPE(obj)->tp_name);
            return false;
        }

        // A winrt.system.Array whose elements hold references exports them
        // read-only, so that Python cannot write a pointer into it, but the
        // memory is its own, and a callee fills a lent one all the same.
        auto const flags = PyBUF_C_CONTIGUOUS | PyBUF_FORMAT
                           | (writable && !holds_references ? PyBUF_WRITABLE : 0);

        if (PyObject_GetBuffer(obj, view, flags) < 0)
        {
            return false;
        }

        auto elements = numerics::block_count(*view, shape);

        if (elements < 0)
        {
            // What else it borrows is its named fields, a whole struct per
            // item, so any other buffer is a float block gone wrong.
            if (!shape.empty())
            {
                if (view->itemsize != static_cast<Py_ssize_t>(value_size))
                {
                    numerics::set_block_error(*view, name, shape);
                    PyBuffer_Release(view);
                    return false;
                }

                if (!view->format || format != view->format)
                {
                    numerics::set_block_error(*view, name, shape);
                    PyBuffer_Release(view);
                    return false;
                }
            }

            if (!is_buffer_compatible(*view, value_size, format.c_str()))
            {
                PyBuffer_Release(view);
                return false;
            }

            elements = view->shape[0];
        }

        count = static_cast<uint32_t>(elements);

        if (static_cast<Py_ssize_t>(count) != elements)
        {
            PyBuffer_Release(view);
            PyErr_SetString(PyExc_OverflowError, "count exceeds max size");
            return false;
        }

        return true;
    }

    /**
     * Fills in the two ABI arguments of an array a call passes or lends: the
     * count of elements and the pointer to them.
     *
     * The elements stay borrowed from @p value until the call is over, which
     * is what @p view holds them for.
     *
     * @returns @c false with a Python error set.
     */
    bool borrow_array_argument(
        projection& owner,
        arg_desc& arg,
        PyObject* value,
        Py_buffer* view,
        uint8_t* args) noexcept
    {
        // A failed borrow leaves a view alone, and the call releases every
        // view it handed out, so a zeroed one is what makes the failure a
        // no-op rather than a release of whatever was on the stack.
        std::memset(view, 0, sizeof(Py_buffer));

        auto const writable = arg.category == table::param_category::fill_array;

        uint32_t count{};
        if (!borrow_array(owner, arg, value, writable, view, count))
        {
            return false;
        }

        store_widened(args, arg.offset, static_cast<uintptr_t>(count));
        store_widened(args, arg.data_offset, reinterpret_cast<uintptr_t>(view->buf));

        return true;
    }

    /**
     * Points the two ABI arguments of an array a call receives at the count
     * and the pointer the callee fills in.
     */
    void point_at_array_output(
        arg_desc const& arg, array_out& received, uint8_t* args) noexcept
    {
        store_widened(args, arg.offset, reinterpret_cast<uintptr_t>(&received.count));
        store_widened(
            args, arg.data_offset, reinterpret_cast<uintptr_t>(&received.data));
    }

    /**
     * The Python argument an array a WinRT caller passed or lent becomes.
     *
     * A passed array is read only and nothing says how long the Python object
     * made of it will live, so it gets elements of its own. A lent array is
     * what the caller asked to have written, so it has to be the caller's own
     * elements; @p lent is how the call takes them back when it returns.
     *
     * @returns @c nullptr with a Python error set.
     */
    PyObject* array_argument_to_python(
        projection& owner,
        arg_desc& arg,
        uint8_t const* args,
        table_array*& lent) noexcept
    {
        auto const count = load<uint32_t>(args + arg.offset);
        auto* const data = load<void*>(args + arg.data_offset);

        if (arg.category == table::param_category::pass_array)
        {
            return array_to_python(owner, arg, count, data);
        }

        return array_lend_python(owner, arg, count, data, lent);
    }

    /**
     * Stores the array a Python implementation handed back where the two
     * arguments of a receive array point.
     *
     * @throws python_exception if @p value does not hold the elements the
     * parameter is declared with.
     */
    void array_result_to_abi(
        projection& owner, arg_desc& arg, PyObject* value, uint8_t* args)
    {
        auto* const count = load<uint32_t*>(args + arg.offset);

        if (!count)
        {
            return;
        }

        auto* const data = load<void**>(args + arg.data_offset);

        if (!data)
        {
            return;
        }

        array_out result{};
        array_from_python(owner, arg, value, result);

        *count = result.count;
        *data = result.data;
    }

    /**
     * Allocates the elements a WinRT caller receives and copies @p value into
     * them.
     *
     * This is a receive array answered from Python: the caller gets storage of
     * its own, so the elements are duplicated into memory it will free.
     *
     * @throws python_exception if @p value does not hold the elements the
     * parameter is declared with.
     */
    void array_from_python(
        projection& owner, arg_desc& element, PyObject* value, array_out& out)
    {
        Py_buffer view{};
        uint32_t count{};

        if (!borrow_array(owner, element, value, false, &view, count))
        {
            throw python_exception();
        }

        uint32_t value_size{};
        if (!element_size(owner, element, value_size))
        {
            PyBuffer_Release(&view);
            throw python_exception();
        }

        auto const width = static_cast<size_t>(value_size);

        if (count == 0)
        {
            PyBuffer_Release(&view);
            out = {};
            return;
        }

        if (!cpp::_winrt::Array_CheckSize(count, width))
        {
            PyBuffer_Release(&view);
            throw python_exception();
        }

        array_out result{};
        result.data = ::WINRT_IMPL_CoTaskMemAlloc(count * width);

        if (!result.data)
        {
            PyBuffer_Release(&view);
            PyErr_NoMemory();
            throw python_exception();
        }

        std::memset(result.data, 0, count * width);

        auto* const bytes = static_cast<uint8_t*>(result.data);
        auto const* const source = static_cast<uint8_t const*>(view.buf);

        if (!owns_resources(element.code, element.info))
        {
            std::memcpy(bytes, source, count * width);
            result.count = count;
        }
        else
        {
            // The count grows as each element is duplicated, so that a
            // failure part way through leaves behind an array that owns
            // exactly what it holds.
            try
            {
                auto const held = table::traits_of(element.code).resources;

                for (uint32_t i = 0; i < count; i++)
                {
                    std::memcpy(bytes + i * width, source + i * width, width);
                    copy_value_resources(held, element.info, bytes + i * width);
                    result.count = i + 1;
                }
            }
            catch (...)
            {
                PyBuffer_Release(&view);
                release_array(element, result);
                throw;
            }
        }

        PyBuffer_Release(&view);

        out = result;
    }

    /**
     * Gives back the elements a call allocated but nothing took over.
     *
     * An element whose type could not be resolved cannot be released, because
     * what holds a resource is a property of that type; the only way to get
     * here with one is a failure that already has an exception of its own.
     */
    void release_array(arg_desc const& element, array_out& received) noexcept
    {
        if (!received.data)
        {
            received = {};
            return;
        }

        uint32_t width{};

        if (element.code == table::type_code::struct_)
        {
            width = element.info ? element.info->size : 0;
        }
        else
        {
            try
            {
                width = table::get_value_layout(element.code).size;
            }
            catch (...)
            {
                width = 0;
            }
        }

        if (width != 0)
        {
            auto* const bytes = static_cast<uint8_t*>(received.data);
            auto const held = table::traits_of(element.code).resources;

            for (uint32_t i = 0; i < received.count; i++)
            {
                release_value(held, element.info, bytes + i * width);
            }
        }

        ::WINRT_IMPL_CoTaskMemFree(received.data);

        received = {};
    }
} // namespace py::interp
