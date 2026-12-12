// The error policy of the projection: which Python exception a failed call
// raises, and what it says.
//
// Every failed WinRT call comes through here. The runtime's own code catches
// the C++ exception and hands it to py::to_PyErr(), and an interop package,
// which is compiled apart from the runtime, gets its exception from
// winrt.runtime.interop.hresult_error().
// So the wording, the exception type and the HRESULT mapping belong to
// winrt-runtime and can improve in a runtime release without rebuilding any
// other package.

#include "errors.h"
#include "handles.h"
#include "interop.h"
#include "prelude.h"

#include <cstdint>
#include <exception>
#include <new>
#include <optional>
#include <stdexcept>

namespace
{
    /**
     * @p what, or @p fallback when the exception had nothing to report.
     */
    const char* what_or(const char* what, const char* fallback) noexcept
    {
        return what && *what ? what : fallback;
    }

    /**
     * The noun for a member of kind @p kind in a message.
     */
    const char* member_kind_name(py::member_kind kind) noexcept
    {
        switch (kind)
        {
        case py::member_kind::method:
            return "method";
        case py::member_kind::property:
            return "property";
        case py::member_kind::event:
            return "event";
        }

        return "member";
    }

    /**
     * Asks the metadata whether this version of Windows has the named member
     * at all.
     *
     * This is the only thing on either failure path that knows about
     * @c ApiInformation. It is a cold query - it reads the @c .winmd files
     * through @c WinTypes.dll - which is why it is made here, to choose the
     * wording of an error, rather than before every call.
     *
     * @returns whether the member is in the metadata, or no value when the
     * question cannot be answered, which is not the same as "no". Metadata is
     * resolved through the package graph and the app directory as well as the
     * Windows metadata directory, so a type outside the Windows namespace is
     * only found when the framework package that declares it is registered for
     * this process. If the type itself is not found, the member being missing
     * from the metadata says nothing about which versions have it.
     */
    std::optional<bool> is_in_metadata(
        py::member_kind kind,
        const char* type_name,
        const char* member_name,
        uint32_t arg_count) noexcept
    {
        if (!type_name || !member_name)
        {
            return {};
        }

        try
        {
            using winrt::Windows::Foundation::Metadata::ApiInformation;

            const auto type = winrt::to_hstring(type_name);

            if (!ApiInformation::IsTypePresent(type))
            {
                return {};
            }

            const auto member = winrt::to_hstring(member_name);

            switch (kind)
            {
            case py::member_kind::method:
                return ApiInformation::IsMethodPresent(type, member, arg_count);
            case py::member_kind::property:
                return ApiInformation::IsPropertyPresent(type, member);
            case py::member_kind::event:
                return ApiInformation::IsEventPresent(type, member);
            }

            return {};
        }
        catch (...)
        {
            // an unusable metadata resolver is not worth reporting instead
            // of the error we were called to report
            return {};
        }
    }

    /**
     * Raises the @c AttributeError that says this version of Windows does not
     * have the named member.
     */
    void set_not_in_this_version_error(
        py::member_kind kind, const char* type_name, const char* member_name) noexcept
    {
        PyErr_Format(
            PyExc_AttributeError,
            "%s '%s.%s' is not available in this version of Windows",
            member_kind_name(kind),
            type_name,
            member_name);
    }

    /**
     * Whether @p hresult is how activation reports that the class or the
     * factory interface that declares a static member does not exist here.
     *
     * These are what C++/WinRT's static path throws when the member is not on
     * this machine, and the only failures that are worth asking the metadata
     * about: anything else came from inside the member and is a real error.
     */
    bool is_activation_failure(int32_t hresult) noexcept
    {
        return hresult == winrt::impl::error_no_interface
               || hresult == winrt::impl::error_class_not_registered
               || hresult == winrt::impl::error_class_not_available;
    }

    /**
     * The @c OSError for @p hresult saying @p message, which is
     * @p message_length characters long and not necessarily null-terminated.
     */
    PyObject* new_hresult_error_saying(
        int32_t hresult, const wchar_t* message, uint32_t message_length) noexcept
    {
        py::pyobj_handle strerror{
            PyUnicode_FromWideChar(message, static_cast<Py_ssize_t>(message_length))};
        if (!strerror)
        {
            return nullptr;
        }

        return PyObject_CallFunction(
            PyExc_WindowsError,
            "iOOi",
            0,              // errno
            strerror.get(), // strerror
            Py_None,        // filename
            hresult);       // winerror
    }

