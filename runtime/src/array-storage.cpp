// The elements a winrt.system.Array holds, whose type is a type code.
//
// Its elements are owned the way winrt::com_array owns them - allocated by
// CoTaskMemAlloc, each string and interface pointer released one by one -
// because that is how a callee allocates the elements a call hands back, which
// the array takes over. The element conversions are the ones every other
// value goes through, in dispatch-convert.cpp, and array-arguments.cpp says why
// the allocator is CoTaskMemAlloc.

#include <Python.h>

#include "array-elements.h"
#include "array-storage.h"
#include "array-type.h"
#include "convert.h"
#include "dispatch-convert.h"
#include "dispatch.h"
#include "errors.h"
#include "handles.h"
#include "objects.h"
#include "prelude.h"
#include "table.h"
#include "type-codes.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <memory>
#include <new>
#include <span>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>

namespace py::interp
{
    namespace
    {
        /**
         * Room for one element outside an array, zeroed, and on the stack
         * when the element is small enough.
         */
        class element_storage
        {
          public:
            element_storage(element_storage const&) = delete;
            element_storage& operator=(element_storage const&) = delete;

            explicit element_storage(size_t size) noexcept
            {
                if (size <= sizeof(inline_))
                {
                    std::memset(inline_, 0, size);
                    return;
                }

                // make_unique() value-initializes the bytes, which zeroes them.
                try
                {
                    heap_ = std::make_unique<uint8_t[]>(size);
                }
                catch (std::bad_alloc const&)
                {
                    data_ = nullptr;
                    return;
                }

                data_ = heap_.get();
            }

            /**
             * The storage, or @c nullptr when it could not be allocated.
             */
            uint8_t* get() const noexcept
            {
                return data_;
            }

          private:
            alignas(std::max_align_t) uint8_t inline_[64];
            std::unique_ptr<uint8_t[]> heap_;
            uint8_t* data_{inline_};
        };

        /**
         * Room for one element that is bytes and nothing else, which is as
         * wide as a GUID at most.
         */
        using plain_value = uint64_t[2];

        consteval bool plain_values_fit() noexcept
        {
            for (auto const& row : table::code_rows)
            {
                if (row.traits.resources != table::resources::none)
                {
                    continue;
                }

                if (row.traits.size > sizeof(plain_value))
                {
                    return false;
                }
            }

            return true;
        }

        static_assert(plain_values_fit());

        /**
         * Releases a string that an array element held, with the GIL as the
         * caller has it, for the reason Array::release_values() gives.
         */
        void release_reference(winrt::hstring& text) noexcept
        {
            text.clear();
        }

        /**
         * Releases an object that an array element held, if there is one. Its
         * reference may be the last one to a proxy, so it is released without
         * the GIL.
         */
        void release_reference(winrt::Windows::Foundation::IInspectable& value) noexcept
        {
            if (!value)
            {
                return;
            }

            auto _gil = release_gil();
            value = nullptr;
        }
    } // namespace
} // namespace py::interp

namespace py
{
    Array::Array(
        interp::projection& owner,
        interp::arg_desc const& element,
        uint32_t value_size,
        std::shared_ptr<interp::element_text const> text) noexcept
        : owner_{&owner}, element_{element}, value_size_{value_size},
          text_{std::move(text)}
    {
    }

    Array::~Array()
    {
        clear();
    }

    /**
     * Takes over @p count elements that a call allocated.
     */
    void Array::attach(uint32_t count, void* data) noexcept
    {
        clear();
        size_ = count;
        data_ = data;
        owns_ = true;
    }

    /**
     * Points at @p count elements a WinRT caller owns, so that what
     * Python writes into the array goes to the caller rather than to a
     * copy of it.
     */
    void Array::lend(uint32_t count, void* data) noexcept
    {
        clear();
        size_ = count;
        data_ = data;
        owns_ = false;
    }

    /**
     * Gives back the elements a WinRT caller lent, which its call is
     * about to stop answering for.
     */
    void Array::take_back() noexcept
    {
        guard lock{*this};
        WINRT_ASSERT(!Exported());
        size_ = 0;
        data_ = nullptr;
        owns_ = true;
    }

