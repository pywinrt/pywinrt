// Making one WinRT call from the descriptors that members.cpp built.
//
// The call is made from data rather than from code written for the member: it
// fills the argument buffer the trampoline reads, queries the object for the
// interface that declares the member, calls the vtable slot with the GIL
// released, and converts the outputs back. Each value is converted by
// dispatch-convert.cpp.

// keeps <windows.h> from defining min and max as macros
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <Windows.h>

#include <Python.h>

#include "_winrt.h"
#include "array-arguments.h"
#include "array-make.h"
#include "compose.h"
#include "dispatch-convert.h"
#include "dispatch.h"
#include "errors.h"
#include "handles.h"
#include "members.h"
#include "objects.h"
#include "prelude.h"
#include "protocols.h"
#include "pybuffer.h"
#include "resolve.h"
#include "table.h"
#include "type-codes.h"

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <vector>

namespace py::interp
{
    namespace
    {
        /**
         * The kind of member @p member is, as ApiInformation is asked about it
         * and an error message names it.
         */
        member_kind kind_of(member_desc const& member) noexcept
        {
            switch (member.kind)
            {
            case table::group_kind::method:
            case table::group_kind::constructor:
                return member_kind::method;
            case table::group_kind::property:
                return member_kind::property;
            case table::group_kind::event:
                return member_kind::event;
            }

            return member_kind::method;
        }

        /**
         * The name WinRT declares @p member by, as ApiInformation is asked
         * about it and an error message names it.
         *
         * A property or an event is reached through an accessor, whose name in
         * the table is the member's own behind a prefix that ends with the
         * first underscore: get_, put_, add_ or remove_. The name is the rest
         * of that string, so it outlives the call as the accessor's does.
         */
        char const* name_of(
            member_desc const& member, overload_desc const& overload) noexcept
        {
            switch (member.kind)
            {
            case table::group_kind::method:
            case table::group_kind::constructor:
                return overload.winrt_name;
            case table::group_kind::property:
            case table::group_kind::event:
            {
                auto const separator = std::strchr(overload.winrt_name, '_');
                if (!separator)
                {
                    return overload.winrt_name;
                }

                return separator + 1;
            }
            }

            return overload.winrt_name;
        }

        /**
         * The type ApiInformation is asked about @p member on, which an error
         * message names it with.
         *
         * A class lists every member of every interface it implements, so a
         * member is asked about on its class. An interface lists only its own
         * members, and the members of the interfaces it requires are bound to
         * it too, so a member of an interface is asked about on the interface
         * that declares it.
         */
        char const* type_of(
            member_desc const& member, overload_desc const& overload) noexcept
        {
            switch (member.declaring->category)
            {
            case table::category::interface_:
            {
                if (!overload.iface_name)
                {
                    return member.type_name;
                }

                return overload.iface_name;
            }
            case table::category::enum_:
            case table::category::struct_:
            case table::category::class_:
            case table::category::delegate:
                return member.type_name;
            }

            return member.type_name;
        }

        /**
         * Names the member a call was made through, for the error path.
         */
        member_site make_site(
            member_desc const& member, overload_desc const& overload) noexcept
        {
            uint32_t flags{};

            if (member.is_static)
            {
                flags |= site_is_static;
            }

            if (member.kind == table::group_kind::constructor)
            {
                flags |= site_is_constructor;
            }

            return {
                kind_of(member),
                overload.in_count,
                type_of(member, overload),
                name_of(member, overload),
                overload.iface_name,
                flags};
        }

        /**
         * Whether @p arg of @p member refuses None, which WinRT would be given as a
         * null delegate.
         *
         * A null event handler means nothing, since there is nothing to call,
         * and neither does a null Completed or Progress handler of an async
         * operation, which can be set only once. C++/WinRT dereferences a null
         * one of either, which takes the process down: its events and the
         * operations it implements with a coroutine pass the handler to
         * make_agile_delegate().
         */
        bool refuses_none(member_desc const& member, arg_desc const& arg) noexcept
        {
            if (arg.code != table::type_code::delegate)
            {
                return false;
            }

            if (member.kind == table::group_kind::event)
            {
                return true;
            }

            return member.declaring->protocol.completed != nullptr;
        }

