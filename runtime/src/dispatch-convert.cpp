// Converting the values of a call between Python and the ABI.
//
// dispatch-convert.h says which conversion does what. This file is the switch
// over the type code that picks one for each value.

// keeps <windows.h> from defining min and max as macros
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <Windows.h>

#include <Python.h>

#include "convert.h"
#include "delegates.h"
#include "dispatch-convert.h"
#include "dispatch.h"
#include "errors.h"
#include "generics.h"
#include "handles.h"
#include "objects.h"
#include "prelude.h"
#include "resolve.h"
#include "structs.h"
#include "table.h"
#include "type-codes.h"

#include <cstdint>
#include <cstring>
#include <memory>

namespace py::interp
{
    namespace
    {
        template<typename T>
        void store(uint8_t* buffer, uint16_t offset, T value) noexcept
        {
            std::memcpy(buffer + offset, &value, sizeof(value));
        }

        uintptr_t widen(int32_t value) noexcept
        {
            return static_cast<uintptr_t>(static_cast<intptr_t>(value));
        }

        template<typename T>
        void put(void* storage, T value) noexcept
        {
            std::memcpy(storage, &value, sizeof(value));
        }

        /**
         * Sets a NotImplementedError naming @p code, a type code that has no
         * conversion.
         */
        void set_no_conversion_error(table::type_code code) noexcept
        {
            PyErr_Format(
                PyExc_NotImplementedError,
                "no conversion for type code %d",
                static_cast<int>(code));
        }

        /**
         * The integer behind a value whose Python type is built by calling it
         * with one: an enum member's number, an HRESULT, an event token.
         */
        PyObject* integer_of(table::type_code code, void const* storage) noexcept
        {
            switch (code)
            {
            case table::type_code::enum_u32:
                return convert(load<uint32_t>(storage));
            case table::type_code::event_token:
                return convert(load<int64_t>(storage));
            // hresult and enum32 are signed 32 bit integers. No other code is
            // asked for, and one that is reads the same way.
            case table::type_code::hresult:
            case table::type_code::enum32:
            case table::type_code::void_:
            case table::type_code::boolean:
            case table::type_code::int8:
            case table::type_code::uint8:
            case table::type_code::int16:
            case table::type_code::uint16:
            case table::type_code::int32:
            case table::type_code::uint32:
            case table::type_code::int64:
            case table::type_code::uint64:
            case table::type_code::single:
            case table::type_code::double_:
            case table::type_code::char16:
            case table::type_code::string:
            case table::type_code::guid:
            case table::type_code::object:
            case table::type_code::datetime:
            case table::type_code::timespan:
            case table::type_code::struct_:
            case table::type_code::interface_:
            case table::type_code::class_:
            case table::type_code::delegate:
            case table::type_code::generic:
            case table::type_code::reference:
                return convert(load<int32_t>(storage));
            }

            table::unknown_type_code();
        }
    } // namespace

    call_frame::call_frame(size_t args_size, size_t out_size, size_t arg_count)
    {
        if (args_size + out_size > inline_storage)
        {
            storage = std::make_unique<uint8_t[]>(args_size + out_size);
            args = storage.get();
        }
        else
        {
            args = inline_bytes;
        }

        std::memset(args, 0, args_size + out_size);
        out = args + args_size;

        if (arg_count > inline_cleanup)
        {
            overflow.resize(arg_count);
            cleanup = overflow.data();
        }
        else
        {
            cleanup = inline_entries;
        }
    }

    call_frame::~call_frame()
    {
        for (size_t i = 0; i < buffer_count; i++)
        {
            PyBuffer_Release(&buffers[i]);
        }

        for (size_t i = 0; i < cleanup_count; i++)
        {
            auto const& entry = cleanup[i];

            switch (entry.what)
            {
            case cleanup_entry::kind::string:
                release_string(entry.value);
                break;
            case cleanup_entry::kind::interface_:
                static_cast<::IUnknown*>(entry.value)->Release();
                break;
            case cleanup_entry::kind::struct_:
                release_struct(*entry.info, entry.value);
                break;
            }
        }
    }

    /**
     * A Py_buffer to borrow an array argument into, released when the
     * call is over.
     *
     * @returns @c nullptr with a Python error set when the member
     * passes more arrays than a frame holds.
     */
    Py_buffer* call_frame::borrow() noexcept
    {
        if (buffer_count == max_buffers)
        {
            PyErr_SetString(
                PyExc_NotImplementedError,
                "the member passes more arrays than one call can borrow");
            return nullptr;
        }

        return &buffers[buffer_count++];
    }

