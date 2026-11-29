// Loading one namespace's projection table and making its Python types.
//
// A projection package ships a table and no compiled code, so its types are
// created here, straight into the package's own module. This file is the part
// that is the same whatever kind of type it is: mapping the table, keeping
// track of what has been built, and finding a type by name. What a class, an
// interface, a struct or an enum actually is belongs to objects.cpp,
// structs.cpp and enums.cpp, and the members bound to them to members.cpp.
//
// A table is mapped once per process and never unmapped, because the names and
// descriptors built from it point into it and a type outlives the import that
// made it. Everything built from those bytes is a Python object, so it lives
// in the module state.

// keeps <windows.h> from defining min and max as macros
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <Windows.h>

#include <Python.h>

#include "_winrt.h"
#include "delegates.h"
#include "dispatch.h"
#include "enums.h"
#include "errors.h"
#include "handles.h"
#include "objects.h"
#include "prelude.h"
#include "resolve.h"
#include "runtime.h"
#include "shapes.h"
#include "structs.h"
#include "table.h"
#include "types.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

namespace py::interp
{
    namespace
    {
        /**
         * The tables that have been mapped, by the path they were mapped from.
         *
         * A table is mapped once per process and never unmapped: the names and
         * descriptors built from it point into it, and a type outlives the
         * import that made it.
         */
        struct table_store
        {
            winrt::slim_mutex lock;
            std::unordered_map<std::string, std::unique_ptr<table::file>> by_path;
        };

        table_store& get_table_store() noexcept
        {
            static table_store store;
            return store;
        }

        /**
         * Maps @p path and reads its header.
         *
         * @throws table::format_error if it is not a table this runtime reads.
         */
        table::file const& open_table(std::string const& path)
        {
            auto& store = get_table_store();

            {
                winrt::slim_lock_guard const guard{store.lock};

                auto const it = store.by_path.find(path);
                if (it != store.by_path.end())
                {
                    return *it->second;
                }
            }

            auto const wide_path = winrt::to_hstring(path);

            winrt::file_handle file{CreateFileW(
                wide_path.c_str(),
                GENERIC_READ,
                FILE_SHARE_READ,
                nullptr,
                OPEN_EXISTING,
                FILE_ATTRIBUTE_NORMAL,
                nullptr)};
            if (!file)
            {
                winrt::throw_last_error();
            }

            LARGE_INTEGER size{};

            if (!GetFileSizeEx(file.get(), &size))
            {
                winrt::throw_last_error();
            }

            winrt::handle mapping{
                CreateFileMappingW(file.get(), nullptr, PAGE_READONLY, 0, 0, nullptr)};
            if (!mapping)
            {
                winrt::throw_last_error();
            }

            auto const view = MapViewOfFile(mapping.get(), FILE_MAP_READ, 0, 0, 0);
            if (!view)
            {
                winrt::throw_last_error();
            }

            // The view is deliberately never unmapped, which is also why the
            // handles above may close here.
            auto opened = std::make_unique<table::file>(
                view, static_cast<size_t>(size.QuadPart));

            winrt::slim_lock_guard const guard{store.lock};

            auto const [it, added] = store.by_path.try_emplace(path, std::move(opened));

            return *it->second;
        }

        using py::cpp::_winrt::build_guard;
        using py::cpp::_winrt::get_module_state;
        using py::cpp::_winrt::state_guard;
        using py::cpp::_winrt::try_get_module_state;

        /**
         * Keeps the exception that is set, which is what building the types of
         * @p proj failed with at @p record, for every later load of it to
         * raise, and leaves it set.
         */
        void remember_failure(
            py::cpp::_winrt::module_state* s,
            projection& proj,
            table::type_view const& record) noexcept
        {
            // A builder that fails without an exception is a bug of its own,
            // and the load still has to be remembered as failed.
            if (!PyErr_Occurred())
            {
                PyErr_Format(
                    PyExc_SystemError,
                    "building '%s' failed without setting an exception",
                    qualified(record).c_str());
            }

            pyobj_handle failure{take_raised_exception()};

            {
                state_guard guard{s->cache_lock};
                proj.failure.attach(Py_XNewRef(failure.get()));
            }

            restore_raised_exception(failure.detach());
        }