        /**
         * Whether @p arg refuses @p value, a Python buffer that promises never
         * to change, such as bytes, because WinRT writes into the buffer.
         *
         * A WinRT object is passed as the interface it implements, whatever
         * buffer it also exports, so only another Python object is asked.
         */
        bool refuses_read_only(arg_desc const& arg, PyObject* value)
        {
            if (!arg.fill_buffer)
            {
                return false;
            }

            if (!PyObject_CheckBuffer(value))
            {
                return false;
            }

            auto const object_type = get_object_type();
            if (!object_type)
            {
                throw python_exception();
            }

            if (PyObject_TypeCheck(value, object_type))
            {
                return false;
            }

            buffer_view const view{value, PyBUF_SIMPLE};
            if (!view)
            {
                // The conversion asks again and says why.
                PyErr_Clear();
                return false;
            }

            return view.view().readonly != 0;
        }

        /**
         * Whether @p arg refuses @p value, a WinRT object that is a Python
         * buffer that promises never to change, such as bytes, wrapped as an
         * IBuffer and handed back, because WinRT writes into the buffer.
         */
        bool refuses_wrapped_read_only(arg_desc const& arg, PyObject* value)
        {
            if (!arg.fill_buffer)
            {
                return false;
            }

            auto const object_type = get_object_type();
            if (!object_type)
            {
                throw python_exception();
            }

            if (!PyObject_TypeCheck(value, object_type))
            {
                return false;
            }

            winrt::Windows::Foundation::IUnknown object;
            winrt::copy_from_abi(object, held_abi(value));
            if (!object)
            {
                // The conversion says the object holds nothing.
                return false;
            }

            auto _gil = release_gil();
            return is_read_only_python_buffer(object);
        }
    } // namespace

    /**
     * Converts one of the values a call handed back, which is a value in
     * storage of its own or a whole array the callee allocated.
     */
    static PyObject* convert_result(
        projection& owner, arg_desc& arg, uint8_t* out) noexcept
    {
        if (arg.category == table::param_category::receive_array)
        {
            return array_take_python(
                owner, arg, *reinterpret_cast<array_out*>(out + arg.out_offset));
        }

        return convert_out(owner, arg, out + arg.out_offset);
    }

    /**
     * Releases an output that was received but never converted.
     */
    static void release_output(arg_desc& arg, uint8_t* out) noexcept
    {
        if (arg.category == table::param_category::receive_array)
        {
            release_array(arg, *reinterpret_cast<array_out*>(out + arg.out_offset));
            return;
        }

        release_value(
            table::traits_of(arg.code).resources, arg.info, out + arg.out_offset);
    }

    /**
     * Lays out the block of storage a call's outputs are received into, for
     * an overload that the build left unprepared because it receives or
     * passes by reference a struct, which is measured here instead, once.
     *
     * The structs are resolved first, which can import their packages, so
     * that the layout itself is done holding the build lock and nothing that
     * waits for another thread: two threads making the first call at once
     * would otherwise both be writing the offsets.
     */
    static bool prepare_overload(projection& owner, overload_desc& overload) noexcept
    {
        for (uint16_t i = 0; i < overload.arg_count; i++)
        {
            auto& arg = overload.args[i];
            if (!needs_storage(arg))
            {
                continue;
            }

            if (arg.category == table::param_category::receive_array)
            {
                continue;
            }

            if (arg.code != table::type_code::struct_)
            {
                continue;
            }

            if (!resolve(owner, arg.type, arg.info))
            {
                return false;
            }
        }

        auto const s = py::cpp::_winrt::get_module_state();
        if (!s)
        {
            return false;
        }

        py::cpp::_winrt::build_guard const guard{s->build_lock};

        if (overload.prepared)
        {
            return true;
        }

        return lay_out_outputs(overload);
    }

    /**
     * Lays out @p overload's outputs if nothing has yet, which is the check
     * every call makes and the work only the first one does.
     */
    static bool ensure_prepared(projection& owner, overload_desc& overload) noexcept
    {
        if (load_published(overload.prepared))
        {
            return true;
        }

        return prepare_overload(owner, overload);
    }

