// The objects that carry a value across the language boundary: the PyObject
// layout that holds a WinRT object, and py::IPywinrtObject, which finds the
// Python object behind a WinRT one.
//
// This is only the storage. Converting values (py::converter), which is what
// creates these objects, is in convert.h and convert.cpp, and the WinRT side of
// a Python subclass of a composable type is in the runtime's compose.cpp.

#pragma once

#include "prelude.h"

#include <cstddef>
#include <cstdint>
#include <type_traits>

namespace py
{
    /**
     * Python PyObject struct for wrapping WinRT objects and interfaces.
     *
     * @tparam T   The WinRT type to wrap (e.g. `winrt::Windows::...`).
     */
    template<typename T>
    struct winrt_wrapper
    {
        PyObject_HEAD
        /** The winrt object instance. */
        T obj{};
        static_assert(std::is_base_of_v<winrt::Windows::Foundation::IUnknown, T>);
    };

    /**
     * @c tp_basicsize of @c _winrt.Object, which every wrapper type the runtime
     * builds from a table inherits.
     */
    inline constexpr size_t object_basicsize
        = sizeof(winrt_wrapper<winrt::Windows::Foundation::IUnknown>);

    static_assert(
        std::is_standard_layout_v<winrt_wrapper<winrt::Windows::Foundation::IUnknown>>);
    static_assert(object_basicsize == sizeof(PyObject) + sizeof(void*));
    static_assert(
        offsetof(winrt_wrapper<winrt::Windows::Foundation::IUnknown>, obj)
        == sizeof(PyObject));

    struct
#if WINRT_IMPL_HAS_DECLSPEC_UUID
        __declspec(uuid("9c3654bc-4adc-463a-b392-d6bc9289c925"))
#endif
        IPywinrtObject : ::IUnknown
    {
        virtual int32_t __stdcall GetPyObject(PyObject*&) = 0;
    };
} // namespace py

#if !WINRT_IMPL_HAS_DECLSPEC_UUID
__CRT_UUID_DECL(
    py::IPywinrtObject,
    // clang-format off
    0x9c3654bc, 0x4adc, 0x463a, 0xb3, 0x92, 0xd6, 0xbc, 0x92, 0x89, 0xc9, 0x25
);
#endif