        /**
         * Raises what loading @p module_name again raises once building its
         * types has failed: an ImportError whose cause is @p failure.
         *
         * A namespace's types are built once, by the import that registered
         * its table, and whatever another package resolved of them before the
         * failure stays resolved, so a second attempt would make a second
         * Python type for a WinRT type that already has one.
         */
        void raise_failed_load(char const* module_name, PyObject* failure) noexcept
        {
            pyobj_handle message{PyUnicode_FromFormat(
                "'%s' could not be imported earlier in this process, and its types "
                "are built only once, so import it in a new process once the cause "
                "is fixed",
                module_name)};
            if (!message)
            {
                return;
            }

            pyobj_handle name{PyUnicode_FromString(module_name)};
            if (!name)
            {
                return;
            }

            PyErr_SetImportError(message.get(), name.get(), nullptr);
            pyobj_handle error{take_raised_exception()};

            // steals the reference to the cause
            PyException_SetCause(error.get(), Py_NewRef(failure));

            restore_raised_exception(error.detach());
        }
    } // namespace

    /**
     * The next offset at or after @p value that @p align allows.
     *
     * Three things are laid out from this one rule, because the table writes
     * none of them down: where a call's outputs sit in the block it receives
     * them in, where a struct's fields sit in its value, and where that value
     * sits in the Python object that wraps it.
     */
    uint32_t align_up(uint32_t value, uint32_t align) noexcept
    {
        return (value + align - 1) / align * align;
    }

    /**
     * Keeps a name the table does not spell out, so that a descriptor can
     * point at it for as long as it lives.
     */
    char const* keep(projection& proj, std::string value)
    {
        return proj.strings.emplace_back(std::move(value)).c_str();
    }

    /// The WinRT name of a type with its namespace in front.
    std::string qualified(table::type_view const& type)
    {
        std::string name{type.winrt_namespace()};
        name += '.';
        name += type.name();

        return name;
    }

    /**
     * Copies a getset array into storage that outlives the type built from
     * it, which is what CPython requires of one.
     */
    PyGetSetDef* keep_getsets(projection& proj, std::vector<PyGetSetDef>& defs)
    {
        proj.getsets.push_back(std::make_unique<PyGetSetDef[]>(defs.size() + 1));

        auto* const array = proj.getsets.back().get();
        std::copy(defs.begin(), defs.end(), array);

        return array;
    }

    /**
     * Keeps a copy of the method array a type is created with, which CPython
     * requires to outlive the type the same way a getset array does.
     *
     * The array is already terminated when it arrives, because a caller may
     * have appended to one that was.
     */
    PyMethodDef* keep_methods(projection& proj, std::vector<PyMethodDef>& defs)
    {
        proj.method_defs.push_back(std::make_unique<PyMethodDef[]>(defs.size()));

        auto* const array = proj.method_defs.back().get();
        std::copy(defs.begin(), defs.end(), array);

        return array;
    }

    /**
     * Records which table record @p type was built from, so that a value of it
     * can be converted by a package that only names it.
     */
    bool remember(type_entry& entry, PyTypeObject* type)
    {
        auto const s = get_module_state();
        if (!s)
        {
            return false;
        }

        {
            state_guard guard{s->cache_lock};
            s->type_entries[type] = &entry;
        }

        return true;
    }

    /**
     * The type entry of a wrapper type this runtime built, or @c nullptr. An
     * interface is here twice, as the wrapper and as the abstract type.
     */
    type_entry* find_type_entry(PyTypeObject* type) noexcept
    {
        auto const s = try_get_module_state();
        if (!s)
        {
            return nullptr;
        }

        state_guard guard{s->cache_lock};
        auto const it = s->type_entries.find(type);

        return it == s->type_entries.end() ? nullptr : it->second;
    }

    /**
     * The type entry of exactly the type @p self is a value of, not of a base
     * it derives from.
     *
     * @returns @c nullptr with a @c TypeError set when there is none.
     */
    type_entry* instance_entry(PyObject* self) noexcept
    {
        auto const entry = find_type_entry(Py_TYPE(self));
        if (!entry)
        {
            PyErr_Format(
                PyExc_TypeError,
                "'%s' is not a type a projection table built",
                Py_TYPE(self)->tp_name);
            return nullptr;
        }

        return entry;
    }

    // ----- building the types of a namespace -------------------------------

    /**
     * The Python type of a type reference, whichever package defines it.
     */
    PyTypeObject* ensure_referenced_type(projection& proj, uint32_t index) noexcept
    {
        type_entry* cache{};
        auto const info = resolve(proj, index, cache);

        return info ? info->py_type.get() : nullptr;
    }

