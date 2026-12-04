// A call that arrives from WinRT, made into a Python one.
//
// The trampoline that caught the call has already spilled its arguments into a
// buffer laid out exactly as the forward path lays one out - both ends compute
// it from the same shape - so the member's descriptor says where each argument
// is here as much as it does there. What is different is the direction of
// every conversion and who owns what: an argument WinRT passed in belongs to
// the caller for the length of the call, and a value Python hands back is
// handed over.
//
// A Python exception has nowhere to be raised, because WinRT is the caller. It
// goes to sys.unraisablehook and WinRT is told that one happened.

#include <Python.h>

#include "array-arguments.h"
#include "array-make.h"
#include "array-storage.h"
#include "callbacks.h"
#include "dispatch-convert.h"
#include "dispatch.h"
#include "errors.h"
#include "handles.h"
#include "prelude.h"
#include "table.h"

#include <cstdint>

namespace py::interp
{
    python_args::~python_args()
    {
        // Before the references, because taking an array back leaves the
        // object that was lent it empty rather than freeing it.
        for (uint16_t i = 0; i < lent_count; i++)
        {
            take_back_array(*lent[i]);
        }

        for (uint16_t i = 0; i < count; i++)
        {
            Py_DECREF(values[i]);
        }
    }

    /**
     * Remembers an array the caller lent, so that the call gives it back
     * however it ends.
     */
    void python_args::add_lent(py::Array* array)
    {
        if (lent_count == max_arrays)
        {
            take_back_array(*array);

            throw winrt::hresult_not_implemented(
                L"the callback lends more arrays than the runtime takes back");
        }

        lent[lent_count++] = array;
    }

    /**
     * Converts every input of @p overload into @p in, in the order Python
     * takes them.
     *
     * @throws python_exception on a conversion failure, and
     * winrt::hresult_error for a shape the interpreter cannot take apart.
     */
    void read_inputs(
        member_desc const& member,
        overload_desc& overload,
        uint8_t* buffer,
        python_args& in)
    {
        if (overload.in_count > max_args)
        {
            throw winrt::hresult_not_implemented(
                L"the callback takes more arguments than the runtime passes");
        }

        for (uint16_t i = 0; i < overload.arg_count; i++)
        {
            auto& arg = overload.args[i];

            if (arg.category == table::param_category::pass_array
                || arg.category == table::param_category::fill_array)
            {
                py::Array* lent{};

                in.values[in.count]
                    = array_argument_to_python(*member.owner, arg, buffer, lent);

                if (!in.values[in.count])
                {
                    throw python_exception();
                }

                in.count++;

                if (lent)
                {
                    in.add_lent(lent);
                }

                continue;
            }

            if (arg.category != table::param_category::in || arg.is_implicit)
            {
                continue;
            }

            // A by-reference input arrives as a pointer to the value
            // rather than the value itself.
            auto const storage = arg.by_reference ? load<uint8_t*>(buffer + arg.offset)
                                                  : buffer + arg.offset;

            in.values[in.count] = convert_borrowed(*member.owner, arg, storage);

            if (!in.values[in.count])
            {
                throw python_exception();
            }

            in.count++;
        }
    }

    namespace
    {
        /**
         * Releases what write_outputs() stored where @p arg points and
         * leaves it holding nothing.
         *
         * The GIL is not held. Converting a later output can run Python code
         * that lets go of what held an object, so a reference released here
         * may be the last one to a proxy, whose release may wait for the GIL.
         */
        void release_written_output(arg_desc const& arg, uint8_t* buffer) noexcept
        {
            if (arg.category == table::param_category::receive_array)
            {
                auto* const count = load<uint32_t*>(buffer + arg.offset);

                if (!count)
                {
                    return;
                }

                auto* const data = load<void**>(buffer + arg.data_offset);

                if (!data)
                {
                    return;
                }

                array_out written{*count, *data};
                release_array(arg, written);

                *count = 0;
                *data = nullptr;
                return;
            }

            if (auto* const storage = load<void*>(buffer + arg.offset))
            {
                release_value(table::traits_of(arg.code).resources, arg.info, storage);
            }
        }
    } // namespace