    /**
     * Where the value of an input argument goes.
     *
     * Ordinarily that is the argument's own slot in the buffer the trampoline
     * reads. When the ABI wants a pointer instead, the value goes in the block
     * the frame lays out beside the arguments - the same one the outputs are
     * received into, which is the only scratch a call has - and the slot gets
     * its address, which this fills in.
     */
    static uint8_t* in_storage(arg_desc const& arg, call_frame& frame) noexcept
    {
        if (!arg.by_reference)
        {
            return frame.args + arg.offset;
        }

        auto const storage = frame.out + arg.out_offset;
        store_widened(frame.args, arg.offset, reinterpret_cast<uintptr_t>(storage));

        return storage;
    }

    /**
     * Converts one Python value into the argument buffer.
     *
     * @throws python_exception on a conversion failure.
     */
    void convert_in(
        projection& owner, arg_desc& arg, PyObject* value, call_frame& frame)
    {
        switch (arg.code)
        {
        case table::type_code::boolean:
            store_widened(frame.args, arg.offset, convert_to<bool>(value) ? 1 : 0);
            return;
        case table::type_code::int8:
            store_widened(frame.args, arg.offset, widen(convert_to<int8_t>(value)));
            return;
        case table::type_code::uint8:
            store_widened(frame.args, arg.offset, convert_to<uint8_t>(value));
            return;
        case table::type_code::int16:
            store_widened(frame.args, arg.offset, widen(convert_to<int16_t>(value)));
            return;
        case table::type_code::uint16:
            store_widened(frame.args, arg.offset, convert_to<uint16_t>(value));
            return;
        case table::type_code::char16:
            store_widened(frame.args, arg.offset, convert_to<char16_t>(value));
            return;
        case table::type_code::int32:
        case table::type_code::hresult:
            store_widened(frame.args, arg.offset, widen(convert_to<int32_t>(value)));
            return;
        case table::type_code::uint32:
            store_widened(frame.args, arg.offset, convert_to<uint32_t>(value));
            return;
        case table::type_code::int64:
            store<int64_t>(frame.args, arg.offset, convert_to<int64_t>(value));
            return;
        case table::type_code::uint64:
            store<int64_t>(
                frame.args,
                arg.offset,
                static_cast<int64_t>(convert_to<uint64_t>(value)));
            return;
        case table::type_code::single:
            store<float>(frame.args, arg.offset, convert_to<float>(value));
            return;
        case table::type_code::double_:
            store<double>(frame.args, arg.offset, convert_to<double>(value));
            return;
        case table::type_code::datetime:
            store<int64_t>(
                frame.args,
                arg.offset,
                convert_to<winrt::Windows::Foundation::DateTime>(value)
                    .time_since_epoch()
                    .count());
            return;
        case table::type_code::timespan:
            store<int64_t>(
                frame.args,
                arg.offset,
                convert_to<winrt::Windows::Foundation::TimeSpan>(value).count());
            return;
        case table::type_code::event_token:
            store<int64_t>(frame.args, arg.offset, convert_to<int64_t>(value));
            return;
        case table::type_code::guid:
        {
            auto const value_guid = convert_to<winrt::guid>(value);
            std::memcpy(in_storage(arg, frame), &value_guid, sizeof(value_guid));
            return;
        }
        case table::type_code::enum32:
            store_widened(frame.args, arg.offset, widen(convert_to<int32_t>(value)));
            return;
        case table::type_code::enum_u32:
            store_widened(frame.args, arg.offset, convert_to<uint32_t>(value));
            return;
        case table::type_code::string:
        {
            // The callee only borrows the HSTRING for the length of the call,
            // but it still has to be a real one: a string reference needs the
            // characters to stay put, and a Python string has no wchar_t buffer
            // that does.
            auto text = convert_to<winrt::hstring>(value);
            auto const abi = winrt::detach_abi(text);
            if (abi)
            {
                frame.add(cleanup_entry::kind::string, abi, nullptr);
            }

            store_widened(frame.args, arg.offset, reinterpret_cast<uintptr_t>(abi));
            return;
        }
        case table::type_code::object:
        {
            auto const abi = unwrap_abi(value, nullptr);
            if (abi)
            {
                frame.add(cleanup_entry::kind::interface_, abi, nullptr);
            }

            store_widened(frame.args, arg.offset, reinterpret_cast<uintptr_t>(abi));
            return;
        }
        case table::type_code::interface_:
        case table::type_code::class_:
        case table::type_code::generic:
        {
            auto const info = resolve(owner, arg.type, arg.info);
            if (!info)
            {
                throw python_exception();
            }

            if (!info->guid)
            {
                PyErr_Format(
                    PyExc_NotImplementedError,
                    "no interface is known for '%s'",
                    info->winrt_name);
                throw python_exception();
            }

            auto const abi = unwrap_abi(value, info->guid, info, arg.fill_buffer);
            if (abi)
            {
                frame.add(cleanup_entry::kind::interface_, abi, nullptr);
            }

            store_widened(frame.args, arg.offset, reinterpret_cast<uintptr_t>(abi));
            return;
        }
        case table::type_code::reference:
        {
            auto const info = resolve(owner, arg.type, arg.info);
            if (!info)
            {
                throw python_exception();
            }

            auto const abi = reference_from_python(*info, value);
            if (abi)
            {
                frame.add(cleanup_entry::kind::interface_, abi, nullptr);
            }

            store_widened(frame.args, arg.offset, reinterpret_cast<uintptr_t>(abi));
            return;
        }
        case table::type_code::struct_:
        {
            auto const info = resolve(owner, arg.type, arg.info);
            if (!info)
            {
                throw python_exception();
            }

            auto const borrowed = Py_IS_TYPE(value, info->py_type.get());
            auto const storage = in_storage(arg, frame);

            struct_from_python(*info, value, storage);

            if (info->owns_resources && !borrowed)
            {
                // Built from a tuple, so the strings in it were created here.
                frame.add(cleanup_entry::kind::struct_, storage, info);
            }

            return;
        }
        case table::type_code::delegate:
        {
            void* abi{};

            if (!Py_IsNone(value))
            {
                auto const info = resolve(owner, arg.type, arg.info);
                if (!info)
                {
                    throw python_exception();
                }

                // One that came out of WinRT goes back as itself rather than
                // as a Python callable wrapped in a second delegate.
                abi = Py_IS_TYPE(value, info->py_type.get())
                          ? unwrap_abi(value, info->guid)
                          : make_delegate(*info, value);

                if (!abi)
                {
                    throw python_exception();
                }

                frame.add(cleanup_entry::kind::interface_, abi, nullptr);
            }

            store_widened(frame.args, arg.offset, reinterpret_cast<uintptr_t>(abi));
            return;
        }
        case table::type_code::void_:
            set_no_conversion_error(arg.code);
            throw python_exception();
        }

        table::unknown_type_code();
    }