    /**
     * Allocates a new array.
     * @param [in]  size    The number of elements in the array.
     * @returns @c true on success, otherwise sets Python error and returns
     * @c false.
     */
    bool Array::Alloc(uint32_t size) noexcept
    {
        if (!allocate(size))
        {
            return false;
        }

        if (size == 0)
        {
            return true;
        }

        std::memset(data_, 0, static_cast<size_t>(size) * value_size_);

        return true;
    }

    /**
     * Allocates @p size elements and leaves their bytes as the allocator
     * left them, for a caller that writes every one of them.
     * @returns @c false with a Python error set.
     */
    bool Array::allocate(uint32_t size) noexcept
    {
        clear();

        if (size == 0)
        {
            return true;
        }

        if (!cpp::_winrt::Array_CheckSize(size, value_size_))
        {
            return false;
        }

        auto const bytes = static_cast<size_t>(size) * value_size_;
        auto const data = ::WINRT_IMPL_CoTaskMemAlloc(bytes);
        if (!data)
        {
            PyErr_NoMemory();
            return false;
        }

        size_ = size;
        data_ = data;

        return true;
    }

    /**
     * Gets the WinRT name of the element type of the array.
     */
    std::wstring_view Array::WinrtElementTypeName() noexcept
    {
        if (auto const fundamental = table::traits_of(element_.code).winrt_name)
        {
            return fundamental;
        }

        return text_->name;
    }

    /**
     * Gets the item a @p index and converts it to a Python object.
     * @param [in]  index   The index of the item in the array.
     * @returns A new reference to a Python object or sets Python error and returns
     * @c nullptr on failure.
     */
    PyObject* Array::At(uint32_t index) noexcept
    {
        switch (element_.code)
        {
        case table::type_code::boolean:
            return value_at<bool>(index);
        case table::type_code::int8:
            return value_at<int8_t>(index);
        case table::type_code::uint8:
            return value_at<uint8_t>(index);
        case table::type_code::int16:
            return value_at<int16_t>(index);
        case table::type_code::uint16:
            return value_at<uint16_t>(index);
        case table::type_code::int32:
            return value_at<int32_t>(index);
        case table::type_code::uint32:
            return value_at<uint32_t>(index);
        case table::type_code::int64:
            return value_at<int64_t>(index);
        case table::type_code::uint64:
            return value_at<uint64_t>(index);
        case table::type_code::single:
            return value_at<float>(index);
        case table::type_code::double_:
            return value_at<double>(index);
        case table::type_code::char16:
            return value_at<char16_t>(index);
        case table::type_code::guid:
            return value_at<winrt::guid>(index);
        case table::type_code::datetime:
            return value_at<winrt::Windows::Foundation::DateTime>(index);
        case table::type_code::timespan:
            return value_at<winrt::Windows::Foundation::TimeSpan>(index);
        case table::type_code::string:
            return reference_at<winrt::hstring>(index);
        case table::type_code::void_:
        case table::type_code::hresult:
        case table::type_code::event_token:
        case table::type_code::enum32:
        case table::type_code::enum_u32:
            return plain_at(index);
        case table::type_code::object:
            return reference_at<winrt::Windows::Foundation::IInspectable>(index);
        case table::type_code::struct_:
        case table::type_code::interface_:
        case table::type_code::class_:
        case table::type_code::delegate:
        case table::type_code::generic:
        case table::type_code::reference:
            return owned_at(index);
        }

        table::unknown_type_code();
    }