    /**
     * The @c OSError that a failed call with @p hresult raises, saying
     * @p message, which is @p message_length characters long and not
     * necessarily null-terminated.
     *
     * If the exception cannot be built with its message, it is built without
     * one, with the exception that building it raised as its @c __cause__, so
     * that the @c HRESULT still reaches the caller and so does the reason its
     * message is missing. The failure is the cause rather than the context
     * because raising the result, from C or from Python, replaces its
     * context with whatever exception is being handled. Only when even that
     * cannot be built is the result @c nullptr, with the second failure set.
     */
    PyObject* new_hresult_error(
        int32_t hresult, const wchar_t* message, uint32_t message_length) noexcept
    {
        py::pyobj_handle exc{
            new_hresult_error_saying(hresult, message, message_length)};
        if (exc)
        {
            return exc.detach();
        }

        py::pyobj_handle failure{py::take_raised_exception()};

        py::pyobj_handle bare{PyObject_CallFunction(
            PyExc_WindowsError,
            "iOOi",
            0,         // errno
            Py_None,   // strerror
            Py_None,   // filename
            hresult)}; // winerror
        if (!bare)
        {
            return nullptr;
        }

        // steals the reference to the cause
        PyException_SetCause(bare.get(), failure.detach());

        return bare.detach();
    }

    /**
     * What a C++/WinRT @c hresult_error made from @p hresult and @p info, the
     * thread's error info right after the call failed, says: the restricted
     * description when @p info is an @c IRestrictedErrorInfo about this
     * @c HRESULT, the description when it is an @c IErrorInfo of the older
     * kind, and the system's message for @p hresult otherwise.
     */
    winrt::hstring message_of(
        int32_t hresult, winrt::com_ptr<winrt::impl::IErrorInfo> const& info) noexcept
    {
        if (!info)
        {
            return winrt::impl::message_from_hresult(hresult);
        }

        if (auto const restricted = info.try_as<winrt::impl::IRestrictedErrorInfo>())
        {
            int32_t code{};
            winrt::impl::bstr_handle fallback;
            winrt::impl::bstr_handle message;
            winrt::impl::bstr_handle unused;

            auto const hr = restricted->GetErrorDetails(
                fallback.put(), &code, message.put(), unused.put());
            if (hr != 0)
            {
                return winrt::impl::message_from_hresult(hresult);
            }

            if (code != hresult)
            {
                return winrt::impl::message_from_hresult(hresult);
            }

            auto const& text = message ? message : fallback;

            return winrt::impl::trim_hresult_message(
                text.get(), WINRT_IMPL_SysStringLen(text.get()));
        }

        winrt::impl::bstr_handle legacy;
        info->GetDescription(legacy.put());

        if (!legacy)
        {
            return winrt::impl::message_from_hresult(hresult);
        }

        return winrt::impl::trim_hresult_message(
            legacy.get(), WINRT_IMPL_SysStringLen(legacy.get()));
    }

    /**
     * Whether @p hresult, the failure of a call of the member @p site names,
     * may mean that this version of Windows does not have the member.
     *
     * A static member is reached through the activation factory, which is
     * where a member this version of Windows does not have fails.
     */
    bool may_be_missing_static(py::member_site const* site, int32_t hresult) noexcept
    {
        if (!site)
        {
            return false;
        }

        if (!site->is_static)
        {
            return false;
        }

        return is_activation_failure(hresult);
    }

    /**
     * Raises the exception for @p error, the failure of a call of the member
     * @p site names, or of one that is not known when @p site is @c nullptr.
     */
    void set_error_from(
        winrt::hresult_error const& error, py::member_site const* site) noexcept
    {
        auto const hresult = error.code().value;
        auto const message = error.message();

        // Asking ApiInformation here gives a better message than the HRESULT,
        // and costs nothing until something has already gone wrong.
        if (may_be_missing_static(site, hresult))
        {
            const auto in_metadata = is_in_metadata(
                site->kind, site->type_name, site->member_name, site->arg_count);

            if (in_metadata.has_value() && !in_metadata.value())
            {
                set_not_in_this_version_error(
                    site->kind, site->type_name, site->member_name);

                return;
            }
        }

        py::pyobj_handle exc{
            new_hresult_error(hresult, message.c_str(), message.size())};
        if (!exc)
        {
            return;
        }

        PyErr_SetObject(reinterpret_cast<PyObject*>(Py_TYPE(exc.get())), exc.get());
    }
} // namespace

/**
 * Takes the exception that is set, which must be one.
 */
