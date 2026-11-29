// Resolving a type reference in a projection table to the type entry that
// describes it, which can be in the table of another package, and importing
// that package if nothing has yet.

// keeps <windows.h> from defining min and max as macros
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <Windows.h>

#include <Python.h>

#include "_winrt.h"
#include "dispatch.h"
#include "errors.h"
#include "generics.h"
#include "handles.h"
#include "resolve.h"
#include "runtime.h"
#include "table.h"
#include "types.h"

#include <cstdint>
#include <string>
#include <string_view>

namespace py::interp
{
    /**
     * The entry that built @p entry's Python type.
     *
     * A parameterized instance belongs to whichever table first named it, and
     * every other table that names it holds an entry with the type it found
     * and nothing else. The type itself says which entry that is.
     */
    static type_entry* definition_of(type_entry& entry) noexcept
    {
        if (!entry.py_type)
        {
            return &entry;
        }

        auto* const definition = find_type_entry(entry.py_type.get());

        return definition ? definition : &entry;
    }

    /**
     * Keeps @p entry in @p cache, where the next call finds it without asking
     * again, and returns it.
     */
    static type_entry* cache_entry(type_entry*& cache, type_entry* entry) noexcept
    {
        if (entry)
        {
            publish(cache, entry);
        }

        return entry;
    }

    /**
     * Calls winrt.runtime._internals.note_missing_package(), which adds a note
     * to @p error naming the package that provides @p module_name, the module
     * of @p winrt_namespace, when it can tell the package, which it can for the
     * Windows SDK alone.
     *
     * @returns @c false with a Python error set.
     */
    static bool add_package_note(
        PyObject* error,
        std::string_view module_name,
        std::string_view winrt_namespace) noexcept
    {
        pyobj_handle internals{PyImport_ImportModule("winrt.runtime._internals")};
        if (!internals)
        {
            return false;
        }

        pyobj_handle note{
            PyObject_GetAttrString(internals.get(), "note_missing_package")};
        if (!note)
        {
            return false;
        }

        pyobj_handle module{PyUnicode_FromStringAndSize(
            module_name.data(), static_cast<Py_ssize_t>(module_name.size()))};
        if (!module)
        {
            return false;
        }

        pyobj_handle ns{PyUnicode_FromStringAndSize(
            winrt_namespace.data(), static_cast<Py_ssize_t>(winrt_namespace.size()))};
        if (!ns)
        {
            return false;
        }

        pyobj_handle result{PyObject_CallFunctionObjArgs(
            note.get(), error, module.get(), ns.get(), nullptr)};

        return static_cast<bool>(result);
    }

    /**
     * Adds a note naming the package to install, when add_package_note() can
     * tell it, to the @c ModuleNotFoundError raised while resolving @p record,
     * a reference to a type of another namespace. Any other exception is left
     * as it is.
     *
     * The note only adds to what the error says, so an @c Exception while
     * adding it leaves the error without one. Anything else, such as a
     * @c KeyboardInterrupt, is the exception raised, with the original as its
     * context, as it would be in Python.
     */
    static void note_missing_package(table::type_view const& record) noexcept
    {
        if (!PyErr_ExceptionMatches(PyExc_ModuleNotFoundError))
        {
            return;
        }

        pyobj_handle error{take_raised_exception()};

        auto const py_name = record.py_name();
        auto const module_name = py_name.substr(0, py_name.find_last_of('.'));

        if (!add_package_note(error.get(), module_name, record.winrt_namespace()))
        {
            if (PyErr_ExceptionMatches(PyExc_Exception))
            {
                PyErr_Clear();
                restore_raised_exception(error.detach());
                return;
            }

            pyobj_handle failure{take_raised_exception()};

            // steals the reference to the context
            PyException_SetContext(failure.get(), error.detach());
            restore_raised_exception(failure.detach());
            return;
        }

        restore_raised_exception(error.detach());
    }