    /**
     * Picks the overload of @p member that takes @p nargs Python arguments.
     *
     * @returns @c nullptr with a Python error set when none does.
     */
    overload_desc* select_overload(member_desc const& member, Py_ssize_t nargs) noexcept
    {
        for (uint16_t i = 0; i < member.count; i++)
        {
            if (member.overloads[i].in_count == nargs)
            {
                return &member.overloads[i];
            }
        }

        set_invalid_arg_count_error();
        return nullptr;
    }

#ifdef Py_GIL_DISABLED
    static_assert(sizeof(SRWLOCK) == sizeof(overload_desc::factory_lock));

    /**
     * Holds overload_desc::factory_lock for a scope: shared in get_factory(),
     * so that the callers of one static or constructor do not wait for each
     * other, and exclusive in release_factories().
     *
     * An SRWLOCK rather than a PyMutex, because a PyMutex lets one caller in
     * at a time and parks the ones that find it taken, which makes a static
     * called from eight threads at once about three times slower.
     */
    class factory_guard
    {
      public:
        factory_guard(factory_guard const&) = delete;
        factory_guard& operator=(factory_guard const&) = delete;

        factory_guard(overload_desc& overload, bool exclusive) noexcept
            : lock_(reinterpret_cast<PSRWLOCK>(&overload.factory_lock)),
              exclusive_(exclusive)
        {
            if (exclusive_)
            {
                AcquireSRWLockExclusive(lock_);
            }
            else
            {
                AcquireSRWLockShared(lock_);
            }
        }

        ~factory_guard()
        {
            if (exclusive_)
            {
                ReleaseSRWLockExclusive(lock_);
            }
            else
            {
                ReleaseSRWLockShared(lock_);
            }
        }

      private:
        PSRWLOCK lock_;
        bool exclusive_;
    };
#endif

    /**
     * Keeps the agile activation factory @p factory for @p overload, unless
     * another thread kept one first, and lists the overload where
     * release_factories() finds it.
     *
     * The factory is published and listed in one step, under the cache lock
     * or, with the GIL, under the GIL, so release_factories() never finds one
     * without the other. A list that cannot grow keeps nothing, which costs
     * the next call an activation and nothing more.
     */
    static void keep_factory(overload_desc& overload, ::IUnknown* factory) noexcept
    {
        auto const s = py::cpp::_winrt::try_get_module_state();
        if (!s)
        {
            return;
        }

        py::cpp::_winrt::state_guard const guard{s->cache_lock};

        if (load_published(overload.factory))
        {
            return;
        }

        try
        {
            s->kept_factories.push_back(&overload);
        }
        catch (...)
        {
            return;
        }

        factory->AddRef();
        publish(overload.factory, static_cast<void*>(factory));
    }

    /**
     * Lets go of every activation factory get_factory() has kept, which
     * uninit_apartment() does before it uninitializes COM. The last
     * CoUninitialize() of the process unloads the DLL that implements a class,
     * and a factory kept past it points into code that is no longer mapped, so
     * calling it crashes and so does releasing it. The next call to a static
     * or a constructor asks for its factory again and keeps that one.
     *
     * The cache is emptied with the GIL held, or on a free-threaded build with
     * each overload's lock held, which is what get_factory() holds from
     * reading a factory to taking a reference to it. The factories are then
     * released without the GIL.
     *
     * @returns @c false with a Python error set when there was no memory to
     * hold them in, in which case nothing has been let go of.
     */
    bool release_factories() noexcept
    {
        auto const s = py::cpp::_winrt::try_get_module_state();
        if (!s)
        {
            return true;
        }

        std::vector<winrt::com_ptr<::IUnknown>> factories;
        std::vector<overload_desc*> kept;

        {
            py::cpp::_winrt::state_guard const guard{s->cache_lock};

            try
            {
                factories.reserve(s->kept_factories.size());
            }
            catch (...)
            {
                to_PyErr();
                return false;
            }

            kept.swap(s->kept_factories);

            for (auto const overload : kept)
            {
#ifdef Py_GIL_DISABLED
                factory_guard const lock{*overload, true};
#endif

                // Taking over the cache's reference.
                factories.emplace_back().attach(
                    static_cast<::IUnknown*>(load_published(overload->factory)));
                publish(overload->factory, static_cast<void*>(nullptr));
            }
        }

        auto _gil = release_gil();
        factories.clear();

        return true;
    }

