#include "_winrt.h"
#include "array-storage.h"
#include "array-type.h"
#include "handles.h"
#include "numerics-buffer.h"
#include "prelude.h"
#include "table.h"
#include "type-codes.h"
#include "wrappers.h"

#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>

namespace py::cpp::_winrt
{
    /**
     * Python wrapper around System.Array type.
     */
    struct Array
    {
        PyObject_HEAD
        std::unique_ptr<py::Array> array;
    };

    PyDoc_STRVAR(Array_doc, "A WinRT array: a fixed number of elements of one type.");

    /**
     * Allocates memory for a new System.Array object.
     * @param [in]  subtype The type to use for allocation.
     */
    static Array* Array_Alloc(PyTypeObject* subtype)
    {
        auto self = reinterpret_cast<Array*>(subtype->tp_alloc(subtype, 0));

        if (!self)
        {
            return nullptr;
        }

        // call C++ constructors on memory allocated from CPython heap
        std::construct_at(&self->array);

        return self;
    }

    /**
     * Creates a new System.Array object from @p array.
     * @param [in]  array   The elements the object holds.
     * @returns The new Python wrapper object or @c nullptr on error.
     */
    PyObject* Array_New(std::unique_ptr<py::Array> array) noexcept
    {
        auto const state = get_module_state();
        if (!state)
        {
            return nullptr;
        }

        auto self = Array_Alloc(state->array_type.get());

        if (!self)
        {
            return nullptr;
        }

        self->array = std::move(array);

        return reinterpret_cast<PyObject*>(self);
    }

    /**
     * Whether @p count elements of @p width bytes each are few enough for an
     * array to hold: their bytes have to be countable in a Py_ssize_t, which
     * is what the length of the buffer an array exports is. On a 32-bit build
     * a large enough count does not fit.
     *
     * @returns @c false with MemoryError set.
     */
    bool Array_CheckSize(uint32_t count, size_t width) noexcept
    {
        if (width == 0)
        {
            return true;
        }

        if (count > static_cast<size_t>(PY_SSIZE_T_MAX) / width)
        {
            PyErr_NoMemory();
            return false;
        }

        return true;
    }