PyObject* py::take_raised_exception() noexcept
{
#if PY_VERSION_HEX < 0x030C0000
    py::pyobj_handle type;
    py::pyobj_handle value;
    py::pyobj_handle trace;

    // Normalizing replaces the three in place, so it is handed the same
    // addresses that fetching filled in.
    auto const type_at = type.put();
    auto const value_at = value.put();
    auto const trace_at = trace.put();
    PyErr_Fetch(type_at, value_at, trace_at);
    PyErr_NormalizeException(type_at, value_at, trace_at);

    if (trace)
    {
        PyException_SetTraceback(value.get(), trace.get());
    }

    return value.detach();
#else
    return PyErr_GetRaisedException();
#endif
}

/**
 * Sets @p exception, with its traceback, as the exception that is raised. The
 * reference to it moves in.
 */
void py::restore_raised_exception(PyObject* exception) noexcept
{
#if PY_VERSION_HEX < 0x030C0000
    PyErr_Restore(
        Py_NewRef(Py_TYPE(exception)), exception, PyException_GetTraceback(exception));
#else
    PyErr_SetRaisedException(exception);
#endif
}

/**
 * Sets a Python exception for the C++ exception currently being handled.
 *
 * Must only be called from a catch block. @p site names the member that was
 * being called, when the caller knows it.
 */
void py::to_PyErr(member_site const* site) noexcept
{
    if (PyErr_Occurred())
    {
        // A Python exception is already pending - don't overwrite it
        return;
    }

    try
    {
        throw;
    }
    catch (winrt::hresult_error const& e)
    {
        set_error_from(e, site);
    }
    catch (std::bad_alloc const& e)
    {
        PyErr_SetString(PyExc_MemoryError, what_or(e.what(), "bad allocation"));
    }
    catch (std::out_of_range const& e)
    {
        PyErr_SetString(PyExc_IndexError, what_or(e.what(), "out of range"));
    }
    catch (std::invalid_argument const& e)
    {
        PyErr_SetString(PyExc_TypeError, what_or(e.what(), "invalid argument"));
    }
    catch (std::exception const& e)
    {
        PyErr_SetString(PyExc_RuntimeError, what_or(e.what(), "unknown error"));
    }
    catch (...)
    {
        // Nothing that is thrown on purpose lands here, only an exception of a
        // type the runtime does not know about. Whatever it is, it must not
        // leave this noexcept function: a rethrow with nothing left to catch
        // it terminates the process.
        PyErr_SetString(
            PyExc_RuntimeError, "a C++ exception of an unknown type was thrown");
    }
}

/**
 * Sets the Python exception for @p hr, a failed @c HRESULT that a call of the
 * member @p site names returned, or a call of one that is not known when
 * @p site is @c nullptr.
 *
 * It is the exception py::to_PyErr() sets for what winrt::check_hresult()
 * throws, which reads the error info the call left on the thread, so it is
 * called right after the call failed, on the thread it failed on. A success
 * code sets nothing.
 */
void py::set_hresult_error(int32_t hr, member_site const* site) noexcept
{
    try
    {
        winrt::check_hresult(hr);
    }
    catch (...)
    {
        to_PyErr(site);
    }
}

/**
 * Raises the AttributeError for the member @p site names, whose interface the
 * object it was called on does not implement.
 */
void py::set_member_not_available_error(py::member_site const& site) noexcept
{
    // The interface query answers whether this object implements the member.
    // ApiInformation answers whether this version of Windows has it at all,
    // which is the more useful thing to say when it does not.
    const auto in_metadata
        = is_in_metadata(site.kind, site.type_name, site.member_name, site.arg_count);

    if (in_metadata.has_value() && !in_metadata.value())
    {
        set_not_in_this_version_error(site.kind, site.type_name, site.member_name);

        return;
    }

    if (!site.type_name)
    {
        PyErr_Format(
            PyExc_AttributeError,
            "%s '%s' requires '%s', which this object does not implement",
            member_kind_name(site.kind),
            site.member_name,
            site.interface_name);

        return;
    }

    // Type.Member, as set_not_in_this_version_error() names it, which is how
    // the WinRT documentation names it.
    PyErr_Format(
        PyExc_AttributeError,
        "%s '%s.%s' requires '%s', which this object does not implement",
        member_kind_name(site.kind),
        site.type_name,
        site.member_name,
        site.interface_name);
}

/**
 * Raises the TypeError for a call of @p type_name, a type that cannot be
 * constructed from Python.
 */
void py::set_invalid_activation_error(const char* type_name) noexcept
{
    PyErr_Format(
        PyExc_TypeError, "cannot create '%s' instances", type_name ? type_name : "?");
}

