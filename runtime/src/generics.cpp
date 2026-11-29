// The parameterized interfaces, closed over the types a namespace uses them
// with.
//
// A generic instance is built from a table record like any other type, so most
// of this file is the two things that make one different: it derives from the
// Python type its definition is bound to, which is where the collection
// protocol mixins live, and it is built once per instance rather than once per
// package, because two namespaces that both pass an IVector<String> have to
// agree about what one is.
//
// IReference<T> is at the bottom, and is the one parameterized interface with
// no Python type at all: a value of it is either the value it holds or None.

#include <Python.h>

#include "_winrt.h"
#include "convert.h"
#include "errors.h"
#include "generics.h"
#include "handles.h"
#include "interp.h"
#include "metaclass.h"
#include "members.h"
#include "prelude.h"
#include "protocols.h"
#include "table.h"
#include "types.h"
#include "wrappers.h"

#include <cstdint>
#include <string_view>
#include <utility>
#include <vector>

namespace py::interp
{
    namespace
    {
        /**
         * The type that has already been built for this instance, or
         * @c nullptr.
         *
         * The key is the WinRT signature, which is what the IID is hashed from
         * and so names the instance and nothing else. Every package that passes
         * an IVector<String> carries a record for it, and they all have to come
         * out as the same Python type: an instance is not bound to a module, so
         * nothing else would make two of them equal.
         */
        PyTypeObject* find_instance_type(std::string_view signature) noexcept
        {
            auto const s = py::cpp::_winrt::try_get_module_state();
            if (!s)
            {
                return nullptr;
            }

            py::cpp::_winrt::state_guard guard{s->cache_lock};
            auto const found = s->generic_types.find(signature);

            return found == s->generic_types.end() ? nullptr : found->second;
        }

        /**
         * Records @p type as the Python type of the instance @p signature
         * names, and @p entry as what it was built from, unless a type was
         * recorded for the instance first. Either both are recorded or
         * neither is.
         *
         * @returns The type recorded for the instance, which is @p type or the
         * one recorded first, or @c nullptr with a Python error set.
         */
        PyTypeObject* remember_instance_type(
            type_entry& entry, std::string_view signature, PyTypeObject* type) noexcept
        {
            auto const s = py::cpp::_winrt::get_module_state();
            if (!s)
            {
                return nullptr;
            }

            try
            {
                py::cpp::_winrt::state_guard guard{s->cache_lock};
                auto const [it, added] = s->generic_types.try_emplace(signature, type);

                if (!added)
                {
                    return it->second;
                }

                try
                {
                    s->type_entries[type] = &entry;
                }
                catch (...)
                {
                    s->generic_types.erase(it);
                    throw;
                }
            }
            catch (...)
            {
                to_PyErr();
                return nullptr;
            }

            return type;
        }

        /**
         * Boxes @p value as the WinRT value of @p code.
         *
         * Only the types that PropertyValue can hold are here. Anything else -
         * a struct that is not one of the three PropertyValue knows, an enum, a
         * class - needs an IReference<T> implementation of the runtime's own,
         * which is a WinRT object implemented here rather than a call into
         * WinRT and so belongs with the rest of the reverse direction.
         */
        winrt::Windows::Foundation::IInspectable box_value(
            table::type_code code, PyObject* value)
        {
            switch (code)
            {
            case table::type_code::boolean:
                return winrt::box_value(convert_to<bool>(value));
            case table::type_code::int8:
                return winrt::box_value(convert_to<int8_t>(value));
            case table::type_code::uint8:
                return winrt::box_value(convert_to<uint8_t>(value));
            case table::type_code::int16:
                return winrt::box_value(convert_to<int16_t>(value));
            case table::type_code::uint16:
                return winrt::box_value(convert_to<uint16_t>(value));
            case table::type_code::int32:
                return winrt::box_value(convert_to<int32_t>(value));
            case table::type_code::uint32:
                return winrt::box_value(convert_to<uint32_t>(value));
            case table::type_code::int64:
                return winrt::box_value(convert_to<int64_t>(value));
            case table::type_code::uint64:
                return winrt::box_value(convert_to<uint64_t>(value));
            case table::type_code::single:
                return winrt::box_value(convert_to<float>(value));
            case table::type_code::double_:
                return winrt::box_value(convert_to<double>(value));
            case table::type_code::char16:
                return winrt::box_value(convert_to<char16_t>(value));
            case table::type_code::string:
                return winrt::box_value(convert_to<winrt::hstring>(value));
            case table::type_code::guid:
                return winrt::box_value(convert_to<winrt::guid>(value));
            case table::type_code::datetime:
                return winrt::box_value(
                    convert_to<winrt::Windows::Foundation::DateTime>(value));
            case table::type_code::timespan:
                return winrt::box_value(
                    convert_to<winrt::Windows::Foundation::TimeSpan>(value));
            case table::type_code::void_:
            case table::type_code::hresult:
            case table::type_code::event_token:
            case table::type_code::object:
            case table::type_code::enum32:
            case table::type_code::enum_u32:
            case table::type_code::struct_:
            case table::type_code::interface_:
            case table::type_code::class_:
            case table::type_code::delegate:
            case table::type_code::generic:
            case table::type_code::reference:
            case table::type_code::count:
                break;
            }

            return nullptr;
        }
    } // namespace

