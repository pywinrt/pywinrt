// What winrt.system.Array(spelling, initializer) makes: an empty array of the
// elements the spelling names, a winrt.system scalar alias, a format string or
// a type, and then the elements the initializer gives, a count of default
// elements, a buffer whose elements are copied or an iterable of elements.
//
// PyDateTimeAPI is a static of each file that includes datetime.h, so it is
// imported in this file, which is the one that reads it to tell datetime and
// timedelta from the other types an Array can be of.

#include <Python.h>

#include "_winrt.h"
#include "array-make.h"
#include "array-new.h"
#include "array-storage.h"
#include "handles.h"
#include "numerics-buffer.h"
#include "prelude.h"
#include "table.h"
#include "type-codes.h"

#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>

namespace py::cpp::_winrt
{
    /**
     * The PEP 3118 buffer format among @p annotations, which are the
     * __metadata__ of an Annotated alias, or a null handle when there is none.
     *
     * Each annotation of a winrt.system scalar says which kind of format it is
     * in _annotation_kind_, and reading that rather than taking the first
     * string is what tells the buffer format from the struct format: Char16 is
     * "u" as one and "H" as the other, and both are formats of their own that
     * name different types.
     *
     * @returns @c false with a Python error set.
     */
    static bool find_buffer_format(PyObject* annotations, pyobj_handle& format) noexcept
    {
        if (!PyTuple_Check(annotations))
        {
            return true;
        }

        for (Py_ssize_t i = 0; i < PyTuple_GET_SIZE(annotations); i++)
        {
            auto const annotation = PyTuple_GET_ITEM(annotations, i);

            pyobj_handle kind;

            if (PyObject_GetOptionalAttrString(
                    annotation, "_annotation_kind_", kind.put())
                < 0)
            {
                return false;
            }

            if (!kind)
            {
                continue;
            }

            if (!PyUnicode_Check(kind.get()))
            {
                continue;
            }

            if (PyUnicode_CompareWithASCIIString(kind.get(), "buffer_format") != 0)
            {
                continue;
            }

            if (!PyUnicode_Check(annotation))
            {
                continue;
            }

            format = pyobj_handle{Py_NewRef(annotation)};

            return true;
        }

        return true;
    }

    /**
     * The format strings Array() takes, each the buffer format of the type code
     * it names, which is what traits_of() says. Listed rather than found by
     * searching every code's format, because a format can be the format of
     * more than one code: "i" is also an HRESULT's and an enum's.
     */
    static constexpr py::table::type_code format_codes[] = {
        py::table::type_code::boolean,
        py::table::type_code::int8,
        py::table::type_code::uint8,
        py::table::type_code::int16,
        py::table::type_code::uint16,
        py::table::type_code::int32,
        py::table::type_code::uint32,
        py::table::type_code::int64,
        py::table::type_code::uint64,
        py::table::type_code::single,
        py::table::type_code::double_,
        py::table::type_code::char16,
    };

    /**
     * The type code of the elements @p spelling names, when it is one of the
     * format strings, one of the builtin types or winrt.system.Object, which
     * Array() takes for a type no table names, or nothing when it is none of
     * them.
     *
     * The datetime C API has to have been imported when @p spelling is a type.
     */
    static std::optional<py::table::type_code> element_code(
        module_state const& state, PyObject* spelling) noexcept
    {
        if (PyUnicode_Check(spelling))
        {
            for (auto const code : format_codes)
            {
                if (PyUnicode_CompareWithASCIIString(
                        spelling, py::table::traits_of(code).format)
                    == 0)
                {
                    return code;
                }
            }

            return std::nullopt;
        }

        if (!PyType_Check(spelling))
        {
            return std::nullopt;
        }

        auto const type = reinterpret_cast<PyTypeObject*>(spelling);

        if (type == &PyBool_Type)
        {
            return py::table::type_code::boolean;
        }

        if (type == &PyUnicode_Type)
        {
            return py::table::type_code::string;
        }

        if (type == state.uuid_type.get())
        {
            return py::table::type_code::guid;
        }

        if (type == PyDateTimeAPI->DateTimeType)
        {
            return py::table::type_code::datetime;
        }

        if (type == PyDateTimeAPI->DeltaType)
        {
            return py::table::type_code::timespan;
        }

        if (type == state.object_type.get())
        {
            return py::table::type_code::object;
        }

        return std::nullopt;
    }