    /**
     * Converts one value of @p arg's type from the ABI to Python, taking
     * ownership of whatever the ABI handed over.
     */
    PyObject* convert_out(projection& owner, arg_desc& arg, void* storage) noexcept
    {
        try
        {
            switch (arg.code)
            {
            case table::type_code::boolean:
                return convert(load<bool>(storage));
            case table::type_code::int8:
                return convert(load<int8_t>(storage));
            case table::type_code::uint8:
                return convert(load<uint8_t>(storage));
            case table::type_code::int16:
                return convert(load<int16_t>(storage));
            case table::type_code::uint16:
                return convert(load<uint16_t>(storage));
            case table::type_code::char16:
                return convert(load<char16_t>(storage));
            case table::type_code::int32:
                return convert(load<int32_t>(storage));
            case table::type_code::uint32:
                return convert(load<uint32_t>(storage));
            case table::type_code::int64:
                return convert(load<int64_t>(storage));
            case table::type_code::uint64:
                return convert(load<uint64_t>(storage));
            case table::type_code::single:
                return convert(load<float>(storage));
            case table::type_code::double_:
                return convert(load<double>(storage));
            case table::type_code::datetime:
                return convert(
                    winrt::Windows::Foundation::DateTime{
                        winrt::Windows::Foundation::TimeSpan{load<int64_t>(storage)}});
            case table::type_code::timespan:
                return convert(
                    winrt::Windows::Foundation::TimeSpan{load<int64_t>(storage)});
            case table::type_code::guid:
                return convert(load<winrt::guid>(storage));
            case table::type_code::string:
            {
                winrt::hstring text;
                winrt::attach_abi(text, load<void*>(storage));
                return convert(text);
            }
            case table::type_code::object:
            {
                winrt::Windows::Foundation::IInspectable value;
                winrt::attach_abi(value, load<void*>(storage));
                return convert(value);
            }
            case table::type_code::enum32:
            case table::type_code::enum_u32:
            case table::type_code::hresult:
            case table::type_code::event_token:
            {
                // Four codes whose ABI is an integer and whose Python value is
                // an instance of the type the record names: an enum member, an
                // HRESULT, an event token. The type is called with the integer,
                // which is what makes a member of the enum and what a subclass
                // of int is built from, except for an event token, whose type
                // cannot be called because only WinRT issues one, so int's own
                // constructor makes it.
                auto const info = resolve(owner, arg.type, arg.info);
                if (!info)
                {
                    return nullptr;
                }

                pyobj_handle value{integer_of(arg.code, storage)};
                if (!value)
                {
                    return nullptr;
                }

                if (arg.code == table::type_code::event_token)
                {
                    pyobj_handle token_args{PyTuple_Pack(1, value.get())};
                    if (!token_args)
                    {
                        return nullptr;
                    }

                    return PyLong_Type.tp_new(
                        info->py_type.get(), token_args.get(), nullptr);
                }

                return PyObject_CallOneArg(
                    reinterpret_cast<PyObject*>(info->py_type.get()), value.get());
            }
            case table::type_code::interface_:
            case table::type_code::class_:
            case table::type_code::delegate:
            case table::type_code::generic:
            {
                auto const abi = load<void*>(storage);
                if (!abi)
                {
                    Py_RETURN_NONE;
                }

                auto const info = resolve(owner, arg.type, arg.info);
                if (!info)
                {
                    static_cast<::IUnknown*>(abi)->Release();
                    return nullptr;
                }

                if (!info->py_type)
                {
                    static_cast<::IUnknown*>(abi)->Release();
                    PyErr_Format(
                        PyExc_NotImplementedError,
                        "'%s' has no Python type yet",
                        info->winrt_name);
                    return nullptr;
                }

                if (arg.query_interface)
                {
                    return wrap_activated_abi(info->py_type.get(), info->guid, abi);
                }

                return wrap_abi(info->py_type.get(), abi);
            }
            case table::type_code::reference:
            {
                auto const info = resolve(owner, arg.type, arg.info);
                if (!info)
                {
                    auto const abi = load<void*>(storage);
                    if (!abi)
                    {
                        return nullptr;
                    }

                    static_cast<::IUnknown*>(abi)->Release();
                    return nullptr;
                }

                return reference_to_python(*info, load<void*>(storage));
            }
            case table::type_code::struct_:
            {
                auto const info = resolve(owner, arg.type, arg.info);
                if (!info)
                {
                    return nullptr;
                }

                // The call handed the value over, so the wrapper takes what
                // is in it rather than duplicating it and releasing the
                // original.
                return struct_take_python(*info, storage);
            }
            case table::type_code::void_:
                set_no_conversion_error(arg.code);
                return nullptr;
            }

            table::unknown_type_code();
        }
        catch (...)
        {
            to_PyErr();
            return nullptr;
        }
    }