    /**
     * Reads the type entry that @p arg or @p field names, importing the package
     * that defines it if this is the first time it has been needed.
     *
     * @returns @c nullptr with a Python error set if it cannot be resolved.
     */
    type_entry* resolve(projection& owner, uint32_t type, type_entry*& cache) noexcept
    {
        if (auto const cached = load_published(cache))
        {
            return cached;
        }

        if (type == table::no_ref || type >= owner.types.size())
        {
            PyErr_SetString(PyExc_TypeError, "the table names no type for this value");
            return nullptr;
        }

        auto& entry = owner.types[type];
        if (load_published(entry.ready))
        {
            return cache_entry(cache, definition_of(entry));
        }

        auto const record = owner.table->type(type);

        if (record.get_category() == table::category::delegate)
        {
            // A delegate is the one record that no Python type stands for -
            // the module binds a typing alias to its name - so the type
            // registry cannot answer for it and the entry itself is the
            // answer. A reference to a delegate of another namespace carries
            // only the name, so it is the defining table that has the Invoke
            // to call.
            if (!record.is_external())
            {
                return cache_entry(cache, ensure_entry(owner, type));
            }

            auto const defining = find_defining_entry(record.py_name());
            if (!defining)
            {
                note_missing_package(record);
                return nullptr;
            }

            return cache_entry(cache, defining);
        }

        if (record.flags() & table::type_flags::concrete)
        {
            // A parameterized interface closed over the types this member
            // passes, which is a type record like any other except that
            // nothing binds it in a module, so it is built on first use.
            if (!ensure_instance_type(owner, entry, record))
            {
                return nullptr;
            }

            return cache_entry(cache, definition_of(entry));
        }

        if (record.py_name().empty())
        {
            // A parameterized interface with a type argument still standing in
            // for a type - IVectorView<T> as IVector<T>'s own members mention
            // it - which is a record so that the instance a caller names can be
            // built from it, and is nothing a member can pass.
            PyErr_Format(
                PyExc_TypeError,
                "'%s.%s' has no type arguments, so no member can pass one",
                std::string{record.winrt_namespace()}.c_str(),
                std::string{record.name()}.c_str());
            return nullptr;
        }

        if (!record.is_external())
        {
            // A type this namespace defines that has not been built yet, which
            // happens while the module is still executing its __init__.py.
            std::string qualified_name{owner.module_name};
            qualified_name += '.';
            qualified_name += record.py_name();

            if (!find_registered_type(qualified_name))
            {
                if (!PyErr_Occurred())
                {
                    PyErr_Format(
                        PyExc_TypeError,
                        "'%s' is not a type this projection defines",
                        qualified_name.c_str());
                }

                return nullptr;
            }

            return cache_entry(cache, &entry);
        }

        // An external reference: the package that defines it knows its layout,
        // so the answer is that package's entry rather than a copy of it here.
        auto const py_name = record.py_name();

        auto py_type = find_registered_type(py_name);
        if (!py_type)
        {
            if (PyErr_Occurred())
            {
                return nullptr;
            }

            py_type = get_python_type(py_name);
            if (!py_type)
            {
                note_missing_package(record);
                return nullptr;
            }
        }

        if (auto const definition = find_type_entry(py_type))
        {
            return cache_entry(cache, definition);
        }

        // One of the winrt.system names: a real Python type that this runtime
        // did not build, so all that is kept is the type itself. Two threads
        // can get here for the same entry, and they would write the same
        // values, but not both at once.
        auto const s = py::cpp::_winrt::get_module_state();
        if (!s)
        {
            return nullptr;
        }

        py::cpp::_winrt::build_guard const guard{s->build_lock};

        if (!entry.ready)
        {
            entry.owner = &owner;
            entry.index = type;
            entry.py_type.attach(reinterpret_cast<PyTypeObject*>(Py_NewRef(py_type)));
            entry.category = record.get_category();
            entry.parameterized
                = (record.flags() & table::type_flags::parameterized) != 0;
            entry.winrt_name = record.name().data();

            publish(entry.ready, true);
        }

        return cache_entry(cache, &entry);
    }
} // namespace py::interp