    /**
     * Makes @p array an empty array of @p type, a type element_code() does not
     * take. A type that a table names, such as a projected class, interface,
     * struct or enum, makes one. int and float, which do not say which WinRT
     * type they are, and a type that no table names are refused.
     *
     * @returns @c false with a Python error set.
     */
    static bool make_array_of_type(
        PyTypeObject* type, std::unique_ptr<py::Array>& array) noexcept
    {
        if (type == &PyLong_Type)
        {
            PyErr_SetString(
                PyExc_TypeError,
                "int does not say which WinRT integer type: name one with a "
                "winrt.system alias such as winrt.system.Int32");
            return false;
        }

        if (type == &PyFloat_Type)
        {
            PyErr_SetString(
                PyExc_TypeError,
                "float does not say which WinRT floating point type: name one "
                "with winrt.system.Single or winrt.system.Double");
            return false;
        }

        if (!py::interp::make_array_of(type, array))
        {
            return false;
        }

        if (!array)
        {
            PyErr_Format(
                PyExc_TypeError,
                "cannot use %.100s as type for WinRT array",
                type->tp_name);
            return false;
        }

        return true;
    }

    /**
     * The buffer format of @p spelling when it is a winrt.system scalar alias,
     * such as Annotated[int, BufferFormat("i"), ...], which names the same
     * element type as that format, or a null handle when it is not one.
     *
     * @returns @c false with a Python error set.
     */
    static bool find_alias_format(PyObject* spelling, pyobj_handle& format) noexcept
    {
        pyobj_handle annotations;

        if (PyObject_GetOptionalAttrString(spelling, "__metadata__", annotations.put())
            < 0)
        {
            return false;
        }

        if (!annotations)
        {
            return true;
        }

        return find_buffer_format(annotations.get(), format);
    }

    /**
     * Warns that passing a format string to Array() is deprecated.
     *
     * Every format string has a type that names the same thing, and two
     * spellings of one thing is where a format being a buffer format and a
     * struct format at once came from.
     *
     * @returns @c false with a Python error set, as when warnings are errors.
     */
    static bool warn_format_string() noexcept
    {
        if (PyErr_WarnEx(
                PyExc_DeprecationWarning,
                "passing a format string to Array is deprecated: pass the type "
                "instead, such as winrt.system.Int32, bool, str or a projected "
                "enum",
                1)
            < 0)
        {
            return false;
        }

        return true;
    }

    /**
     * Imports the datetime C API, which element_code() reads when the
     * spelling is a type, unless it has been imported already.
     *
     * @returns @c false with a Python error set.
     */
    static bool import_datetime() noexcept
    {
        if (PyDateTimeAPI)
        {
            return true;
        }

        PyDateTime_IMPORT;

        if (!PyDateTimeAPI)
        {
            return false;
        }

        return true;
    }

    /**
     * Makes @p array an empty array of the elements @p spelling names, once
     * an alias is unwrapped: a format string or a type.
     *
     * @returns @c false with a Python error set.
     */
    static bool make_array_of_format_or_type(
        PyObject* spelling, std::unique_ptr<py::Array>& array) noexcept
    {
        if (PyType_Check(spelling))
        {
            if (!import_datetime())
            {
                return false;
            }
        }

        auto const state = get_module_state();
        if (!state)
        {
            return false;
        }

        if (auto const code = element_code(*state, spelling))
        {
            return py::interp::make_array_of(*state->fundamentals, *code, array);
        }

        if (PyUnicode_Check(spelling))
        {
            PyErr_SetString(PyExc_ValueError, "unsupported format string");
            return false;
        }

        if (PyType_Check(spelling))
        {
            return make_array_of_type(reinterpret_cast<PyTypeObject*>(spelling), array);
        }

        PyErr_SetString(PyExc_TypeError, "first argument must be str or type");
        return false;
    }