    /**
     * Whether a copy of a value of @p code is more than a copy of its bytes: a
     * string has to be duplicated and an interface pointer referenced. A
     * struct's @p info says whether any of its fields is either, and a struct
     * whose type is not resolved yet holds nothing. @p info is read only for a
     * struct, since it is the cache of a resolved type that another thread
     * may publish.
     */
    bool owns_resources(table::type_code code, type_entry* const& info) noexcept
    {
        switch (table::traits_of(code).resources)
        {
        case table::resources::none:
            return false;
        case table::resources::string:
        case table::resources::interface_:
            return true;
        case table::resources::struct_:
        {
            auto const entry = load_published(info);
            if (!entry)
            {
                return false;
            }

            return entry->owns_resources;
        }
        }

        return false;
    }

    /**
     * Releases the string or interface pointer a value holds, or what the
     * fields of a struct of @p info's type hold, and leaves it null. What the
     * value holds is what the row of its code says, which the caller reads
     * once rather than per value. @p info is read only for a struct, since
     * it is the cache of a resolved type that another thread may publish.
     *
     * This is what a failure part way through the outputs leaves behind, what
     * an element of a WinRT array is when the array goes away, and what each
     * field of a struct is when the struct does.
     */
    void release_value(
        table::resources held, type_entry* const& info, void* storage) noexcept
    {
        switch (held)
        {
        case table::resources::none:
            return;
        case table::resources::string:
            release_string(load<void*>(storage));
            put<void*>(storage, nullptr);
            return;
        case table::resources::interface_:
        {
            auto const abi = load<void*>(storage);
            if (!abi)
            {
                return;
            }

            static_cast<::IUnknown*>(abi)->Release();
            put<void*>(storage, nullptr);
            return;
        }
        case table::resources::struct_:
        {
            auto const entry = load_published(info);
            if (!entry)
            {
                return;
            }

            release_struct(*entry, storage);
            return;
        }
        }
    }

