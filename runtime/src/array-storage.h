// The elements a winrt.system.Array holds, whose type is a type code, and the
// ways the interpreter makes them: from the elements a call hands back, from
// the elements a WinRT caller passes or lends, empty for a call that asks for
// an array to fill, for Array(type) of a projected type or of a type that a
// type code alone names, such as Int32 or str, and for the GUIDs _iids_
// returns. array-storage.cpp says more.

#pragma once

#include <Python.h>

#include "array-elements.h"
#include "dispatch-convert.h"
#include "dispatch.h"
#include "table.h"
#include "type-codes.h"

#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <string_view>

namespace py::interp
{
    /**
     * What the type code of an array's elements does not say about them: the
     * format of a struct and the name of a type a table names.
     *
     * Shared, because a slice describes its elements the same way, and absent
     * for a type code that says both, so that an array of one carries no
     * strings.
     */
    struct element_text
    {
        std::string format;
        std::wstring name;
    };
} // namespace py::interp

namespace py
{
    /**
     * A WinRT array whose element type is a type code.
     *
     * The element type is whatever a table, Array() or _iids_ named, so every
     * operation goes through the value conversions the rest of the interpreter
     * uses, and the storage is managed by hand because there is no C++ type T
     * for a winrt::com_array<T> to hold it.
     *
     * An array either owns its elements - it allocated them, or took over the
     * ones a call handed back - or is lent them by a WinRT caller for the
     * length of one call, which is the only way a Python implementation can
     * write into the array it was given to fill.
     */
    struct Array
    {
        Array(
            interp::projection& owner,
            interp::arg_desc const& element,
            uint32_t value_size,
            std::shared_ptr<interp::element_text const> text) noexcept;

        Array(Array const&) = delete;
        Array& operator=(Array const&) = delete;

        ~Array();

        void attach(uint32_t count, void* data) noexcept;

        void lend(uint32_t count, void* data) noexcept;

        void take_back() noexcept;

        bool Alloc(uint32_t size) noexcept;

        std::wstring_view WinrtElementTypeName() noexcept;

        /**
         * Gets the Py_buffer format string for this array type.
         *
         * The format string must be compatible with the struct module.
         */
        std::string_view Format() noexcept
        {
            if (auto const scalar = table::traits_of(element_.code).format)
            {
                return scalar;
            }

            return text_->format;
        }

        /**
         * Whether an element holds references - a string, an object, or a
         * struct with a field that does - which copying its bytes does not
         * duplicate.
         */
        bool HoldsReferences() noexcept
        {
            return interp::owns_resources(element_.code, element_.info);
        }

        /**
         * Gets the number of elements in the array.
         */
        uint32_t Size() noexcept
        {
            guard lock{*this};
            return size_;
        }

        /**
         * Gets the size of a single element in bytes for this array type.
         */
        size_t ValueSize() noexcept
        {
            return value_size_;
        }

        /**
         * Gets a pointer to the array buffer.
         */
        void* Data() noexcept
        {
            return data_;
        }

        PyObject* At(uint32_t index) noexcept;

        bool Set(uint32_t index, PyObject* item) noexcept;

        std::unique_ptr<Array> Slice(uint32_t start, uint32_t count) noexcept;

        /**
         * The shape of one element as a block of floats when the element is
         * one of the Windows.Foundation.Numerics structs, whose arrays export
         * a block of floats with one more dimension rather than named fields;
         * empty for every other element.
         */
        std::span<Py_ssize_t const> ElementShape() noexcept
        {
            return interp::element_shape(element_);
        }

        /**
         * Whether this is the fill array of a call that is still running: the
         * elements are the WinRT caller's own, written by the callee, and go
         * back to the caller when the call returns.
         */
        bool IsFillArray() noexcept
        {
            guard lock{*this};
            return !owns_;
        }

        /**
         * Counts an export of the elements through the buffer protocol, which
         * lasts until RemoveExport().
         *
         * An element that holds a reference cannot be replaced while there is
         * one, as a bytearray cannot be resized: whoever has the buffer - a
         * WinRT call it was passed to, which runs without the GIL, or a
         * memoryview - reads the reference, and replacing the element would
         * release it.
         */
        void AddExport() noexcept
        {
            guard lock{*this};
            export_count_++;
        }

        /**
         * Counts the end of an export that AddExport() counted.
         */
        void RemoveExport() noexcept
        {
            guard lock{*this};
            export_count_--;
        }