    /**
     * Makes @p array an empty array of the elements @p spelling, the first
     * argument of Array(), names: the buffer format of a winrt.system scalar
     * alias, a format string, which is deprecated, or a type.
     *
     * @returns @c false with a Python error set.
     */
    static bool make_array_of_spelling(
        PyObject* spelling, std::unique_ptr<py::Array>& array) noexcept
    {
        pyobj_handle buffer_format;

        if (!find_alias_format(spelling, buffer_format))
        {
            return false;
        }

        // A format unwrapped from an alias is not the spelling being
        // deprecated.
        if (buffer_format)
        {
            return make_array_of_format_or_type(buffer_format.get(), array);
        }

        if (PyUnicode_Check(spelling))
        {
            if (!warn_format_string())
            {
                return false;
            }
        }

        return make_array_of_format_or_type(spelling, array);
    }

    /**
     * @p count as the size of an array, which is a UInt32, or nothing, with
     * OverflowError set, when it does not fit.
     */
    static std::optional<uint32_t> to_array_size(Py_ssize_t count) noexcept
    {
        auto const size = static_cast<uint32_t>(count);

        if (static_cast<Py_ssize_t>(size) != count)
        {
            PyErr_SetString(PyExc_OverflowError, "count exceeds max size");
            return std::nullopt;
        }

        return size;
    }

    /**
     * The number of elements @p initializer asks for when it is an integer.
     * @p count stays empty when it is not one, which includes an object whose
     * __index__ raises TypeError.
     *
     * @returns @c false with a Python error set.
     */
    static bool read_count(
        PyObject* initializer, std::optional<uint32_t>& count) noexcept
    {
        if (!PyIndex_Check(initializer))
        {
            return true;
        }

        auto const value = PyNumber_AsSsize_t(initializer, PyExc_OverflowError);
        if (value == -1 && PyErr_Occurred())
        {
            if (!PyErr_ExceptionMatches(PyExc_TypeError))
            {
                return false;
            }

            PyErr_Clear();
            return true;
        }

        if (value < 0)
        {
            PyErr_SetString(PyExc_ValueError, "negative count");
            return false;
        }

        auto const size = to_array_size(value);
        if (!size)
        {
            return false;
        }

        count = *size;
        return true;
    }

    /**
     * Whether the items of the buffer @p view are elements of @p array, a
     * whole element per item, in one dimension and with the array's format.
     * @p element_shape is the array's ElementShape().
     *
     * @returns @c false with a Python error set when they are not.
     */
    static bool check_buffer_items(
        py::Array& array,
        Py_buffer const& view,
        std::span<Py_ssize_t const> element_shape) noexcept
    {
        auto format = view.format ? std::basic_string_view(view.format)
                                  : std::basic_string_view("B");

        // What an array of numerics structs is made from, besides the block of
        // floats it exports, is its named fields, a whole struct per item, so
        // any other buffer is a float block gone wrong, such as one of doubles
        // or a flat one.
        if (!element_shape.empty())
        {
            if (view.itemsize != static_cast<Py_ssize_t>(array.ValueSize()))
            {
                py::interp::numerics::set_block_error(
                    view, array.WinrtElementTypeName(), element_shape);
                return false;
            }

            if (format != array.Format())
            {
                py::interp::numerics::set_block_error(
                    view, array.WinrtElementTypeName(), element_shape);
                return false;
            }
        }

        // raised as py::is_buffer_compatible() raises them for an array a
        // call borrows
        if (view.ndim != 1)
        {
            PyErr_Format(
                PyExc_BufferError,
                "requires buffer with ndim == 1, have %d",
                view.ndim);
            return false;
        }

        auto const itemsize = static_cast<Py_ssize_t>(array.ValueSize());

        if (view.itemsize != itemsize)
        {
            PyErr_Format(
                PyExc_BufferError,
                "requires buffer with itemsize == %zd, have %zd",
                itemsize,
                view.itemsize);
            return false;
        }

        if (format != array.Format())
        {
            std::string const expected{array.Format()};
            std::string const actual{format};

            PyErr_Format(
                PyExc_BufferError,
                "requires buffer with format == \"%s\", have \"%s\"",
                expected.c_str(),
                actual.c_str());
            return false;
        }

        return true;
    }

