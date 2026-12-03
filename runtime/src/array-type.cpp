#include "_winrt.h"
#include "array-new.h"
#include "array-storage.h"
#include "array-type.h"
#include "handles.h"
#include "prelude.h"

#include <cstddef>
#include <cstdint>
#include <memory>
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