    /**
     * Builds everything one record of this namespace's table stands for, and
     * everything it derives from, on the first call.
     *
     * For all but a delegate that is a Python type. A delegate has none - the
     * module binds a typing alias to its name - so what it gets is the vtable
     * a Python callable is handed to WinRT behind, which is why this rather
     * than ensure_type() is what the call path asks for.
     */
    type_entry* ensure_entry(projection& proj, uint32_t index) noexcept
    {
        auto& entry = proj.types[index];
        if (load_published(entry.ready))
        {
            return &entry;
        }

        auto const record = proj.table->type(index);

        // Every other type is built while the package is imported. Nothing
        // binds a delegate, so one is built the first time it is passed, by
        // whichever thread that is.
        std::optional<build_guard> guard;

        if (record.get_category() == table::category::delegate)
        {
            auto const s = get_module_state();
            if (!s)
            {
                return nullptr;
            }

            guard.emplace(s->build_lock);
        }

        // Built already, by another thread while this one waited for the lock,
        // or being built by this one, which asks for a type again when the type
        // derives from something that names it.
        if (entry.py_type || entry.reverse)
        {
            return &entry;
        }

        entry.owner = &proj;
        entry.index = index;
        entry.category = record.get_category();
        entry.parameterized = (record.flags() & table::type_flags::parameterized) != 0;

        try
        {
            entry.winrt_name = keep(proj, qualified(record));
            entry.tp_name = proj.module_name + "." + std::string{record.py_name()};

            switch (entry.category)
            {
            case table::category::enum_:
                if (!make_enum_type(proj, entry, record))
                {
                    return nullptr;
                }

                break;
            case table::category::delegate:
                if (!make_delegate_type(proj, entry, record))
                {
                    return nullptr;
                }

                break;
            case table::category::struct_:
                // A struct the projection spells as one integer - an HRESULT,
                // an event token - is a subclass of int and has no fields to
                // lay out.
                if (record.flags() & table::type_flags::integer)
                {
                    if (!make_integer_type(proj, entry, record))
                    {
                        return nullptr;
                    }

                    break;
                }

                if (!make_struct_type(proj, entry, record))
                {
                    return nullptr;
                }

                break;
            case table::category::interface_:
                if (!make_interface_type(proj, entry, record))
                {
                    return nullptr;
                }

                break;
            case table::category::class_:
                if (!make_class_type(proj, entry, record))
                {
                    return nullptr;
                }

                break;
            }
        }
        catch (...)
        {
            to_PyErr();
            return nullptr;
        }

        publish(entry.ready, true);

        return &entry;
    }

    /**
     * The entry of a type that the table names and says nothing else about.
     *
     * An interface that is exclusive to a class is written down as a name and
     * an IID, because the class redeclares every member of it, so there is no
     * Python type to build and nothing here builds one. What such an entry is
     * for is the vtable a WinRT caller enters the interface through, which
     * compose.cpp assembles from the class's members.
     */
    type_entry* ensure_named_entry(projection& proj, uint32_t index) noexcept
    {
        auto const s = get_module_state();
        if (!s)
        {
            return nullptr;
        }

        // Asked for whenever a Python subclass of a composable class is
        // instantiated, which any thread can do.
        build_guard const guard{s->build_lock};

        auto& entry = proj.types[index];
        if (entry.winrt_name)
        {
            return &entry;
        }

        auto const record = proj.table->type(index);

        entry.owner = &proj;
        entry.index = index;
        entry.category = record.get_category();
        entry.parameterized = (record.flags() & table::type_flags::parameterized) != 0;
        entry.guid = record.guid();

        try
        {
            entry.winrt_name = keep(proj, qualified(record));
        }
        catch (...)
        {
            to_PyErr();
            return nullptr;
        }

        return &entry;
    }

    /**
     * The Python type of one record of this namespace's table, built on the
     * first call.
     */
    PyTypeObject* ensure_type(projection& proj, uint32_t index) noexcept
    {
        auto const entry = ensure_entry(proj, index);

        return entry ? entry->py_type.get() : nullptr;
    }