    /**
     * Allocates @p array to the number of elements in the buffer @p source
     * exports and copies them in.
     *
     * @returns @c false with a Python error set.
     */
    static bool copy_from_buffer(py::Array& array, PyObject* source) noexcept
    {
        auto const element_shape = array.ElementShape();

        if (!element_shape.empty())
        {
            if (!py::interp::numerics::check_array_source(
                    array.WinrtElementTypeName(), source))
            {
                return false;
            }
        }

        py::buffer_view buffer{source, PyBUF_FULL_RO};
        if (!buffer)
        {
            return false;
        }

        auto const& view = buffer.view();

        // An array of numerics structs is also made from the block of floats
        // it exports.
        auto elements = py::interp::numerics::block_count(view, element_shape);
        if (elements < 0)
        {
            if (!check_buffer_items(array, view, element_shape))
            {
                return false;
            }

            elements = view.len / view.itemsize;
        }

        auto const size = to_array_size(elements);
        if (!size)
        {
            return false;
        }

        // Copying the bytes of an element that holds references would give
        // this array references it does not own, and nothing can tell whether
        // the pointers in someone else's buffer point at objects of the
        // element type at all.
        if (array.HoldsReferences())
        {
            PyErr_SetString(
                PyExc_TypeError,
                "cannot copy elements that hold references from a buffer: "
                "pass a list or a tuple of them instead");
            return false;
        }

        if (!array.Alloc(*size))
        {
            return false;
        }

        if (PyBuffer_ToContiguous(
                array.Data(), &view, array.Size() * array.ValueSize(), 'C')
            < 0)
        {
            return false;
        }

        return true;
    }

    /**
     * Allocates @p array to the length of the iterable @p source and sets its
     * elements to the items, in order.
     *
     * @returns @c false with a Python error set.
     */
    static bool set_from_iterable(py::Array& array, PyObject* source) noexcept
    {
        // Any iterable, as list() takes: a list or a tuple as it is, and
        // anything else made into a list first, which is also what says how
        // many elements there are.
        pyobj_handle items{
            PyList_CheckExact(source) || PyTuple_CheckExact(source)
                ? Py_NewRef(source)
                : PySequence_List(source)};
        if (!items)
        {
            return false;
        }

        auto const size = to_array_size(PySequence_Fast_GET_SIZE(items.get()));
        if (!size)
        {
            return false;
        }

        if (!array.Alloc(*size))
        {
            return false;
        }

        // Converting an element can run Python code that changes the list,
        // so each item is taken as it is reached rather than borrowed from
        // the list's storage. As array.array does, the length is the one the
        // list had to begin with, and a list that shrank raises IndexError.
        for (uint32_t i = 0; i < array.Size(); i++)
        {
            pyobj_handle item{PySequence_GetItem(items.get(), i)};
            if (!item)
            {
                return false;
            }

            if (!array.Set(i, item.get()))
            {
                return false;
            }
        }

        return true;
    }

    /**
     * Allocates the empty array @p array for @p initializer, the second
     * argument of Array(): a count of default elements, a buffer whose
     * elements are copied, or an iterable of elements.
     *
     * @returns @c false with a Python error set.
     */
    static bool set_initial_elements(py::Array& array, PyObject* initializer) noexcept
    {
        std::optional<uint32_t> count;

        if (!read_count(initializer, count))
        {
            return false;
        }

        if (count)
        {
            return array.Alloc(*count);
        }

        if (PyObject_CheckBuffer(initializer))
        {
            return copy_from_buffer(array, initializer);
        }

        return set_from_iterable(array, initializer);
    }

    /**
     * Makes @p array what Array(spelling, initializer) makes: an empty array
     * of the elements @p spelling names, and then, unless @p initializer is
     * null, the elements it gives.
     *
     * @returns @c false with a Python error set.
     */
    bool make_array(
        PyObject* spelling,
        PyObject* initializer,
        std::unique_ptr<py::Array>& array) noexcept
    {
        if (!make_array_of_spelling(spelling, array))
        {
            return false;
        }

        // no initializer means an empty array
        if (!initializer)
        {
            return true;
        }

        return set_initial_elements(*array, initializer);
    }
} // namespace py::cpp::_winrt