    /**
     * Builds the Python type of one generic instance, or finds the one that
     * another package's table has already built.
     */
    static bool build_instance_type(
        projection& proj, type_entry& entry, table::type_view const& record)
    {
        auto const base = record.base_type();
        if (base == table::no_ref)
        {
            PyErr_Format(
                PyExc_ImportError,
                "the table names no definition for '%s'",
                qualified(record).c_str());
            return false;
        }

        // Resolving the base can import the package that defines it, so it is
        // done before the build lock is taken, which is never held across an
        // import.
        auto const base_type = ensure_referenced_type(proj, base);
        if (!base_type)
        {
            return false;
        }

        auto const s = py::cpp::_winrt::get_module_state();
        if (!s)
        {
            return false;
        }

        py::cpp::_winrt::build_guard const guard{s->build_lock};

        if (entry.ready)
        {
            return true;
        }

        entry.owner = &proj;
        entry.index = record.index();
        entry.category = record.get_category();
        entry.parameterized = (record.flags() & table::type_flags::parameterized) != 0;
        entry.guid = record.guid();
        entry.winrt_name = keep(proj, qualified(record));
        entry.tp_name = record.py_name();

        if (auto const built = find_instance_type(record.signature()))
        {
            entry.py_type.attach(reinterpret_cast<PyTypeObject*>(Py_NewRef(built)));
            publish(entry.ready, true);

            return true;
        }

        type_members collected;

        if (!collect_members(proj, entry, record, collected))
        {
            return false;
        }

        pyobj_handle bases{PyTuple_Pack(1, reinterpret_cast<PyObject*>(base_type))};
        if (!bases)
        {
            return false;
        }

        std::vector<PyType_Slot> slots;

        slots.push_back(
            {Py_tp_getset,
             reinterpret_cast<void*>(keep_getsets(proj, collected.instance_getsets))});

        add_protocol_slots(record, slots);

        slots.push_back({});

        PyType_Spec spec{
            entry.tp_name.c_str(),
            static_cast<int>(object_basicsize),
            0,
            Py_TPFLAGS_DEFAULT,
            slots.data()};

        // Not register_python_type(), which also binds the type in the module:
        // an instance belongs to the module that defines the parameterized
        // interface, and nothing there is named after one type argument.
        pytype_handle type{reinterpret_cast<PyTypeObject*>(
            PyType_FromMetaclass(nullptr, proj.module, &spec, bases.get()))};
        if (!type)
        {
            return false;
        }

        // Nothing finds the type until it has every method, so a build that
        // fails part of the way leaves nothing for the next one to find.
        if (!bind_methods(collected, type.get(), nullptr))
        {
            return false;
        }

        if (!bind_protocol_methods(record, type.get()))
        {
            return false;
        }

        // A finalizer that ran since the members were collected can have come
        // back here and built the instance itself.
        if (entry.ready)
        {
            return true;
        }

        auto const remembered
            = remember_instance_type(entry, record.signature(), type.get());
        if (!remembered)
        {
            return false;
        }

        if (remembered == type.get())
        {
            entry.py_type = std::move(type);
        }
        else
        {
            entry.py_type.attach(
                reinterpret_cast<PyTypeObject*>(Py_NewRef(remembered)));
        }

        publish(entry.ready, true);

        return true;
    }

    /**
     * build_instance_type() for the call path, which cannot let a C++
     * exception through.
     */
    bool ensure_instance_type(
        projection& proj, type_entry& entry, table::type_view const& record) noexcept
    {
        try
        {
            return build_instance_type(proj, entry, record);
        }
        catch (...)
        {
            to_PyErr();
            return false;
        }
    }

    /**
     * The Python value of an IReference<T>, which is the value it holds.
     *
     * Ownership of @p abi moves here: the reference is the projection's own
     * business and never reaches Python, so it is read and given back.
     */
    PyObject* reference_to_python(type_entry& info, void* abi) noexcept
    {
        if (!abi)
        {
            Py_RETURN_NONE;
        }

        winrt::com_ptr<::IUnknown> reference;
        reference.attach(static_cast<::IUnknown*>(abi));

        auto const value = info.protocol.value;
        if (!value)
        {
            PyErr_Format(PyExc_TypeError, "'%s' holds no value", info.winrt_name);
            return nullptr;
        }

        auto const overload = select_overload(*value, 0);
        if (!overload)
        {
            return nullptr;
        }

        auto const result = call_member(*value, *overload, reference.get(), nullptr, 0);

        // This is the only reference to what the call returned, which may be a
        // proxy.
        {
            auto _gil = release_gil();
            reference = nullptr;
        }

        return result;
    }

    /**
     * An IReference<T> holding @p value, which the caller owns a reference to.
     *
     * It is never inlined. The boxing behind it is large, and in a caller
     * such as convert_to_abi() it would make every conversion pay for a frame
     * that only an IReference<T> needs.
     *
     * @returns @c nullptr for None, which is the empty reference.
     * @throws python_exception if the value cannot be boxed.
     */
    WINRT_IMPL_NOINLINE void* reference_from_python(type_entry& info, PyObject* value)
    {
        throw_if_pyobj_null(value);

        if (Py_IsNone(value))
        {
            return nullptr;
        }

        auto const held = info.protocol.value;
        if (!held)
        {
            PyErr_Format(PyExc_TypeError, "'%s' holds no value", info.winrt_name);
            throw python_exception();
        }

        auto const boxed = box_value(held->overloads[0].args[0].code, value);
        if (!boxed)
        {
            PyErr_Format(
                PyExc_NotImplementedError,
                "'%s' cannot be made from a Python value yet",
                info.winrt_name);
            throw python_exception();
        }

        // What PropertyValue hands back answers the IReference<T> of the type
        // it boxed, which is the pointer the member takes.
        void* result{};

        winrt::check_hresult(
            static_cast<::IUnknown*>(winrt::get_abi(boxed))
                ->QueryInterface(*static_cast<winrt::guid const*>(info.guid), &result));

        return result;
    }
} // namespace py::interp