    /**
     * The array behind @p obj, or @c nullptr, with no error set, when @p obj
     * is not a winrt.system.Array.
     */
    py::Array* Array_Get(PyObject* obj) noexcept
    {
        auto const state = try_get_module_state();
        if (!state)
        {
            return nullptr;
        }

        if (!Py_IS_TYPE(obj, state->array_type.get()))
        {
            return nullptr;
        }

        return reinterpret_cast<Array*>(obj)->array.get();
    }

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
    static bool make_array(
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

    static PyObject* Array_tp_new(
        PyTypeObject* subtype, PyObject* args, PyObject* kwds) noexcept
    {
        if (kwds)
        {
            PyErr_SetString(PyExc_TypeError, "keyword arguments are not supported");
            return nullptr;
        }

        auto self = Array_Alloc(subtype);
        if (!self)
        {
            return nullptr;
        }

        pyobj_handle self_handle{reinterpret_cast<PyObject*>(self)};

        PyObject* spelling;
        PyObject* initializer = nullptr;

        if (!PyArg_UnpackTuple(args, "Array", 1, 2, &spelling, &initializer))
        {
            return nullptr;
        }

        if (!make_array(spelling, initializer, self->array))
        {
            return nullptr;
        }

        return self_handle.detach();
    }

    static void Array_tp_dealloc(Array* self) noexcept
    {
        PyTypeObject* tp = Py_TYPE(self);

        std::destroy_at(&self->array);
        tp->tp_free(self);
        Py_DECREF(tp);
    }

    static PyObject* Array_get_winrt_element_type_name(
        Array* self, void* /*unused*/) noexcept
    {
        auto type = self->array->WinrtElementTypeName();
        return PyUnicode_FromWideChar(type.data(), type.size());
    }

    static PyGetSetDef Array_tp_getset[]
        = {{"_winrt_element_type_name_",
            reinterpret_cast<getter>(Array_get_winrt_element_type_name),
            nullptr,
            PyDoc_STR("Gets the WinRT name of the element type of this array."),
            nullptr},
           {}};

    static PyMethodDef Array_tp_methods[]
        = {{"__class_getitem__",
            Py_GenericAlias,
            METH_O | METH_CLASS,
            PyDoc_STR("See PEP 585")},
           {}};

    static Py_ssize_t Array_sq_length(Array* self) noexcept
    {
        return self->array->Size();
    }

    /**
     * Whether @p index names an element of @p self. A negative index is
     * counted from the end before it gets here, so one still negative is out
     * of range.
     * @returns @c false with IndexError set when it does not.
     */
    static bool check_index(Array* self, Py_ssize_t index) noexcept
    {
        if (index < 0)
        {
            PyErr_SetString(PyExc_IndexError, "index out of range");
            return false;
        }

        if (index >= static_cast<Py_ssize_t>(self->array->Size()))
        {
            PyErr_SetString(PyExc_IndexError, "index out of range");
            return false;
        }

        return true;
    }

    PyObject* Array_sq_item(Array* self, Py_ssize_t index) noexcept
    {
        if (!check_index(self, index))
        {
            return nullptr;
        }

        return self->array->At(static_cast<uint32_t>(index));
    }

    int Array_sq_ass_item(Array* self, Py_ssize_t index, PyObject* value) noexcept
    {
        if (!value)
        {
            PyErr_SetString(
                PyExc_TypeError, "'Array' object doesn't support item deletion");
            return -1;
        }

        if (!check_index(self, index))
        {
            return -1;
        }

        if (!self->array->Set(static_cast<uint32_t>(index), value))
        {
            return -1;
        }

        return 0;
    }

    /**
     * __getitem__, which is an index or a slice.
     *
     * A slice is a new array of the same element type holding copies of the
     * elements it names, which is what slicing a projected vector gives too.
     */
    static PyObject* Array_mp_subscript(Array* self, PyObject* key) noexcept
    {
        auto const size = static_cast<Py_ssize_t>(self->array->Size());

        if (PySlice_Check(key))
        {
            Py_ssize_t start{};
            Py_ssize_t stop{};
            Py_ssize_t step{};

            if (PySlice_Unpack(key, &start, &stop, &step) < 0)
            {
                return nullptr;
            }

            auto const length = PySlice_AdjustIndices(size, &start, &stop, step);

            if (step != 1)
            {
                PyErr_SetString(
                    PyExc_NotImplementedError,
                    "slices with step other than 1 are not implemented");
                return nullptr;
            }

            auto slice = self->array->Slice(
                static_cast<uint32_t>(start), static_cast<uint32_t>(length));
            if (!slice)
            {
                return nullptr;
            }

            return Array_New(std::move(slice));
        }

        if (!PyIndex_Check(key))
        {
            PyErr_Format(
                PyExc_TypeError,
                "indices must be integers or slices, not '%s'",
                Py_TYPE(key)->tp_name);
            return nullptr;
        }

        auto index = PyNumber_AsSsize_t(key, PyExc_IndexError);
        if (index == -1 && PyErr_Occurred())
        {
            return nullptr;
        }

        if (index < 0)
        {
            index += size;
        }

        return Array_sq_item(self, index);
    }

    /**
     * Whether @p self and @p other hold equal elements in the same order.
     *
     * The element types do not have to match, as with array.array: an array
     * of Int32 equals an array of Int64 that holds the same numbers.
     *
     * @returns -1 with a Python error set.
     */
    static int Array_equal(py::Array& self, py::Array& other) noexcept
    {
        auto const size = self.Size();

        if (other.Size() != size)
        {
            return 0;
        }

        for (uint32_t i = 0; i < size; i++)
        {
            pyobj_handle item{self.At(i)};
            if (!item)
            {
                return -1;
            }

            pyobj_handle other_item{other.At(i)};
            if (!other_item)
            {
                return -1;
            }

            auto const equal
                = PyObject_RichCompareBool(item.get(), other_item.get(), Py_EQ);
            if (equal != 1)
            {
                return equal;
            }
        }

        return 1;
    }

    /**
     * == and != against another array, which is the only thing an array
     * equals, as a list equals only a list: an array and a list of the same
     * elements compare unequal, and list(array) is the spelling that compares
     * the elements with a list's.
     */
    static PyObject* Array_tp_richcompare(Array* self, PyObject* other, int op) noexcept
    {
        if (op != Py_EQ && op != Py_NE)
        {
            Py_RETURN_NOTIMPLEMENTED;
        }

        auto const other_array = Array_Get(other);
        if (!other_array)
        {
            Py_RETURN_NOTIMPLEMENTED;
        }

        auto const equal = Array_equal(*self->array, *other_array);
        if (equal == -1)
        {
            return nullptr;
        }

        return PyBool_FromLong(op == Py_EQ ? equal : !equal);
    }

    static PyObject* Array_tp_repr(Array* self) noexcept
    {
        auto const type = self->array->WinrtElementTypeName();

        pyobj_handle name{PyUnicode_FromWideChar(type.data(), type.size())};
        if (!name)
        {
            return nullptr;
        }

        pyobj_handle items{PySequence_List(reinterpret_cast<PyObject*>(self))};
        if (!items)
        {
            return nullptr;
        }

        return PyUnicode_FromFormat("Array(%U, %R)", name.get(), items.get());
    }

    static int Array_bf_getbuffer(Array* self, Py_buffer* view, int flags) noexcept
    {
        // A buffer keeps the pointer it was given until whoever holds it lets
        // go, and the exporter is never asked again, so one over a fill array
        // would still point at the caller's elements after take_back() has
        // given them back.
        if (self->array->IsFillArray())
        {
            view->obj = nullptr;
            PyErr_SetString(
                PyExc_BufferError,
                "a fill array cannot be exported as a buffer: its elements belong "
                "to the WinRT caller and go back to it when the call returns, so "
                "copy it with a slice, or assign its items");
            return -1;
        }

        // Writing an element that holds references through a buffer would put
        // a pointer in the array that nothing owns, so those elements are
        // written by item assignment, which converts the value.
        auto const readonly = self->array->HoldsReferences();

        if (readonly)
        {
            if ((flags & PyBUF_WRITABLE) == PyBUF_WRITABLE)
            {
                view->obj = nullptr;
                PyErr_SetString(
                    PyExc_BufferError,
                    "an array whose elements hold references is not writable "
                    "as a buffer: assign its items instead");
                return -1;
            }
        }

        // An array of numerics structs is a block of floats with the shape of
        // its element after its length, which is C order and not Fortran
        // order; every other array is its elements, one dimension of them.
        auto const element_shape = self->array->ElementShape();
        auto const ndim = 1 + static_cast<int>(element_shape.size());

        if (ndim > 1)
        {
            if ((flags & PyBUF_F_CONTIGUOUS) == PyBUF_F_CONTIGUOUS)
            {
                view->obj = nullptr;
                PyErr_SetString(
                    PyExc_BufferError,
                    "an array of numerics structs is not Fortran contiguous");
                return -1;
            }
        }

        // The shape and the strides live as long as the view does, in one
        // block that Array_bf_releasebuffer frees.
        Py_ssize_t* dimensions = nullptr;

        if ((flags & PyBUF_ND) == PyBUF_ND)
        {
            dimensions
                = static_cast<Py_ssize_t*>(PyMem_Malloc(2 * ndim * sizeof(Py_ssize_t)));
            if (!dimensions)
            {
                view->obj = nullptr;
                PyErr_NoMemory();
                return -1;
            }
        }

        view->readonly = readonly ? 1 : 0;

        // required fields
        view->obj = Py_NewRef(self);
        view->buf = reinterpret_cast<void*>(self->array->Data());
        view->len
            = static_cast<Py_ssize_t>(self->array->Size()) * self->array->ValueSize();
        view->itemsize = element_shape.empty()
                             ? static_cast<Py_ssize_t>(self->array->ValueSize())
                             : static_cast<Py_ssize_t>(sizeof(float));
        view->internal = dimensions;

        if ((flags & PyBUF_FORMAT) == PyBUF_FORMAT)
        {
            view->format = element_shape.empty()
                               ? const_cast<char*>(self->array->Format().data())
                               : const_cast<char*>("f");
        }
        else
        {
            view->format = nullptr;
        }

        if (dimensions)
        {
            view->ndim = ndim;
            view->shape = dimensions;
            view->shape[0] = self->array->Size();

            for (int i = 1; i < ndim; i++)
            {
                view->shape[i] = element_shape[i - 1];
            }
        }
        else
        {
            view->ndim = 1;
            view->shape = nullptr;
        }

        // PyBUF_STRIDES includes PyBUF_ND, so the block is there.
        if ((flags & PyBUF_STRIDES) == PyBUF_STRIDES)
        {
            view->strides = dimensions + ndim;

            auto stride = view->itemsize;

            for (auto i = ndim; i-- > 0;)
            {
                view->strides[i] = stride;
                stride *= view->shape[i];
            }
        }
        else
        {
            view->strides = nullptr;
        }

        view->suboffsets = nullptr;

        self->array->AddExport();

        return 0;
    }

    static void Array_bf_releasebuffer(Array* self, Py_buffer* view) noexcept
    {
        PyMem_Free(view->internal);
        self->array->RemoveExport();
    }

    static PyType_Slot Array_type_slots[] = {
        {Py_tp_doc, const_cast<char*>(Array_doc)},
        {Py_tp_new, reinterpret_cast<void*>(Array_tp_new)},
        {Py_tp_dealloc, reinterpret_cast<void*>(Array_tp_dealloc)},
        {Py_tp_getset, reinterpret_cast<void*>(Array_tp_getset)},
        {Py_tp_methods, reinterpret_cast<void*>(Array_tp_methods)},
        {Py_tp_repr, reinterpret_cast<void*>(Array_tp_repr)},
        {Py_tp_richcompare, reinterpret_cast<void*>(Array_tp_richcompare)},
        {Py_mp_subscript, reinterpret_cast<void*>(Array_mp_subscript)},
        {Py_sq_length, reinterpret_cast<void*>(Array_sq_length)},
        {Py_sq_item, reinterpret_cast<void*>(Array_sq_item)},
        {Py_sq_ass_item, reinterpret_cast<void*>(Array_sq_ass_item)},
        {Py_bf_getbuffer, reinterpret_cast<void*>(Array_bf_getbuffer)},
        {Py_bf_releasebuffer, reinterpret_cast<void*>(Array_bf_releasebuffer)},
        {},
    };

    PyType_Spec Array_type_spec = {
        "winrt.system.Array", sizeof(Array), 0, Py_TPFLAGS_DEFAULT, Array_type_slots};

} // namespace py::cpp::_winrt