    /**
     * Duplicates the string and adds a reference to the interface pointer a
     * value holds, or does so for the fields of a struct of @p info's type,
     * once the value has been copied byte for byte.
     *
     * A failure leaves the value holding nothing to release: what was
     * duplicated is released and the value is zeroed, since what it held
     * until then still belongs to the value it was copied from.
     *
     * @throws what duplicating a string throws.
     */
    void copy_value_resources(
        table::resources held, type_entry* const& info, void* storage)
    {
        switch (held)
        {
        case table::resources::none:
            return;
        case table::resources::string:
        {
            // Emptied first, so that a failure to duplicate leaves nothing
            // of the source behind.
            auto const source = load<void*>(storage);
            put<void*>(storage, nullptr);
            put<void*>(storage, duplicate_string(source));
            return;
        }
        case table::resources::interface_:
        {
            auto const abi = load<void*>(storage);
            if (!abi)
            {
                return;
            }

            static_cast<::IUnknown*>(abi)->AddRef();
            return;
        }
        case table::resources::struct_:
        {
            auto const entry = load_published(info);
            if (!entry)
            {
                return;
            }

            copy_struct_resources(*entry, storage);
            return;
        }
        }
    }

    /**
     * Converts one value of @p arg's type from the ABI to Python without
     * taking what the ABI holds.
     *
     * This is the other direction of a call: an argument WinRT passed in to a
     * Python implementation belongs to the caller for the length of the call,
     * so a reference has to be added rather than moved. Everything after that
     * is convert_out()'s conversion, except that a string or a struct is
     * copied rather than taken.
     */
    PyObject* convert_borrowed(projection& owner, arg_desc& arg, void* storage) noexcept
    {
        switch (arg.code)
        {
        case table::type_code::string:
        {
            winrt::hstring text;
            winrt::attach_abi(text, load<void*>(storage));
            auto const result = convert(text);
            winrt::detach_abi(text);

            return result;
        }
        case table::type_code::object:
        case table::type_code::interface_:
        case table::type_code::class_:
        case table::type_code::delegate:
        case table::type_code::generic:
        case table::type_code::reference:
        {
            auto const abi = load<void*>(storage);
            if (abi)
            {
                static_cast<::IUnknown*>(abi)->AddRef();
            }

            return convert_out(owner, arg, storage);
        }
        case table::type_code::struct_:
        {
            auto const info = resolve(owner, arg.type, arg.info);
            if (!info)
            {
                return nullptr;
            }

            return struct_to_python(*info, storage);
        }
        case table::type_code::void_:
        case table::type_code::boolean:
        case table::type_code::int8:
        case table::type_code::uint8:
        case table::type_code::int16:
        case table::type_code::uint16:
        case table::type_code::int32:
        case table::type_code::uint32:
        case table::type_code::int64:
        case table::type_code::uint64:
        case table::type_code::single:
        case table::type_code::double_:
        case table::type_code::char16:
        case table::type_code::guid:
        case table::type_code::hresult:
        case table::type_code::event_token:
        case table::type_code::datetime:
        case table::type_code::timespan:
        case table::type_code::enum32:
        case table::type_code::enum_u32:
            return convert_out(owner, arg, storage);
        }

        table::unknown_type_code();
    }