      private:
        /**
         * Whether the elements are exported through the buffer protocol. The
         * caller holds the lock.
         */
        bool Exported() const noexcept
        {
            return export_count_ != 0;
        }

        /**
         * Sets the error for an element that holds a reference and was not
         * replaced because the elements are exported.
         */
        static void SetExportedError() noexcept
        {
            PyErr_SetString(
                PyExc_BufferError,
                "Existing exports of data: an element that holds a reference "
                "cannot be replaced");
        }

        /**
         * Holds the lock over an array's elements for a scope.
         *
         * Free-threading is what this is for: assigning an element that holds
         * a reference releases the one it replaces, so a thread still reading
         * that one would read freed memory. Under the GIL only one thread
         * touches an array at a time, and the guard compiles away.
         *
         * The lock covers copying an element's bytes and duplicating what
         * they refer to, and never a conversion, which can run Python: a
         * PyMutex is not recursive, and Python run under it could come back to
         * the same array. So an element is copied out under the lock and
         * converted after it, and a value is converted first and swapped in
         * under it, with the element it replaces released afterwards. Nor is
         * a Python error set under it, since making the exception can run a
         * collection and with it a finalizer.
         *
         * The buffer protocol is not locked. An array whose elements hold
         * references exports them read-only, so the worst a write racing an
         * assignment can do is tear a value that has no references in it, as
         * with a bytearray; and such an element is not replaced while it is
         * exported (AddExport()).
         */
        class guard
        {
          public:
            guard(guard const&) = delete;
            guard& operator=(guard const&) = delete;

#ifdef Py_GIL_DISABLED
            explicit guard(Array& array) noexcept : mutex_(&array.mutex_)
            {
                PyMutex_Lock(mutex_);
            }

            ~guard()
            {
                PyMutex_Unlock(mutex_);
            }

          private:
            PyMutex* mutex_;
#else
            explicit guard(Array&) noexcept
            {
            }
#endif
        };

        bool allocate(uint32_t size) noexcept;

        template<typename T>
        PyObject* value_at(uint32_t index) noexcept;

        template<typename T>
        bool value_set(uint32_t index, PyObject* item) noexcept;

        template<typename T>
        PyObject* reference_at(uint32_t index) noexcept;

        template<typename T>
        bool reference_set(uint32_t index, T& value) noexcept;

        bool string_set(uint32_t index, PyObject* item) noexcept;

        bool object_set(uint32_t index, PyObject* item) noexcept;

        PyObject* plain_at(uint32_t index) noexcept;

        bool plain_set(uint32_t index, PyObject* item) noexcept;

        PyObject* owned_at(uint32_t index) noexcept;

        bool owned_set(uint32_t index, PyObject* item) noexcept;

        uint8_t* at(uint32_t index) const noexcept;

        uint8_t* slot(uint32_t index) const noexcept;

        void release_values(uint8_t* first, uint32_t count) noexcept;

        void release_each(
            table::resources held, uint8_t* first, uint32_t count) noexcept;

        void clear() noexcept;

#ifdef Py_GIL_DISABLED
        PyMutex mutex_{};
#endif
        uint32_t export_count_{};
        interp::projection* owner_;
        interp::arg_desc element_;
        uint32_t value_size_;
        /// What the type code does not say, and otherwise null.
        std::shared_ptr<interp::element_text const> text_;
        uint32_t size_{};
        void* data_{};
        /// Whether the elements are this array's to free, which a lent one's
        /// are not.
        bool owns_{true};
    };
} // namespace py

namespace py::interp
{
    struct array_out;

    PyObject* array_take_python(
        projection& owner, arg_desc& element, array_out& received) noexcept;

    PyObject* array_take_python(
        projection& owner, table::type_code code, array_out& received) noexcept;

    PyObject* array_to_python(
        projection& owner,
        arg_desc& element,
        uint32_t count,
        void const* data) noexcept;

    PyObject* array_lend_python(
        projection& owner,
        arg_desc& element,
        uint32_t count,
        void* data,
        py::Array*& lent) noexcept;

    void take_back_array(py::Array& lent) noexcept;

    PyObject* new_array(projection& owner, arg_desc& element, uint32_t count) noexcept;

    bool make_array_of(PyTypeObject* type, std::unique_ptr<py::Array>& array) noexcept;

    bool make_array_of(
        projection& owner,
        table::type_code code,
        std::unique_ptr<py::Array>& array) noexcept;
} // namespace py::interp
