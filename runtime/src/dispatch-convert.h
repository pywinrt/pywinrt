// Converting the values of a call between Python and the ABI, and the working
// storage of a call that the conversions of its inputs fill in.
//
// Which conversion to run is decided by the parameter's type code, which is
// the only thing the table says about it. A scalar, an enum, a string, a GUID
// or a time is converted by convert.h. An object, a struct, a delegate or an
// IReference is converted by the file that knows that kind of type:
// objects.cpp, structs.cpp, delegates.cpp or generics.cpp. What
// dispatch-convert.cpp adds is the switch that picks one.

#pragma once

#include <Python.h>

#include "dispatch.h"
#include "table.h"
#include "type-codes.h"

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <memory>
#include <vector>

namespace py::interp
{
    /**
     * How much of a call's working storage fits on the stack. A shape whose
     * arguments and outputs need more than this falls back to the heap, which
     * the census says no member of any metadata the tree projects needs.
     */
    inline constexpr size_t inline_storage = 512;

    /**
     * How many arguments can be given back without allocating. A cleanup
     * entry is made by at most one parameter each, and this is more than the
     * widest member in the census takes.
     */
    inline constexpr size_t inline_cleanup = 20;

    /**
     * How many array arguments one call can borrow a Python buffer for,
     * which is more than the widest member in the census passes or lends.
     */
    inline constexpr size_t max_buffers = 4;

    /**
     * Something an argument conversion allocated that has to be given back
     * once the call is over.
     */
    struct cleanup_entry
    {
        enum class kind
        {
            /// An HSTRING that was created for a string argument.
            string,
            /// An interface pointer that was queried for an argument.
            interface_,
            /// A struct value that was built from a Python tuple and
            /// therefore owns the strings and pointers in it.
            struct_,
        };

        kind what;
        void* value;
        type_entry const* info;
    };

    /**
     * The working storage of one call: the argument buffer the trampoline
     * reads, the block the outputs are received into, and the list of
     * things to release afterwards.
     */
    struct call_frame
    {
        call_frame(size_t args_size, size_t out_size, size_t arg_count);

        call_frame(call_frame const&) = delete;
        call_frame& operator=(call_frame const&) = delete;

        ~call_frame();

        void add(cleanup_entry::kind what, void* value, type_entry const* info) noexcept
        {
            cleanup[cleanup_count++] = {what, value, info};
        }

        Py_buffer* borrow() noexcept;

        uint8_t* args;
        uint8_t* out;

      private:
        alignas(std::max_align_t) uint8_t inline_bytes[inline_storage];
        std::unique_ptr<uint8_t[]> storage;
        cleanup_entry inline_entries[inline_cleanup];
        std::vector<cleanup_entry> overflow;
        cleanup_entry* cleanup;
        size_t cleanup_count{};
        // Filled in by borrow(), so only the count needs initializing.
        Py_buffer buffers[max_buffers];
        size_t buffer_count{};
    };

    /**
     * Writes one argument into the buffer a trampoline reads, which packs
     * every argument that travels in a register as a whole one.
     */
    inline void store_widened(
        uint8_t* buffer, uint16_t offset, uintptr_t value) noexcept
    {
        std::memcpy(buffer + offset, &value, sizeof(value));
    }

    template<typename T>
    T load(void const* storage) noexcept
    {
        T value;
        std::memcpy(&value, storage, sizeof(value));
        return value;
    }

    void convert_in(
        projection& owner, arg_desc& arg, PyObject* value, call_frame& frame);

    PyObject* convert_out(projection& owner, arg_desc& arg, void* storage) noexcept;

    void release_value(
        table::resources held, type_entry* const& info, void* storage) noexcept;

    void copy_value_resources(
        table::resources held, type_entry* const& info, void* storage);

    bool owns_resources(table::type_code code, type_entry* const& info) noexcept;

    PyObject* convert_borrowed(
        projection& owner, arg_desc& arg, void* storage) noexcept;

    void convert_to_abi(
        projection& owner,
        table::type_code code,
        uint32_t type,
        type_entry*& cache,
        PyObject* value,
        void* storage);
} // namespace py::interp
