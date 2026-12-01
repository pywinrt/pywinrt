// The conversions declared in convert.h that reach into the runtime's object
// model, defined here so that convert.h need not include the headers they use.

#include "_winrt.h"
#include "convert.h"
#include "implements.h"
#include "objects.h"
#include "prelude.h"
#include "wrappers.h"

#include <memory>

namespace
{
    /**
     * Allocates the py::winrt_wrapper layout of @p type_object, which is
     * _winrt.Object, and puts @p instance, which is not empty, in it.
     */
    PyObject* wrap(
        winrt::Windows::Foundation::IInspectable const& instance,
        PyTypeObject* type_object) noexcept
    {
        auto py_instance = reinterpret_cast<
            py::winrt_wrapper<winrt::Windows::Foundation::IInspectable>*>(
            type_object->tp_alloc(type_object, 0));

        if (!py_instance)
        {
            return nullptr;
        }

        // call C++ constructors on memory allocated from CPython heap
        std::construct_at(&py_instance->obj, instance);

        return reinterpret_cast<PyObject*>(py_instance);
    }
} // namespace

PyObject* py::converter<winrt::Windows::Foundation::IInspectable>::convert(
    winrt::Windows::Foundation::IInspectable const& value) noexcept
{
    if (!value)
    {
        Py_RETURN_NONE;
    }

    if (auto* const started = interp::python_object_of(winrt::get_abi(value)))
    {
        return started;
    }

    auto object_type = get_object_type();

    if (!object_type)
    {
        return nullptr;
    }

    return wrap(value, object_type);
}

winrt::Windows::Foundation::IInspectable py::converter<
    winrt::Windows::Foundation::IInspectable>::convert_to(PyObject* obj)
{
    // unwrap_abi() refuses an instance of a Python class derived from a
    // composable one that is not composed yet, as every other conversion does.
    winrt::Windows::Foundation::IInspectable value;
    winrt::attach_abi(
        value,
        interp::unwrap_abi(
            obj, &winrt::guid_of<winrt::Windows::Foundation::IInspectable>()));

    return value;
}