    /**
     * Builds whatever @p qualified_name names from the table of the package
     * that defines it, if that table is registered.
     *
     * This is what makes a namespace that refers to itself through another one
     * work: the table is registered before a single type is built, so a type
     * can be reached whatever state its module's __init__.py is in.
     *
     * @returns @c nullptr without a Python error set if no table claims the
     * name, or @c nullptr with one if building it failed.
     */
    type_entry* find_registered_entry(std::string_view qualified_name) noexcept
    {
        auto const s = try_get_module_state();
        if (!s)
        {
            return nullptr;
        }

        auto const dot = qualified_name.find_last_of('.');
        if (dot == std::string_view::npos)
        {
            return nullptr;
        }

        // A loaded projection is never let go of before the state itself is,
        // and what a table says never changes, so the lock is over finding it
        // and whether building its types failed. Building the type is not done
        // holding a lock: it imports the modules of every type it names, which
        // comes back here.
        projection* proj{};
        pyobj_handle failure;

        {
            state_guard guard{s->cache_lock};
            auto const found
                = s->projections.find(std::string{qualified_name.substr(0, dot)});

            if (found == s->projections.end())
            {
                return nullptr;
            }

            proj = found->second.get();
            failure.attach(Py_XNewRef(proj->failure.get()));
        }

        if (failure)
        {
            raise_failed_load(proj->module_name.c_str(), failure.get());
            return nullptr;
        }

        // The package's __init__.py may still be building the types on another
        // thread. Importing the package waits for that, as the import system
        // makes any thread wait that imports a module another thread is
        // executing. The thread executing it goes on, since what it asks for it
        // builds itself.
        if (!load_published(proj->loaded)
            && proj->loader != PyThread_get_thread_ident())
        {
            pyobj_handle module{PyImport_ImportModule(proj->module_name.c_str())};
            if (!module)
            {
                return nullptr;
            }
        }

        auto const index = proj->by_py_name.find(qualified_name.substr(dot + 1));
        if (index == proj->by_py_name.end())
        {
            return nullptr;
        }

        return ensure_entry(*proj, index->second);
    }

    /**
     * The Python type @p qualified_name names, from the table of the package
     * that defines it.
     *
     * @returns A borrowed reference, or @c nullptr as
     * find_registered_entry() does.
     */
    PyTypeObject* find_registered_type(std::string_view qualified_name) noexcept
    {
        auto const entry = find_registered_entry(qualified_name);

        return entry ? entry->py_type.get() : nullptr;
    }

    /**
     * The entry for @p qualified_name, importing the package that defines it
     * if nothing has yet.
     *
     * A type reaches the same place through py::get_python_type(), which
     * imports and then caches the Python type it finds. A delegate has no
     * Python type to cache, so it comes here instead.
     *
     * @returns @c nullptr with a Python error set if the name cannot be
     * resolved.
     */
    type_entry* find_defining_entry(std::string_view qualified_name) noexcept
    {
        if (auto const entry = find_registered_entry(qualified_name))
        {
            return entry;
        }

        if (PyErr_Occurred())
        {
            return nullptr;
        }

        auto const dot = qualified_name.find_last_of('.');
        if (dot == std::string_view::npos)
        {
            PyErr_Format(
                PyExc_ValueError,
                "invalid qualified name: %s",
                std::string{qualified_name}.c_str());
            return nullptr;
        }

        std::string const module_name{qualified_name.substr(0, dot)};

        pyobj_handle module{PyImport_ImportModule(module_name.c_str())};
        if (!module)
        {
            return nullptr;
        }

        if (auto const entry = find_registered_entry(qualified_name))
        {
            return entry;
        }

        if (PyErr_Occurred())
        {
            return nullptr;
        }

        if (raise_if_namespace_package(module.get(), module_name.c_str()))
        {
            return nullptr;
        }

        PyErr_Format(
            PyExc_TypeError,
            "'%s' is not something a projection table describes",
            std::string{qualified_name}.c_str());
        return nullptr;
    }