/**
 * Raises the TypeError for a call that no overload takes this many arguments
 * for.
 */
void py::set_invalid_arg_count_error() noexcept
{
    PyErr_SetString(PyExc_TypeError, "invalid parameter count");
}

/**
 * Raises the TypeError for keyword arguments passed to a member that takes
 * none.
 */
void py::set_invalid_kwd_args_error() noexcept
{
    PyErr_SetString(PyExc_TypeError, "keyword arguments are not supported");
}

/**
 * Sets the error for @p obj, a number that a conversion found does not fit in
 * @p type: the WinRT name of an integer type, such as @c "UInt8", which is
 * also the winrt.system alias a type hint names.
 *
 * The conversion may have raised already. Its OverflowError, or the
 * ValueError of a negative number for an unsigned type, is replaced with one
 * of the same class that names the type, and anything else, such as the
 * TypeError of a str, is left as it is. With nothing raised, which is what the
 * range check of a narrow type finds, it is an OverflowError.
 */
void py::set_out_of_range_error(PyObject* obj, const char* type) noexcept
{
    PyObject* exception_type = PyExc_OverflowError;

    if (PyErr_Occurred())
    {
        if (PyErr_ExceptionMatches(PyExc_ValueError))
        {
            exception_type = PyExc_ValueError;
        }
        else if (!PyErr_ExceptionMatches(PyExc_OverflowError))
        {
            return;
        }

        PyErr_Clear();
    }

    auto const article = type[0] == 'I' ? "an" : "a";

    pyobj_handle number{PyNumber_Index(obj)};
    pyobj_handle text{number ? PyObject_Str(number.get()) : nullptr};
    if (!text)
    {
        // a number longer than sys.get_int_max_str_digits() allows has no str()
        PyErr_Clear();
        PyErr_Format(exception_type, "int does not fit in %s %s", article, type);
        return;
    }

    PyErr_Format(exception_type, "%U does not fit in %s %s", text.get(), article, type);
}

/**
 * Reports the pending Python exception to sys.unraisablehook, with @p source,
 * the Python object WinRT was calling, as the object it was raised in, which
 * the default hook names in its "Exception ignored in" line.
 *
 * @returns The HRESULT that tells WinRT a Python exception was reported.
 */
int32_t py::report_unraisable(PyObject* source) noexcept
{
    PyErr_WriteUnraisable(source);

    return unraisable_python_exception.value;
}

namespace py::cpp::_winrt
{
    /**
     * hresult_error(hresult, error_info=None) - the exception a call that
     * failed with @p hresult raises, for compiled code outside the runtime to
     * raise in turn.
     *
     * @p error_info is None or an interface pointer capsule holding the
     * @c IErrorInfo that @c GetErrorInfo() returned right after the call
     * failed, on the thread it failed on. It is usually an
     * @c IRestrictedErrorInfo, whose details make the message, as they do for
     * a failed projected call.
     */
    PyObject* hresult_error(PyObject* /*unused*/, PyObject* args) noexcept
    {
        long long value;
        PyObject* capsule = Py_None;

        if (!PyArg_ParseTuple(args, "L|O:hresult_error", &value, &capsule))
        {
            return nullptr;
        }

        // An HRESULT is as often written as the unsigned 0x8XXXXXXX as it is
        // read back as a negative int32
        if (value < INT32_MIN || value > UINT32_MAX)
        {
            PyErr_SetString(PyExc_OverflowError, "hresult does not fit in 32 bits");
            return nullptr;
        }

        auto const hresult = static_cast<int32_t>(static_cast<uint32_t>(value));

        if (hresult >= 0)
        {
            PyErr_SetString(PyExc_ValueError, "hresult is not a failure");
            return nullptr;
        }

        winrt::com_ptr<winrt::impl::IErrorInfo> info;

        if (!Py_IsNone(capsule))
        {
            auto const abi
                = PyCapsule_GetPointer(capsule, py::interp::interface_capsule_name);
            if (!abi)
            {
                return nullptr;
            }

            auto const hr = static_cast<::IUnknown*>(abi)->QueryInterface(
                winrt::guid_of<winrt::impl::IErrorInfo>(), info.put_void());
            if (hr != 0)
            {
                PyErr_SetString(
                    PyExc_TypeError, "error_info does not hold an IErrorInfo");
                return nullptr;
            }
        }

        auto const message = message_of(hresult, info);

        return new_hresult_error(hresult, message.c_str(), message.size());
    }
} // namespace py::cpp::_winrt
