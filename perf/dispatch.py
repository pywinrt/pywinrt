r"""Per-call dispatch overhead of the projection.

The other scripts in ``perf/`` each measure one conversion.  This one measures
what it costs to call a projected member at all, which is the number that
decides whether a change to the shape of the generated code -- a different
optimizer setting, a different dispatch mechanism, caching the non-default
interface pointer -- is worth taking.  Run it before and after a change and
compare.

The cases call ``TestComponent`` wherever they can, because its members do
nothing but return, so what is left is the projection rather than the
implementation behind it.  Two of them have to come from the Windows SDK:
``DataWriter.WriteBuffer()`` because it is one generated function with a
one-argument and a three-argument branch, which is the only way to price an
argument without also changing what is called, and ``JsonValue`` because
``TestComponent`` has no static that returns a wrapped object.

The numbers only mean anything from a Release build -- the Debug build of the
same tree is several times slower and needs ``python_d.exe``::

    cmake -S . -B _build/bench -G Ninja -DCMAKE_BUILD_TYPE=Release
    cmake --build _build/bench -j 4
    cmake --install _build/bench --prefix _build/bench-install
    $env:PYTHONPATH = "_build/bench-install"
    py perf\dispatch.py

Release is compiled with ``/O2 /GL`` and linked with ``/LTCG``, the same as the
wheels, so these are the numbers users get.  They are still one machine on one
day, so only compare runs taken together.

``min`` of the repeats is not as robust as it looks.  One run of the whole case
table has read 62 ns for a row that eleven later runs of the same build read
110 to 123, so a row that appears to have moved by more than about 15 per cent
is confirmed by running that row on its own a few times and comparing the
minima, which is what the argument filter below is for::

    py perf\dispatch.py "IVector<String> get"

Any command line arguments are substrings, and only the cases whose name
contains one of them are run.
"""

import sys
import timeit
from typing import NamedTuple

REPEAT = 10

# how many elements the IVector<String> cases work with
ITEMS = 1000

COMMON = """
import test_winrt.testcomponent as tc
import winrt.windows.data.json as wdj
import winrt.windows.storage.streams as wss
"""

TESTS = """
tests = tc.TestRunner.make_tests()
"""

# an empty buffer, so that both overloads of WriteBuffer() write nothing and
# the writer does not grow while it is being measured
WRITER = """
writer = wss.DataWriter()
buffer = wss.Buffer(0)
"""

VECTOR = """
vector = tc.TestRunner.create_string_vector()
"""

# a struct and the tuple of the same fields, for the two ways a struct
# argument can be given
STRUCTS = (
    TESTS
    + """
import uuid
fields = (1, 2, 3, 4, 5, 6, 7, 8.0, 9.0, uuid.UUID(int=0))
blittable = tc.Blittable(*fields)
"""
)

# a struct that holds a string and an IReference<Int64>, which is what has to
# be duplicated, boxed and released, and the tuple of the same fields
NON_BLITTABLE = (
    TESTS
    + """
fields = (True, "b", "c", 4)
non_blittable = tc.NonBlittable(*fields)
echo = lambda a, b: (a, b)
"""
)

# an operation that has already completed
COMPLETED = """
op = tc.TestRunner.create_async_operation(0, 42)
op.get()
"""

# WinRT arrays, which the runtime holds as the ABI does and converts an
# element at a time, the elements each kind of array is made from, and arrays
# to pass to a member and for it to fill
ARRAYS = (
    TESTS
    + f"""
import array
from winrt.system import Array, Int32, Object, box_int32
strings = Array(str, ["item0", "item1", "item2"])
integers = Array(Int32, range(16))
all_integers = Array(Int32, range({ITEMS}))
values = list(range(16))
int_buffer = array.array("i", values)
words = [f"item{{i}}" for i in range(16)]
boxes = [box_int32(i) for i in range(16)]
objects = Array(Object, boxes)
structs = [tc.NonBlittable(True, "b", f"item{{i}}", i) for i in range(16)]
passed_integers = Array(Int32, values)
lent_integers = Array(Int32, 16)
passed_strings = Array(str, words)
lent_strings = Array(str, 16)
"""
)

FULL_VECTOR = (
    VECTOR
    + f"""
for i in range({ITEMS}):
    vector.append(f"item{{i}}")
"""
)

# a callable that echoes what it is given, for the delegate case, and an event
# handler that does nothing
ECHO = (
    TESTS
    + """
echo = lambda a: (a, a)
"""
)

HANDLER = """
override = tc.Override()
handler = lambda sender, args: None
"""

# a Python list and a Python dict for the cases that hand one to WinRT, which
# wraps rather than copies it and then calls back into Python per element
PY_COLLECTIONS = (
    TESTS
    + f"""
items = [f"item{{i}}" for i in range({ITEMS})]
mapping = {{f"key{{i}}": f"value{{i}}" for i in range({ITEMS})}}
"""
)