    /**
     * Builds the Python types of one namespace into a module.
     *
     * @param args A (module, path) tuple: the module to create the types in and
     * the file system path of its _table.pywinrt.
     */
    PyObject* load_projection(PyObject* /*self*/, PyObject* args) noexcept
    {
        PyObject* module{};
        char const* path{};

        if (!PyArg_ParseTuple(args, "Os", &module, &path))
        {
            return nullptr;
        }

        auto const s = get_module_state();
        if (!s)
        {
            return nullptr;
        }

        auto const module_name = PyModule_GetName(module);
        if (!module_name)
        {
            return nullptr;
        }

        pyobj_handle failure;

        {
            state_guard guard{s->cache_lock};
            auto const found = s->projections.find(module_name);

            if (found != s->projections.end())
            {
                if (!found->second->failure)
                {
                    // A reload re-runs __init__.py, and the types it made the
                    // first time are still the ones in it.
                    Py_RETURN_NONE;
                }

                failure.attach(Py_NewRef(found->second->failure.get()));
            }
        }

        if (failure)
        {
            raise_failed_load(module_name, failure.get());
            return nullptr;
        }

        table::file const* file{};

        try
        {
            file = &open_table(path);
        }
        catch (table::format_error const& e)
        {
            PyErr_Format(
                PyExc_ImportError,
                "'%s' is not a projection table this winrt-runtime reads: %s",
                module_name,
                e.what());
            return nullptr;
        }
        catch (...)
        {
            to_PyErr();
            return nullptr;
        }

        if (file->census_lineage() != census_lineage())
        {
            PyErr_Format(
                PyExc_ImportError,
                "'%s' was generated against call shape census %s and this "
                "winrt-runtime's trampolines came from census %s, so a shape id in "
                "the table would reach a trampoline for another signature: generate "
                "against the census that ships beside the PyWinRT tool",
                module_name,
                std::string{file->census_lineage()}.c_str(),
                std::string{census_lineage()}.c_str());
            return nullptr;
        }

        if (file->census_revision() > census_revision())
        {
            PyErr_Format(
                PyExc_ImportError,
                "'%s' was generated against revision %u of the call shape census and "
                "this winrt-runtime was built from revision %u, so it has no "
                "trampoline for the shapes the later revision added: upgrade "
                "winrt-runtime to one built from that revision",
                module_name,
                file->census_revision(),
                census_revision());
            return nullptr;
        }

        if (file->forward_shape_limit() > forward_shape_count()
            || file->reverse_shape_limit() > reverse_shape_count())
        {
            PyErr_Format(
                PyExc_ImportError,
                "'%s' was generated against a larger census of call shapes than this "
                "winrt-runtime was built with, so upgrade winrt-runtime",
                module_name);
            return nullptr;
        }

        projection* proj{};

        try
        {
            auto owned = std::make_unique<projection>();

            owned->table = file;
            owned->module_name = module_name;
            owned->module = module;
            owned->loader = PyThread_get_thread_ident();
            owned->types.resize(file->type_count());

            for (uint32_t i = 0; i < file->type_count(); i++)
            {
                auto const record = file->type(i);
                if (record.flags() & table::type_flags::python_type)
                {
                    owned->by_py_name.emplace(record.py_name(), i);
                }
            }

            proj = owned.get();

            // Only the thread executing the module's __init__.py gets here,
            // because the import system holds that module's lock, so the
            // window above cannot be lost to another thread.
            {
                state_guard guard{s->cache_lock};
                s->projections.emplace(module_name, std::move(owned));
            }
        }
        catch (...)
        {
            to_PyErr();
            return nullptr;
        }

        // Registering the table before a single type is built is what lets a
        // namespace that refers to itself through another one resolve: the
        // other package imports this one back and finds the table rather than a
        // half-initialised module.
        for (uint32_t i = 0; i < file->type_count(); i++)
        {
            auto const record = file->type(i);
            if (!(record.flags() & table::type_flags::python_type))
            {
                continue;
            }

            switch (record.get_category())
            {
            case table::category::enum_:
            case table::category::struct_:
            case table::category::interface_:
            case table::category::class_:
                if (!ensure_type(*proj, i))
                {
                    remember_failure(s, *proj, record);
                    return nullptr;
                }

                break;
            default:
                break;
            }
        }

        publish(proj->loaded, true);

        Py_RETURN_NONE;
    }

    /**
     * Moves the Python types @p proj built into @p types, for the caller to
     * let go of once it has finished with every projection. Letting go of a
     * type can run Python code, which can change the projections, and it is
     * what breaks the cycle between a type and the descriptors bound to it.
     * The descriptors themselves stay until the module state is freed,
     * because a type that outlives the caller still has them bound, and so do
     * the names they answer to.
     *
     * A type stays with its entry when @p types cannot grow to take it, and
     * the entry lets go of it when the state is freed.
     */
    void take_types(projection& proj, std::vector<pytype_handle>& types) noexcept
    {
        try
        {
            for (auto& entry : proj.types)
            {
                if (entry.py_type)
                {
                    types.push_back(std::move(entry.py_type));
                }

                if (entry.statics)
                {
                    types.push_back(std::move(entry.statics));
                }

                if (entry.implements)
                {
                    types.push_back(std::move(entry.implements));
                }
            }
        }
        catch (...)
        {
            // push_back() moves nothing when it cannot grow the vector.
        }
    }
} // namespace py::interp