    /**
     * Converts @p item to a WinRT object and stores it in the array.
     * @param [in]  index   The index of the item in the array.
     * @param [in]  item    The Python object to convert and store.
     * @returns @c true on success, otherwise sets Python error and returns
     * @c false.
     */
    bool Array::Set(uint32_t index, PyObject* item) noexcept
    {
        // Checked before the conversion as well as after it, so that an
        // index out of range is reported as one whatever the value is.
        if (index >= Size())
        {
            PyErr_SetString(PyExc_IndexError, "index out of range");
            return false;
        }

        switch (element_.code)
        {
        case table::type_code::boolean:
            return value_set<bool>(index, item);
        case table::type_code::int8:
            return value_set<int8_t>(index, item);
        case table::type_code::uint8:
            return value_set<uint8_t>(index, item);
        case table::type_code::int16:
            return value_set<int16_t>(index, item);
        case table::type_code::uint16:
            return value_set<uint16_t>(index, item);
        case table::type_code::int32:
            return value_set<int32_t>(index, item);
        case table::type_code::uint32:
            return value_set<uint32_t>(index, item);
        case table::type_code::int64:
            return value_set<int64_t>(index, item);
        case table::type_code::uint64:
            return value_set<uint64_t>(index, item);
        case table::type_code::single:
            return value_set<float>(index, item);
        case table::type_code::double_:
            return value_set<double>(index, item);
        case table::type_code::char16:
            return value_set<char16_t>(index, item);
        case table::type_code::guid:
            return value_set<winrt::guid>(index, item);
        case table::type_code::datetime:
            return value_set<winrt::Windows::Foundation::DateTime>(index, item);
        case table::type_code::timespan:
            return value_set<winrt::Windows::Foundation::TimeSpan>(index, item);
        case table::type_code::string:
            return string_set(index, item);
        case table::type_code::void_:
        case table::type_code::hresult:
        case table::type_code::event_token:
        case table::type_code::enum32:
        case table::type_code::enum_u32:
            return plain_set(index, item);
        case table::type_code::object:
            return object_set(index, item);
        case table::type_code::struct_:
        case table::type_code::interface_:
        case table::type_code::class_:
        case table::type_code::delegate:
        case table::type_code::generic:
        case table::type_code::reference:
            return owned_set(index, item);
        }

        table::unknown_type_code();
    }

    /**
     * Copies @p count elements starting at @p start into a new array of
     * the same element type.
     * @param [in]  start   The index of the first element to copy.
     * @param [in]  count   The number of elements to copy, which the
     * caller has checked fit in the array. If they no longer do when they
     * are copied - a lent array taken back meanwhile - the new array is
     * empty.
     * @returns The new array or sets Python error and returns @c nullptr
     * on failure.
     */
    std::unique_ptr<Array> Array::Slice(uint32_t start, uint32_t count) noexcept
    {
        std::unique_ptr<Array> copy;

        try
        {
            copy = std::make_unique<Array>(*owner_, element_, value_size_, text_);
        }
        catch (...)
        {
            to_PyErr();
            return nullptr;
        }

        // The copy writes every byte of elements that hold no references and
        // cannot fail part way, so their block is not zeroed first. A block
        // whose elements hold references is, so that clear() after a copy
        // that throws finds nothing in the elements the copy did not reach.
        auto const allocated
            = HoldsReferences() ? copy->Alloc(count) : copy->allocate(count);
        if (!allocated)
        {
            return nullptr;
        }

        if (count == 0)
        {
            return copy;
        }

        auto copied = false;

        try
        {
            guard lock{*this};

            // A lent array that was taken back since the caller measured
            // it has nothing left to copy.
            if (static_cast<uint64_t>(start) + count <= size_)
            {
                copy_values(element_, copy->at(0), at(start), count, value_size_);
                copied = true;
            }
        }
        catch (...)
        {
            to_PyErr();
            return nullptr;
        }

        if (!copied)
        {
            if (!copy->Alloc(0))
            {
                return nullptr;
            }
        }

        return copy;
    }

    /**
     * At() of an element of a fundamental type, which is @p T as the ABI
     * lays it out: the element is read as one under the lock and
     * converted with the converter of @p T after it.
     */
    template<typename T>
    PyObject* Array::value_at(uint32_t index) noexcept
    {
        static_assert(std::is_trivially_copyable_v<T>);

        T value{};
        auto copied = false;

        {
            guard lock{*this};

            if (auto const source = slot(index))
            {
                value = interp::load<T>(source);
                copied = true;
            }
        }

        if (!copied)
        {
            PyErr_SetString(PyExc_IndexError, "index out of range");
            return nullptr;
        }

        return convert(value);
    }

    /**
     * Set() of an element of a fundamental type, once the index has been
     * checked.
     */
    template<typename T>
    bool Array::value_set(uint32_t index, PyObject* item) noexcept
    {
        static_assert(std::is_trivially_copyable_v<T>);

        T value{};

        try
        {
            value = convert_to<T>(item);
        }
        catch (...)
        {
            to_PyErr();
            return false;
        }

        auto stored = false;

        {
            guard lock{*this};

            if (auto const target = slot(index))
            {
                std::memcpy(target, &value, sizeof(value));
                stored = true;
            }
        }

        if (!stored)
        {
            PyErr_SetString(PyExc_IndexError, "index out of range");
            return false;
        }

        return true;
    }