class Case(NamedTuple):
    name: str
    """What the case is called in the output."""
    number: int
    """How many times the statement is run per timing, as timeit calls it."""
    scale: int
    """How many calls one run of the statement makes, for the per-call average."""
    setup: str
    """Statements run once per timing, after :data:`COMMON`."""
    stmt: str
    """The statement being timed."""


CASES = (
    # Simple() converts nothing and does nothing, so this is the floor for a
    # member of an interface the wrapper already holds.
    Case("instance method, 0 args", 200_000, 1, TESTS, "tests.simple()"),
    # The two WriteBuffer() overloads are branches of a single generated
    # function, so the difference between these two rows is exactly the two
    # extra convert_to<uint32_t>() calls.
    Case("instance method, 1 arg", 200_000, 1, WRITER, "writer.write_buffer(buffer)"),
    Case(
        "instance method, 3 args",
        200_000,
        1,
        WRITER,
        "writer.write_buffer(buffer, 0, 0)",
    ),
    Case("property get", 200_000, 1, TESTS, "tests.percentage"),
    # a static goes through the activation factory rather than through an
    # object the wrapper already holds, and unlike the rows above it also
    # builds a wrapper for what it returns
    Case("static method", 200_000, 1, "", "wdj.JsonValue.create_number_value(1.0)"),
    # the subscript slot, which normalises the index before calling GetAt();
    # append() and the iterator are projected members with nothing in front of
    # them
    Case("IVector<String> get", 200_000, 1, FULL_VECTOR, "vector[500]"),
    Case("IVector<String> append", 50_000, 1, VECTOR, 'vector.append("item")'),
    Case("IVector<String> iterate", 200, ITEMS, FULL_VECTOR, "for s in vector: pass"),
    # the other direction: a Python list and a Python dict passed to WinRT,
    # which wraps each of them and reads it back an element at a time. The
    # TestComponent method copies what it is given, so these price Size() plus
    # GetAt() per item and the mapping iterator per entry.
    Case(
        "list as IVector<String>",
        200,
        ITEMS,
        PY_COLLECTIONS,
        "tests.collection5(items)",
    ),
    Case(
        "dict as IMap<String, String>",
        200,
        ITEMS,
        PY_COLLECTIONS,
        "tests.collection3(mapping)",
    ),
    # A struct is handed to WinRT as a blit of the wrapper's fields rather
    # than converted one field at a time, so what a member taking one spends
    # its time on is finding the wrapper type: Param13() takes two structs and
    # returns two, and each direction asks for the type. Passing a tuple
    # instead is the one struct path that does convert per field, and it goes
    # to the type registry for the conversion function as well.
    Case(
        "two structs in, two out",
        100_000,
        1,
        STRUCTS,
        "tests.param13(blittable, blittable)",
    ),
    Case(
        "the same, passing a tuple",
        50_000,
        1,
        STRUCTS,
        "tests.param13(fields, blittable)",
    ),
    # A field read from a struct wrapper, which converts it without taking
    # what the wrapper holds: a scalar, and a string, whose characters are
    # copied into a str.
    Case("struct field get", 200_000, 1, STRUCTS, "blittable.a"),
    Case("struct string field get", 200_000, 1, NON_BLITTABLE, "non_blittable.c"),
    # Param14() is Param13() for a struct that holds a string and an
    # IReference<Int64>, so a wrapper is copied with its resources and the
    # tuple is stored a field at a time, boxing the integer, and released
    # once the call is over.
    Case(
        "struct with resources in, out",
        100_000,
        1,
        NON_BLITTABLE,
        "tests.param14(non_blittable, non_blittable)",
    ),
    Case(
        "struct with resources, passing a tuple",
        50_000,
        1,
        NON_BLITTABLE,
        "tests.param14(fields, non_blittable)",
    ),
    # the struct the other way: WinRT passes it to a Python callable, which
    # hands it back
    Case(
        "struct delegate invoked once",
        100_000,
        1,
        NON_BLITTABLE,
        "tests.param14_call(echo)",
    ),
    # an enum output, which calls the enum type with the integer
    Case(
        "enum property get",
        200_000,
        1,
        COMPLETED,
        "op.status",
    ),
    # an element of a WinRT array read and written, which copies and releases
    # what the element holds
    Case("Array[str] get", 200_000, 1, ARRAYS, "strings[1]"),
    Case("Array[str] set", 200_000, 1, ARRAYS, 'strings[1] = "item"'),
    # Most of what an Object element costs to read is wrapping the object, so
    # a change to the array itself moves this row little.
    Case("Array[Object] get", 200_000, 1, ARRAYS, "objects[1]"),
    Case("Array[Object] set", 200_000, 1, ARRAYS, "objects[1] = boxes[2]"),
    # the same for an element that holds nothing to copy, the length and a
    # slice of an array of 16 integers, and the iterator over an array of the
    # same size as the IVector<String> cases
    Case("Array[Int32] get", 200_000, 1, ARRAYS, "integers[1]"),
    Case("Array[Int32] set", 200_000, 1, ARRAYS, "integers[1] = 5"),
    Case("Array[Int32] len", 200_000, 1, ARRAYS, "len(integers)"),
    Case(
        "Array[Int32] iterate",
        200,
        ITEMS,
        ARRAYS,
        "for i in all_integers: pass",
    ),
    Case("Array[Int32] slice", 100_000, 1, ARRAYS, "integers[2:10]"),
    # arrays of 16 elements built and released: structs that hold resources,
    # strings, objects, and integers zeroed, from a list and from a buffer
    Case(
        "Array[NonBlittable] make",
        20_000,
        1,
        ARRAYS,
        "Array(tc.NonBlittable, structs)",
    ),
    Case("Array[str] make", 50_000, 1, ARRAYS, "Array(str, words)"),
    Case("Array[Object] make", 50_000, 1, ARRAYS, "Array(Object, boxes)"),
    Case("Array[Int32] make of a count", 100_000, 1, ARRAYS, "Array(Int32, 16)"),
    Case("Array[Int32] make from list", 100_000, 1, ARRAYS, "Array(Int32, values)"),
    Case(
        "Array[Int32] make from buffer",
        100_000,
        1,
        ARRAYS,
        "Array(Int32, int_buffer)",
    ),
    # the PEP 3118 format an array exports: writable integers, and read-only
    # pointers for strings
    Case("Array[Int32] memoryview", 200_000, 1, ARRAYS, "memoryview(integers)"),
    Case("Array[str] memoryview", 200_000, 1, ARRAYS, "memoryview(strings)"),
    # arrays of 16 elements crossing a call: Array7() and Array12() read the
    # first array, fill the second and hand back two new ones. The array to
    # fill is reused, since the member overwrites every element of it.
    Case(
        "Array[Int32] pass, fill, receive",
        50_000,
        1,
        ARRAYS,
        "tests.array7(passed_integers, lent_integers)",
    ),
    Case(
        "Array[str] pass, fill, receive",
        20_000,
        1,
        ARRAYS,
        "tests.array12(passed_strings, lent_strings)",
    ),
    # the interface IDs an object implements, which come back as an array.
    # Most of the cost is the GetIids() call, so a change to the array itself
    # moves this row little.
    Case(
        "_iids_ get",
        100_000,
        1,
        "value = wdj.JsonValue.create_number_value(1.0)",
        "value._iids_",
    ),
    # the other direction: a Python callable handed to WinRT as a delegate.
    # Param7Call() takes one, invokes it once with an integer and checks what
    # comes back, so this prices building the delegate, one call from WinRT
    # into Python, and the conversions each way.
    Case("delegate invoked once", 100_000, 1, ECHO, "tests.param7_call(echo)"),
    # an event handler added and taken off again, which is the delegate
    # above plus what an event source does with one
    Case(
        "event add and remove",
        100_000,
        1,
        HANDLER,
        "override.remove_overridable_called(override.add_overridable_called(handler))",
    ),
    # get() on an operation that completed before the timing started, so this
    # is the wait machinery and the result conversion without any waiting
    Case(
        "completed get()",
        100_000,
        1,
        "op = tc.TestRunner.create_async_operation(0, 42)\nop.get()",
        "op.get()",
    ),
    # GetString() on a number raises E_ILLEGAL_METHOD_CALL, so this is the
    # HRESULT to Python exception path and nothing else
    Case(
        "exception path",
        20_000,
        1,
        "value = wdj.JsonValue.create_number_value(1.0)",
        "try:\n    value.get_string()\nexcept OSError:\n    pass",
    ),
)


def main(patterns: list[str]) -> None:
    cases = [c for c in CASES if not patterns or any(p in c.name for p in patterns)]

    if not cases:
        sys.exit(f"no case matches {patterns}")

    width = max(len(c.name) for c in cases)
    print(f"{'':{width}}  {'ns/op':>9}")

    for case in cases:
        times = timeit.repeat(
            case.stmt,
            setup=COMMON + case.setup,
            number=case.number,
            repeat=REPEAT,
        )
        per_call = min(times) / (case.number * case.scale)
        print(f"{case.name:{width}}  {int(per_call * 1e9):>9_}", flush=True)


if __name__ == "__main__":
    main(sys.argv[1:])