    /**
     * Stores what Python handed back where @p overload's outputs point.
     *
     * A failure takes back the outputs already stored, since a WinRT call
     * that fails hands its caller nothing to release. The output that failed
     * holds nothing of its own and the rest are not reached.
     *
     * @throws python_exception if @p result is not what the member's
     * outputs need.
     */
    void write_outputs(
        member_desc const& member,
        overload_desc& overload,
        PyObject* result,
        uint8_t* buffer)
    {
        // The return value comes first and the declared outputs follow in
        // order, which is what the projection hands back from a call and
        // so what it asks for here.
        if (overload.out_count > 1)
        {
            auto const shape_of_result
                = PyTuple_Check(result)
                  && PyTuple_GET_SIZE(result) == overload.out_count;

            if (!shape_of_result)
            {
                PyErr_Format(
                    PyExc_TypeError,
                    "'%s' must hand back a tuple of %d values",
                    overload.winrt_name,
                    static_cast<int>(overload.out_count));
                throw python_exception();
            }
        }

        // Where the declared outputs start, which is after the return
        // value when there is one.
        Py_ssize_t next = 0;

        for (uint16_t i = 0; i < overload.arg_count; i++)
        {
            auto const& arg = overload.args[i];

            if (is_output(arg) && arg.is_return)
            {
                next = 1;
                break;
            }
        }

        uint16_t i = 0;

        try
        {
            for (; i < overload.arg_count; i++)
            {
                auto& arg = overload.args[i];

                if (!is_output(arg) || arg.is_implicit)
                {
                    continue;
                }

                auto* const value
                    = overload.out_count == 1
                          ? result
                          : PyTuple_GET_ITEM(result, arg.is_return ? 0 : next++);

                if (arg.category == table::param_category::receive_array)
                {
                    array_result_to_abi(*member.owner, arg, value, buffer);
                    continue;
                }

                if (auto* const storage = load<void*>(buffer + arg.offset))
                {
                    convert_to_abi(
                        *member.owner, arg.code, arg.type, arg.info, value, storage);
                }
            }
        }
        catch (...)
        {
            // Take back the outputs stored before the one that failed.
            {
                auto _gil = release_gil();

                for (uint16_t j = 0; j < i; j++)
                {
                    auto const& arg = overload.args[j];

                    if (!is_output(arg) || arg.is_implicit)
                    {
                        continue;
                    }

                    release_written_output(arg, buffer);
                }
            }

            throw;
        }
    }

    namespace
    {
        /**
         * The getter of the property @p name of @p target's type, or with
         * @p setter its setter, or @c nullptr if the attribute is not a
         * property.
         *
         * An unraisable report names it because its repr() names the class
         * and the property, where the property's own names neither. The
         * pending exception is left as it was.
         */
        pyobj_handle property_accessor(
            PyObject* target, PyObject* name, bool setter) noexcept
        {
            auto* const exception = take_raised_exception();

            pyobj_handle accessor{};

            pyobj_handle descriptor{
                PyObject_GetAttr(reinterpret_cast<PyObject*>(Py_TYPE(target)), name)};
            if (descriptor)
            {
                if (PyObject_TypeCheck(descriptor.get(), &PyProperty_Type))
                {
                    accessor.attach(PyObject_GetAttrString(
                        descriptor.get(), setter ? "fset" : "fget"));
                }
            }

            PyErr_Clear();
            restore_raised_exception(exception);

            if (accessor)
            {
                if (Py_IsNone(accessor.get()))
                {
                    accessor.close();
                }
            }

            return accessor;
        }
    } // namespace

    /**
     * Runs @p op on @p target with the arguments that a reverse trampoline
     * spilled into @p args, and stores what comes back where @p overload's
     * outputs point.
     *
     * The GIL must be held.
     */
    int32_t call_python(
        member_desc const& member,
        overload_desc& overload,
        PyObject* target,
        python_op op,
        void* args) noexcept
    {
        auto* const buffer = static_cast<uint8_t*>(args);

        // The bound method a call_method calls, which is also what an
        // unraisable report names.
        pyobj_handle method{};

        try
        {
            try
            {
                python_args in;

                read_inputs(member, overload, buffer, in);

                pyobj_handle result{};

                switch (op)
                {
                case python_op::invoke:
                    result.attach(
                        PyObject_Vectorcall(target, in.values, in.count, nullptr));
                    break;
                case python_op::call_method:
                    method.attach(PyObject_GetAttr(target, member.py_name));
                    if (!method)
                    {
                        throw python_exception();
                    }

                    result.attach(PyObject_Vectorcall(
                        method.get(), in.values, in.count, nullptr));
                    break;
                case python_op::get_attribute:
                    result.attach(PyObject_GetAttr(target, member.py_name));
                    break;
                case python_op::set_attribute:
                    if (PyObject_SetAttr(target, member.py_name, in.values[0]) == -1)
                    {
                        throw python_exception();
                    }

                    return 0;
                }

                if (!result)
                {
                    throw python_exception();
                }

                if (overload.out_count == 0)
                {
                    return 0;
                }

                write_outputs(member, overload, result.get(), buffer);

                return 0;
            }
            catch (python_exception const&)
            {
                // The report names what was being called: the callable, the
                // bound method, or a property's getter or setter, and
                // otherwise the object.
                pyobj_handle accessor{};
                if (op == python_op::get_attribute)
                {
                    accessor = property_accessor(target, member.py_name, false);
                }

                if (op == python_op::set_attribute)
                {
                    accessor = property_accessor(target, member.py_name, true);
                }

                // An attribute that is not callable is no method to name, and
                // there is no method at all unless the call was one, which
                // PyCallable_Check() answers false for.
                if (PyCallable_Check(method.get()))
                {
                    write_unraisable_and_throw(method.get());
                }

                if (accessor)
                {
                    write_unraisable_and_throw(accessor.get());
                }

                write_unraisable_and_throw(target);
            }
        }
        catch (...)
        {
            return winrt::to_hresult();
        }
    }
} // namespace py::interp