    /**
     * At() of an element that is one reference, a string or an Object, which
     * @p T holds. A copy of the reference is taken under the lock, so that
     * another thread assigning the element cannot release it under the
     * conversion.
     */
    template<typename T>
    PyObject* Array::reference_at(uint32_t index) noexcept
    {
        T value;
        auto copied = false;

        try
        {
            guard lock{*this};

            if (auto const source = slot(index))
            {
                winrt::copy_from_abi(value, interp::load<void*>(source));
                copied = true;
            }
        }
        catch (...)
        {
            to_PyErr();
            return nullptr;
        }

        if (!copied)
        {
            PyErr_SetString(PyExc_IndexError, "index out of range");
            return nullptr;
        }

        return convert(value);
    }

    /**
     * Set() of an element that is one reference, a string or an Object, once
     * the index has been checked and @p value holds the converted item. The
     * reference is swapped in under the lock.
     */
    template<typename T>
    bool Array::reference_set(uint32_t index, T& value) noexcept
    {
        auto refused = false;
        auto stored = false;

        {
            guard lock{*this};

            refused = Exported();

            if (!refused)
            {
                if (auto const target = slot(index))
                {
                    auto const replaced = interp::load<void*>(target);
                    auto const abi = winrt::detach_abi(value);
                    std::memcpy(target, &abi, sizeof(abi));
                    winrt::attach_abi(value, replaced);
                    stored = true;
                }
            }
        }

        // What value holds now is the reference replaced, or the one refused,
        // or, when a lent array was taken back meanwhile, the one there was
        // nowhere to put.
        interp::release_reference(value);

        if (refused)
        {
            SetExportedError();
            return false;
        }

        if (!stored)
        {
            PyErr_SetString(PyExc_IndexError, "index out of range");
            return false;
        }

        return true;
    }

    /**
     * Set() of a string element, once the index has been checked.
     */
    bool Array::string_set(uint32_t index, PyObject* item) noexcept
    {
        winrt::hstring text;

        try
        {
            text = convert_to<winrt::hstring>(item);
        }
        catch (...)
        {
            to_PyErr();
            return false;
        }

        return reference_set(index, text);
    }

    /**
     * Set() of an Object element, once the index has been checked. The value
     * is converted as any value typed Object is, which no interface ID
     * narrows.
     */
    bool Array::object_set(uint32_t index, PyObject* item) noexcept
    {
        winrt::Windows::Foundation::IInspectable value;

        try
        {
            winrt::attach_abi(value, interp::unwrap_abi(item, nullptr));
        }
        catch (...)
        {
            to_PyErr();
            return false;
        }

        return reference_set(index, value);
    }

    /**
     * At() of an element that is bytes and nothing else, which needs no
     * room but the stack and nothing released after the conversion.
     */
    PyObject* Array::plain_at(uint32_t index) noexcept
    {
        interp::plain_value value{};
        auto copied = false;

        {
            guard lock{*this};

            if (auto const source = slot(index))
            {
                std::memcpy(value, source, value_size_);
                copied = true;
            }
        }

        if (!copied)
        {
            PyErr_SetString(PyExc_IndexError, "index out of range");
            return nullptr;
        }

        return convert_out(*owner_, element_, value);
    }

    /**
     * Set() of an element that is bytes and nothing else, which has
     * nothing to release, whether it is replaced or refused.
     */
    bool Array::plain_set(uint32_t index, PyObject* item) noexcept
    {
        interp::plain_value value{};

        try
        {
            convert_to_abi(
                *owner_, element_.code, element_.type, element_.info, item, value);
        }
        catch (...)
        {
            to_PyErr();
            return false;
        }

        auto stored = false;

        {
            guard lock{*this};

            if (auto const target = slot(index))
            {
                std::memcpy(target, value, value_size_);
                stored = true;
            }
        }

        if (!stored)
        {
            PyErr_SetString(PyExc_IndexError, "index out of range");
            return false;
        }

        return true;
    }