    /**
     * Gets the activation factory a static member or a constructor is reached
     * through, keeping it when it turns out to be agile.
     *
     * A factory that is not agile belongs to the apartment that asked for it,
     * so it cannot be handed to the next caller; C++/WinRT's own factory cache
     * makes the same distinction.
     */
    static void* get_factory(type_entry const& type, overload_desc& overload)
    {
        {
            // release_factories() empties the cache and then releases what it
            // held, so the reference has to be taken before it can get in
            // between. Under the GIL, holding the GIL from the read to the
            // AddRef() does that.
#ifdef Py_GIL_DISABLED
            factory_guard const guard{overload, false};
#endif

            if (auto const cached = load_published(overload.factory))
            {
                static_cast<::IUnknown*>(cached)->AddRef();
                return cached;
            }
        }

        winrt::com_ptr<::IUnknown> factory;
        int32_t hr{};
        bool agile{};

        {
            // Activation may start a server in another process, and the
            // factory may be a proxy, which is asked through its apartment.
            auto _gil = release_gil();

            hr = winrt::impl::get_runtime_activation_factory_impl<false>(
                winrt::param::hstring{type.class_name},
                *static_cast<winrt::guid const*>(overload.iface),
                factory.put_void());

            if (hr == 0)
            {
                winrt::com_ptr<::IUnknown> agile_object;

                agile = factory->QueryInterface(
                            winrt::guid_of<winrt::impl::IAgileObject>(),
                            agile_object.put_void())
                        == 0;
            }
        }

        winrt::check_hresult(hr);

        if (agile)
        {
            keep_factory(overload, factory.get());
        }

        return factory.detach();
    }

    /**
     * The object to ask for the interface that declares @p overload, which a
     * member reached through anything but the interface the wrapper holds has
     * to be called on.
     *
     * @param inner Takes the reference to the object @p self was composed
     * over, when that is the one.
     */
    static void* member_target(
        overload_desc const& overload,
        void* self,
        winrt::com_ptr<::IUnknown>& inner) noexcept
    {
        if (overload.overridable)
        {
            // An object a Python class was composed into answers this member
            // from Python, so this is what super() reaches through: the object
            // it was composed over, which is where the implementation the
            // subclass overrode lives. An object that was not composed has no
            // inner object and answers for itself.
            inner.attach(static_cast<::IUnknown*>(composable_inner(self)));

            if (inner)
            {
                return inner.get();
            }
        }

        return self;
    }

    /**
     * The one overload of a member that takes @p in_count inputs and hands
     * back one value, which is what each of the three members of IIterator<T>
     * is and what GetAt() is.
     *
     * @returns @c nullptr when @p member is missing or is not shaped that way,
     * with no Python error set: the caller falls back rather than fails.
     */
    static overload_desc* lone_overload(member_desc* member, uint16_t in_count) noexcept
    {
        if (!member)
        {
            return nullptr;
        }

        if (member->count != 1)
        {
            return nullptr;
        }

        auto& overload = member->overloads[0];

        if (!overload.shape)
        {
            return nullptr;
        }

        if (overload.in_count != in_count)
        {
            return nullptr;
        }

        if (overload.out_count != 1)
        {
            return nullptr;
        }

        // A member on another interface would need the instance queried for
        // it, and one a Python subclass can override would have to be called
        // on the inner object. Both are the ordinary path's business.
        if (overload.iface)
        {
            return nullptr;
        }

        if (overload.overridable)
        {
            return nullptr;
        }

        if (!ensure_prepared(*member->owner, overload))
        {
            PyErr_Clear();
            return nullptr;
        }

        return &overload;
    }

    /**
     * The single output of @p overload, which lone_overload() has
     * established there is exactly one of.
     */
    static arg_desc& lone_output(overload_desc& overload) noexcept
    {
        for (uint16_t i = 0; i < overload.arg_count; i++)
        {
            if (is_output(overload.args[i]))
            {
                return overload.args[i];
            }
        }

        // out_count said there is one, so this is unreachable; handing back
        // the first argument keeps the signature a reference rather than a
        // pointer every caller would have to check.
        return overload.args[0];
    }