    /**
     * Converts @p value and stores it where an output pointer points.
     *
     * Unlike convert_in(), which fills a register slot, this writes the width
     * the type code says, because what it writes to is a @c T* the caller
     * handed over. Whatever it stores belongs to that caller afterwards: a
     * string and an interface pointer each go over with a reference.
     *
     * @p type and @p cache are what an arg_desc or a field_desc says the type
     * of the value is, and a type this resolves is published into @p cache.
     *
     * @throws python_exception on a conversion failure.
     */
    void convert_to_abi(
        projection& owner,
        table::type_code code,
        uint32_t type,
        type_entry*& cache,
        PyObject* value,
        void* storage)
    {
        switch (code)
        {
        case table::type_code::boolean:
            put<bool>(storage, convert_to<bool>(value));
            return;
        case table::type_code::int8:
            put<int8_t>(storage, convert_to<int8_t>(value));
            return;
        case table::type_code::uint8:
            put<uint8_t>(storage, convert_to<uint8_t>(value));
            return;
        case table::type_code::int16:
            put<int16_t>(storage, convert_to<int16_t>(value));
            return;
        case table::type_code::uint16:
            put<uint16_t>(storage, convert_to<uint16_t>(value));
            return;
        case table::type_code::char16:
            put<char16_t>(storage, convert_to<char16_t>(value));
            return;
        case table::type_code::int32:
        case table::type_code::hresult:
        case table::type_code::enum32:
            put<int32_t>(storage, convert_to<int32_t>(value));
            return;
        case table::type_code::uint32:
        case table::type_code::enum_u32:
            put<uint32_t>(storage, convert_to<uint32_t>(value));
            return;
        case table::type_code::int64:
            put<int64_t>(storage, convert_to<int64_t>(value));
            return;
        case table::type_code::uint64:
            put<uint64_t>(storage, convert_to<uint64_t>(value));
            return;
        case table::type_code::single:
            put<float>(storage, convert_to<float>(value));
            return;
        case table::type_code::double_:
            put<double>(storage, convert_to<double>(value));
            return;
        case table::type_code::datetime:
            put<int64_t>(
                storage,
                convert_to<winrt::Windows::Foundation::DateTime>(value)
                    .time_since_epoch()
                    .count());
            return;
        case table::type_code::timespan:
            put<int64_t>(
                storage,
                convert_to<winrt::Windows::Foundation::TimeSpan>(value).count());
            return;
        case table::type_code::event_token:
            put<int64_t>(storage, convert_to<int64_t>(value));
            return;
        case table::type_code::guid:
            put<winrt::guid>(storage, convert_to<winrt::guid>(value));
            return;
        case table::type_code::string:
        {
            auto text = convert_to<winrt::hstring>(value);
            put<void*>(storage, winrt::detach_abi(text));
            return;
        }
        case table::type_code::object:
            put<void*>(storage, unwrap_abi(value, nullptr));
            return;
        case table::type_code::interface_:
        case table::type_code::class_:
        case table::type_code::generic:
        {
            auto const info = resolve(owner, type, cache);
            if (!info)
            {
                throw python_exception();
            }

            if (!info->guid)
            {
                PyErr_Format(
                    PyExc_NotImplementedError,
                    "no interface is known for '%s'",
                    info->winrt_name);
                throw python_exception();
            }

            put<void*>(storage, unwrap_abi(value, info->guid, info));
            return;
        }
        case table::type_code::reference:
        {
            auto const info = resolve(owner, type, cache);
            if (!info)
            {
                throw python_exception();
            }

            put<void*>(storage, reference_from_python(*info, value));
            return;
        }
        case table::type_code::delegate:
        {
            if (Py_IsNone(value))
            {
                put<void*>(storage, nullptr);
                return;
            }

            auto const info = resolve(owner, type, cache);
            if (!info)
            {
                throw python_exception();
            }

            auto const abi = Py_IS_TYPE(value, info->py_type.get())
                                 ? unwrap_abi(value, info->guid)
                                 : make_delegate(*info, value);

            if (!abi)
            {
                throw python_exception();
            }

            put<void*>(storage, abi);
            return;
        }
        case table::type_code::struct_:
        {
            auto const info = resolve(owner, type, cache);
            if (!info)
            {
                throw python_exception();
            }

            // A wrapper is copied out of rather than emptied, because the
            // Python object it belongs to goes on holding what is in it, so
            // the strings and interface pointers of the copy are its own. One
            // built from a tuple already owns what store_field() put in it.
            auto const borrowed = Py_IS_TYPE(value, info->py_type.get());

            struct_from_python(*info, value, storage);

            if (info->owns_resources && borrowed)
            {
                copy_struct_resources(*info, storage);
            }

            return;
        }
        case table::type_code::void_:
            set_no_conversion_error(code);
            throw python_exception();
        }

        table::unknown_type_code();
    }
} // namespace py::interp