    /**
     * At() of an element that holds an interface pointer or is a struct.
     * Out of line, so that the room it needs is not part of the frame of
     * At().
     */
    WINRT_IMPL_NOINLINE PyObject* Array::owned_at(uint32_t index) noexcept
    {
        // The element is converted from a copy of it, so that another
        // thread assigning it cannot release it under the conversion.
        interp::element_storage value{value_size_};
        if (!value.get())
        {
            PyErr_NoMemory();
            return nullptr;
        }

        auto copied = false;

        try
        {
            guard lock{*this};

            if (auto const source = slot(index))
            {
                copy_values(element_, value.get(), source, 1, value_size_);
                copied = true;
            }
        }
        catch (...)
        {
            to_PyErr();
            return nullptr;
        }

        if (!copied)
        {
            PyErr_SetString(PyExc_IndexError, "index out of range");
            return nullptr;
        }

        auto const result = convert_borrowed(*owner_, element_, value.get());
        release_value(
            table::traits_of(element_.code).resources, element_.info, value.get());

        return result;
    }

    /**
     * Set() of an element that holds an interface pointer or is a struct,
     * once the index has been checked. Out of line for the same reason as
     * owned_at().
     */
    WINRT_IMPL_NOINLINE bool Array::owned_set(uint32_t index, PyObject* item) noexcept
    {
        interp::element_storage value{value_size_};
        if (!value.get())
        {
            PyErr_NoMemory();
            return false;
        }

        try
        {
            convert_to_abi(
                *owner_,
                element_.code,
                element_.type,
                element_.info,
                item,
                value.get());
        }
        catch (...)
        {
            release_value(
                table::traits_of(element_.code).resources, element_.info, value.get());
            to_PyErr();
            return false;
        }

        auto refused = false;
        auto stored = false;

        {
            guard lock{*this};

            if (HoldsReferences())
            {
                refused = Exported();
            }

            if (!refused)
            {
                if (auto const target = slot(index))
                {
                    std::swap_ranges(value.get(), value.get() + value_size_, target);
                    stored = true;
                }
            }
        }

        // What value holds now is the element it replaced, or the one
        // refused, or, when a lent array was taken back meanwhile, the one
        // there was nowhere to put.
        if (HoldsReferences())
        {
            release_values(value.get(), 1);
        }

        if (refused)
        {
            SetExportedError();
            return false;
        }

        if (!stored)
        {
            PyErr_SetString(PyExc_IndexError, "index out of range");
            return false;
        }

        return true;
    }

    uint8_t* Array::at(uint32_t index) const noexcept
    {
        return static_cast<uint8_t*>(data_) + static_cast<size_t>(index) * value_size_;
    }

    /**
     * The element @p index names, or @c nullptr when there is none. The
     * caller holds the lock.
     */
    uint8_t* Array::slot(uint32_t index) const noexcept
    {
        if (index >= size_)
        {
            return nullptr;
        }

        return at(index);
    }

    /**
     * Releases what @p count elements at @p first hold.
     *
     * An interface pointer, a struct's included, may be the last reference
     * to a proxy, which is let go of without the GIL, as a wrapper's is.
     * A string is let go of with it, since releasing one runs nothing but
     * the release, which costs less than letting go of the GIL does.
     */
    void Array::release_values(uint8_t* first, uint32_t count) noexcept
    {
        auto const held = table::traits_of(element_.code).resources;

        if (held == table::resources::string)
        {
            release_each(held, first, count);
            return;
        }

        auto _gil = release_gil();
        release_each(held, first, count);
    }

    /**
     * Releases what @p count elements at @p first hold, which is
     * @p held, with the GIL as the caller has it.
     */
    void Array::release_each(
        table::resources held, uint8_t* first, uint32_t count) noexcept
    {
        for (uint32_t i = 0; i < count; i++)
        {
            release_value(
                held, element_.info, first + static_cast<size_t>(i) * value_size_);
        }
    }

    void Array::clear() noexcept
    {
        if (data_ && owns_)
        {
            if (HoldsReferences())
            {
                release_values(at(0), size_);
            }

            ::WINRT_IMPL_CoTaskMemFree(data_);
        }

        data_ = nullptr;
        size_ = 0;
        owns_ = true;
    }
} // namespace py