    /**
     * Points @p args at where in @p out the outputs of @p overload are
     * received, which is all a member that converts no argument needs doing
     * to its buffer.
     */
    static void receive_outputs(
        overload_desc& overload, uint8_t* args, uint8_t* out) noexcept
    {
        for (uint16_t i = 0; i < overload.arg_count; i++)
        {
            auto const& arg = overload.args[i];

            store_widened(
                args, arg.offset, reinterpret_cast<uintptr_t>(out + arg.out_offset));
        }
    }

    /**
     * How much storage the three calls of one step of an iteration share.
     *
     * Each of them spills a @c this and one output pointer and receives one
     * value, so the whole of a step is a few dozen bytes; a table that wanted
     * more than this is left to the ordinary path rather than given a bigger
     * buffer nothing would ever fill.
     */
    constexpr size_t step_storage = 256;

    /**
     * Calls the member that reads one element of a sequence - GetAt(), which
     * is what a subscript comes down to - with @p index as the number it
     * already is.
     *
     * CPython hands the subscript slot a Py_ssize_t and the ABI wants a
     * uint32_t, so the ordinary path allocates a Python integer for the
     * general argument conversion to take apart again. The reverse direction
     * already skips the same round trip, for the same reason and with the
     * same reasoning: this is the member a caller reading a whole sequence
     * spends its time in (raw_index() in pycollections.h).
     *
     * @param direct Whether the call was made here at all. A GetAt() the
     * table describes some other way - reached through another interface, or
     * taking something that is not a count - is left to the ordinary path.
     * @returns A new reference to the element, or @c nullptr with a Python
     * error set.
     */
    PyObject* call_indexed(
        member_desc* member, void* self, uint32_t index, bool& direct) noexcept
    {
        direct = false;

        auto* const overload = lone_overload(member, 1);

        if (!overload)
        {
            return nullptr;
        }

        auto* input = static_cast<arg_desc*>(nullptr);

        for (uint16_t i = 0; i < overload->arg_count; i++)
        {
            auto& arg = overload->args[i];

            if (arg.category != table::param_category::in)
            {
                continue;
            }

            input = &arg;
            break;
        }

        if (!input)
        {
            return nullptr;
        }

        // The index is stored as the number it is rather than converted, so
        // the table has to say the member counts the way GetAt() always does.
        if (input->code != table::type_code::uint32)
        {
            return nullptr;
        }

        if (input->by_reference)
        {
            return nullptr;
        }

        direct = true;

        auto& output = lone_output(*overload);

        auto* const instance = static_cast<::IUnknown*>(self);
        auto const vtable = *reinterpret_cast<void* const* const*>(instance);

        call_frame frame{
            overload->shape->buffer_size, overload->out_size, overload->arg_count};

        receive_outputs(*overload, frame.args, frame.out);
        store_widened(frame.args, input->offset, index);

        int32_t hr{};

        {
            auto _gil = release_gil();
            hr = overload->shape->invoke(vtable[overload->slot], instance, frame.args);
        }

        if (hr != 0)
        {
            auto const site = make_site(*member, *overload);

            try
            {
                winrt::check_hresult(hr);
            }
            catch (...)
            {
                to_PyErr(&site);
            }

            return nullptr;
        }

        return convert_result(*member->owner, output, frame.out);
    }

    /**
     * One step of an iteration: HasCurrent, Current and MoveNext made in a
     * single crossing.
     *
     * A for loop is the only place the projection makes three WinRT calls to
     * hand back one value, and two of them answer with a boolean that is
     * looked at once and thrown away. Made one at a time, each of the three
     * builds its own call frame, gives the GIL up and takes it back, and turns
     * its answer into a Python object. Made together, the three vtable entries
     * are called back to back with the GIL given up once, and only the item is
     * converted.
     *
     * @param fused Whether the step was made here at all. The three members
     * are read off the table, so a table that describes them some other way
     * than IIterator<T> always does is left to the ordinary path.
     * @returns A new reference to the item; @c nullptr with a Python error set
     * when a call failed; @c nullptr with none set when the iterator is
     * exhausted, which is what tp_iternext wants.
     */
    PyObject* call_iterator_step(type_entry& info, void* self, bool& fused) noexcept
    {
        fused = false;

        auto* const has_current = lone_overload(info.protocol.has_current, 0);
        auto* const current = lone_overload(info.protocol.current, 0);
        auto* const move_next = lone_overload(info.protocol.move_next, 0);

        if (!has_current)
        {
            return nullptr;
        }

        if (!current)
        {
            return nullptr;
        }

        if (!move_next)
        {
            return nullptr;
        }

        auto& has_current_out = lone_output(*has_current);
        auto& current_out = lone_output(*current);

        // Whether the iterator is on an item is the one answer read here
        // rather than converted, so the table has to say it is a boolean.
        if (has_current_out.code != table::type_code::boolean)
        {
            return nullptr;
        }

        // None of the three converts an argument, so none of them can
        // allocate anything that would have to be given back - which is all a
        // call_frame carries beyond the bytes themselves. One buffer for the
        // three of them is a memset and nothing else.
        size_t const has_current_size
            = has_current->shape->buffer_size + has_current->out_size;
        size_t const current_size = current->shape->buffer_size + current->out_size;
        size_t const move_next_size
            = move_next->shape->buffer_size + move_next->out_size;
        size_t const needed = has_current_size + current_size + move_next_size;

        if (needed > step_storage)
        {
            return nullptr;
        }

        fused = true;

        auto* const instance = static_cast<::IUnknown*>(self);
        auto const vtable = *reinterpret_cast<void* const* const*>(instance);

        alignas(std::max_align_t) uint8_t bytes[step_storage];
        std::memset(bytes, 0, needed);

        auto* const has_current_args = bytes;
        auto* const has_current_out_bytes
            = has_current_args + has_current->shape->buffer_size;
        auto* const current_args = bytes + has_current_size;
        auto* const current_out_bytes = current_args + current->shape->buffer_size;
        auto* const move_next_args = bytes + has_current_size + current_size;
        auto* const move_next_out_bytes
            = move_next_args + move_next->shape->buffer_size;

        receive_outputs(*has_current, has_current_args, has_current_out_bytes);
        receive_outputs(*current, current_args, current_out_bytes);
        receive_outputs(*move_next, move_next_args, move_next_out_bytes);

        bool on_item = false;
        bool took_item = false;
        member_desc* failed_member = nullptr;
        overload_desc* failed = nullptr;

        auto const step = [&]() noexcept
        {
            auto hr = has_current->shape->invoke(
                vtable[has_current->slot], instance, has_current_args);

            if (hr != 0)
            {
                failed_member = info.protocol.has_current;
                failed = has_current;
                return hr;
            }

            on_item = load<bool>(has_current_out_bytes + has_current_out.out_offset);

            if (!on_item)
            {
                return hr;
            }

            hr = current->shape->invoke(vtable[current->slot], instance, current_args);

            if (hr != 0)
            {
                failed_member = info.protocol.current;
                failed = current;
                return hr;
            }

            took_item = true;

            hr = move_next->shape->invoke(
                vtable[move_next->slot], instance, move_next_args);

            if (hr != 0)
            {
                failed_member = info.protocol.move_next;
                failed = move_next;
            }

            return hr;
        };

        int32_t hr{};

        {
            auto _gil = release_gil();
            hr = step();
        }

        if (hr != 0)
        {
            // An item handed over before a later call failed is owned here
            // and nothing is going to convert it.
            if (took_item)
            {
                release_output(current_out, current_out_bytes);
            }

            auto const site = make_site(*failed_member, *failed);

            try
            {
                winrt::check_hresult(hr);
            }
            catch (...)
            {
                to_PyErr(&site);
            }

            return nullptr;
        }

        if (!on_item)
        {
            return nullptr;
        }

        return convert_result(
            *info.protocol.current->owner, current_out, current_out_bytes);
    }

    /**
     * Calls @p member with @p args, on @p self for an instance member or on the
     * activation factory for a static or a constructor.
     *
     * @param self The ABI pointer the instance wrapper holds, or @c nullptr.
     * @param compose The object a Python subclass is being composed into, when
     * @p member is the constructor that does it, and @c nullptr otherwise.
     * @returns A new reference to the result - @c None, one value, or a tuple
     * of the outputs in declaration order - or @c nullptr with a Python error
     * set.
     */
    PyObject* call_member(
        member_desc const& member,
        overload_desc& overload,
        void* self,
        PyObject* const* args,
        Py_ssize_t /*nargs*/,
        composing* compose) noexcept
    {
        auto const shape = overload.shape;

        if (!shape)
        {
            if (member.declaring->parameterized)
            {
                PyErr_Format(
                    PyExc_TypeError,
                    "'%s' is a member of '%s', which has no type arguments, so there "
                    "is nothing to call it on",
                    overload.winrt_name,
                    member.type_name);
                return nullptr;
            }

            // The projection was generated against a shape census that has no
            // trampoline for this call, which only a third-party projection
            // can be: the census is taken over everything this tree projects.
            PyErr_Format(
                PyExc_NotImplementedError,
                "'%s' of '%s' has a signature this winrt-runtime has no trampoline for",
                overload.winrt_name,
                member.type_name);
            return nullptr;
        }

        if (!ensure_prepared(*member.owner, overload))
        {
            return nullptr;
        }

        if (overload.role == table::member_role::close)
        {
            if (!may_close(self))
            {
                return nullptr;
            }
        }

        winrt::com_ptr<::IUnknown> queried;
        winrt::com_ptr<::IUnknown> composed_over;

        try
        {
            // What is asked for the interface that declares the member, which
            // is done without the GIL along with the call.
            ::IUnknown* asked{};

            if (member.is_static || member.kind == table::group_kind::constructor)
            {
                queried.attach(
                    static_cast<::IUnknown*>(get_factory(*member.declaring, overload)));
            }
            else if (overload.iface)
            {
                asked = static_cast<::IUnknown*>(
                    member_target(overload, self, composed_over));
            }

            call_frame frame{shape->buffer_size, overload.out_size, overload.arg_count};

            Py_ssize_t next_arg = 0;

            for (uint16_t i = 0; i < overload.arg_count; i++)
            {
                auto& arg = overload.args[i];
                if (arg.category == table::param_category::in)
                {
                    if (arg.is_implicit)
                    {
                        // The outer object a Python subclass is composed into,
                        // which an exact type does not have.
                        store_widened(
                            frame.args,
                            arg.offset,
                            reinterpret_cast<uintptr_t>(
                                compose ? compose->outer : nullptr));
                        continue;
                    }

                    if (Py_IsNone(args[next_arg]))
                    {
                        if (refuses_none(member, arg))
                        {
                            PyErr_Format(
                                PyExc_TypeError,
                                "'%U' of '%s' takes a callable, not None",
                                member.py_name,
                                member.type_name);
                            throw python_exception();
                        }
                    }

                    if (refuses_read_only(arg, args[next_arg]))
                    {
                        // In the words CPython's own readinto() refuses one in.
                        PyErr_Format(
                            PyExc_TypeError,
                            "%U() argument %zd must be read-write bytes-like object, "
                            "not %s",
                            member.py_name,
                            next_arg + 1,
                            Py_TYPE(args[next_arg])->tp_name);
                        throw python_exception();
                    }

                    if (refuses_wrapped_read_only(arg, args[next_arg]))
                    {
                        PyErr_Format(
                            PyExc_TypeError,
                            "%U() argument %zd must be read-write bytes-like object, "
                            "not a read-only Python buffer wrapped as an IBuffer",
                            member.py_name,
                            next_arg + 1);
                        throw python_exception();
                    }

                    convert_in(*member.owner, arg, args[next_arg++], frame);
                    continue;
                }

                if (arg.category == table::param_category::out)
                {
                    store_widened(
                        frame.args,
                        arg.offset,
                        reinterpret_cast<uintptr_t>(frame.out + arg.out_offset));
                    continue;
                }

                if (arg.category == table::param_category::receive_array)
                {
                    point_at_array_output(
                        arg,
                        *reinterpret_cast<array_out*>(frame.out + arg.out_offset),
                        frame.args);
                    continue;
                }

                // A passed or a lent array: the callee reads, and for a lent
                // one writes, the memory the Python object exports, so it is
                // borrowed for as long as the call lasts rather than copied.
                auto* const view = frame.borrow();

                if (!view)
                {
                    throw python_exception();
                }

                if (!borrow_array_argument(
                        *member.owner, arg, args[next_arg++], view, frame.args))
                {
                    throw python_exception();
                }
            }

            int32_t hr{};
            auto available = true;

            {
                auto _gil = release_gil();

                // Asking is what turns a call on an object that does not
                // implement the interface into a Python exception instead of a
                // call through a null vtable.
                if (asked)
                {
                    available = asked->QueryInterface(
                                    *static_cast<winrt::guid const*>(overload.iface),
                                    queried.put_void())
                                == 0;
                }

                if (available)
                {
                    auto const instance
                        = queried ? queried.get() : static_cast<::IUnknown*>(self);
                    auto const vtable
                        = *reinterpret_cast<void* const* const*>(instance);

                    hr = shape->invoke(vtable[overload.slot], instance, frame.args);
                }
            }

            // A factory that is not agile is not kept, so this is the last
            // reference to it, and it may be a proxy, whose release is a call
            // of its own that may replace the error info the failed call left
            // on the thread. So it is let go of once that has been read, and
            // without the GIL, since a call into a proxy may wait for it.
            auto const release_queried = [&queried]() noexcept
            {
                if (queried)
                {
                    auto _gil = release_gil();
                    queried = nullptr;
                }
            };

            if (!available)
            {
                throw_member_not_available(
                    kind_of(member),
                    type_of(member, overload),
                    name_of(member, overload),
                    overload.iface_name,
                    overload.in_count);
            }

            if (hr != 0)
            {
                auto const site = make_site(member, overload);

                try
                {
                    winrt::check_hresult(hr);
                }
                catch (...)
                {
                    to_PyErr(&site);
                    release_queried();
                    return nullptr;
                }
            }

            release_queried();

            if (overload.out_count == 0)
            {
                Py_RETURN_NONE;
            }

            // The return value comes first and the declared outputs follow in
            // order, which is what the stubs say - the metadata puts the
            // return value last, so this is the one place the two orders
            // differ.
            pyobj_handle result{};

            if (overload.out_count != 1)
            {
                result.attach(PyTuple_New(overload.out_count));

                if (!result)
                {
                    for (uint16_t i = 0; i < overload.arg_count; i++)
                    {
                        auto& arg = overload.args[i];
                        if (is_output(arg))
                        {
                            release_output(arg, frame.out);
                        }
                    }

                    return nullptr;
                }
            }

            Py_ssize_t next_out = 0;

            if (overload.out_count != 1)
            {
                // Where the declared outputs start, which is after the return
                // value when there is one.
                for (uint16_t i = 0; i < overload.arg_count; i++)
                {
                    auto const& arg = overload.args[i];

                    if (is_output(arg) && arg.is_return)
                    {
                        next_out = 1;
                        break;
                    }
                }
            }

            for (uint16_t i = 0; i < overload.arg_count; i++)
            {
                auto& arg = overload.args[i];
                if (!is_output(arg))
                {
                    continue;
                }

                if (arg.is_implicit)
                {
                    // The non-delegating inner object a composable factory
                    // hands back, which only a Python subclass keeps.
                    auto const inner = load<void*>(frame.out + arg.out_offset);

                    if (compose)
                    {
                        compose->inner = inner;
                    }
                    else if (inner)
                    {
                        static_cast<::IUnknown*>(inner)->Release();
                    }

                    continue;
                }

                pyobj_handle value{convert_result(*member.owner, arg, frame.out)};
                if (!value)
                {
                    // Whatever has not been converted yet is still owned here.
                    for (uint16_t j = i + 1; j < overload.arg_count; j++)
                    {
                        auto& rest = overload.args[j];
                        if (is_output(rest))
                        {
                            release_output(rest, frame.out);
                        }
                    }

                    return nullptr;
                }

                if (overload.out_count == 1)
                {
                    return value.detach();
                }

                PyTuple_SET_ITEM(
                    result.get(), arg.is_return ? 0 : next_out++, value.detach());
            }

            return result.detach();
        }
        catch (...)
        {
            auto const site = make_site(member, overload);
            to_PyErr(&site);
            return nullptr;
        }
    }
} // namespace py::interp
