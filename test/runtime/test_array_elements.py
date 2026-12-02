"""
What an Array of each element type that needs no projection holds, takes and
refuses: the scalars, bool, str, uuid.UUID, datetime.datetime,
datetime.timedelta and winrt.system.Object.
"""

import array as stdlib_array
import datetime
import sys
import types
import typing
import unittest
import uuid
import warnings
from collections.abc import Callable

from typing_extensions import TypeForm
from winrt.system import (
    Array,
    BufferFormat,
    Char16,
    Double,
    Int8,
    Int16,
    Int32,
    Int64,
    Object,
    Single,
    UInt8,
    UInt16,
    UInt32,
    UInt64,
    box_int32,
    box_string,
    unbox_int32,
)

from .test_scalar_aliases import FORMAT_STRINGS

UTC = datetime.UTC

#: The DateTime that is all zeros: 1601-01-01, the start of the Windows epoch.
EPOCH = datetime.datetime(1601, 1, 1, tzinfo=UTC)

pointer_size = 8 if sys.maxsize > 2**32 else 4


class Index:
    """An integer by way of __index__ alone."""

    def __index__(self) -> int:
        return 7


class Real:
    """A floating point number by way of __float__ alone."""

    def __float__(self) -> float:
        return 2.5


class NoTruth:
    """Something that cannot say whether it is true."""

    def __bool__(self) -> bool:
        raise ZeroDivisionError


class DerivedInt(int):
    pass


class DerivedStr(str):
    pass


class DerivedUUID(uuid.UUID):
    pass


class DerivedDateTime(datetime.datetime):
    pass


class DerivedTimeDelta(datetime.timedelta):
    pass


#: Every type that names an element type of its own, with its WinRT name and
#: the value of an element that is all zeros.
ELEMENTS: list[tuple[TypeForm[typing.Any], str, object]] = [
    (bool, "Boolean", False),
    (Int8, "Int8", 0),
    (UInt8, "UInt8", 0),
    (Int16, "Int16", 0),
    (UInt16, "UInt16", 0),
    (Int32, "Int32", 0),
    (UInt32, "UInt32", 0),
    (Int64, "Int64", 0),
    (UInt64, "UInt64", 0),
    (Single, "Single", 0.0),
    (Double, "Double", 0.0),
    (Char16, "Char16", "\x00"),
    (str, "String", ""),
    (uuid.UUID, "Guid", uuid.UUID(int=0)),
    (datetime.datetime, "Windows.Foundation.DateTime", EPOCH),
    (datetime.timedelta, "Windows.Foundation.TimeSpan", datetime.timedelta(0)),
    (Object, "Object", None),
]

#: The value of an element that is all zeros, by the WinRT name of its type.
ZEROS = {name: zero for _, name, zero in ELEMENTS}

BOX = box_int32(1)
OTHER_BOX = box_string("a")

#: A value each element type takes, and what an element given it reads back.
ROUND_TRIPS: list[tuple[TypeForm[typing.Any], object, object]] = [
    (bool, True, True),
    (bool, False, False),
    # The rest follow the truthiness that converter<bool> gives a parameter
    # too. They pin what a Boolean takes today, not what it promises to.
    (bool, 0, False),
    (bool, 2, True),
    (bool, "", False),
    (bool, "x", True),
    (bool, None, False),
    (Int8, -128, -128),
    (Int8, 127, 127),
    (Int8, True, 1),
    (Int8, Index(), 7),
    (UInt8, 255, 255),
    (Int16, -(2**15), -(2**15)),
    (Int16, 2**15 - 1, 2**15 - 1),
    (UInt16, 2**16 - 1, 2**16 - 1),
    (Int32, -(2**31), -(2**31)),
    (Int32, 2**31 - 1, 2**31 - 1),
    (Int32, DerivedInt(3), 3),
    (UInt32, 2**32 - 1, 2**32 - 1),
    (Int64, -(2**63), -(2**63)),
    (Int64, 2**63 - 1, 2**63 - 1),
    (UInt64, 2**64 - 1, 2**64 - 1),
    (Single, 1.5, 1.5),
    (Single, 0.1, 0.10000000149011612),
    (Single, 3, 3.0),
    (Single, Real(), 2.5),
    (Single, Index(), 7.0),
    (Double, 0.1, 0.1),
    (Double, -1e300, -1e300),
    (Double, 2**70, float(2**70)),
    (Double, Real(), 2.5),
    (Char16, "a", "a"),
    (Char16, "\u1234", "\u1234"),
    (Char16, "\uffff", "\uffff"),
    (Char16, "\ud800", "\ud800"),
    (Char16, DerivedStr("b"), "b"),
    (str, "", ""),
    (str, "abc", "abc"),
    (str, "a\x00b", "a\x00b"),
    (str, "\U0001f600", "\U0001f600"),
    (str, "\ud800", "\ud800"),
    (str, DerivedStr("abc"), "abc"),
    (
        uuid.UUID,
        uuid.UUID("00112233-4455-6677-8899-AABBCCDDEEFF"),
        uuid.UUID("00112233-4455-6677-8899-AABBCCDDEEFF"),
    ),
    (uuid.UUID, DerivedUUID(int=5), uuid.UUID(int=5)),
    (
        datetime.datetime,
        datetime.datetime(2000, 1, 1, 0, 0, 0, 123457, tzinfo=UTC),
        datetime.datetime(2000, 1, 1, 0, 0, 0, 123457, tzinfo=UTC),
    ),
    (
        datetime.datetime,
        datetime.datetime(
            2000, 1, 1, tzinfo=datetime.timezone(datetime.timedelta(hours=2))
        ),
        datetime.datetime(1999, 12, 31, 22, tzinfo=UTC),
    ),
    (datetime.datetime, EPOCH, EPOCH),
    (
        datetime.datetime,
        datetime.datetime(1, 1, 1, tzinfo=UTC),
        datetime.datetime(1, 1, 1, tzinfo=UTC),
    ),
    (
        datetime.datetime,
        datetime.datetime(9999, 12, 31, 23, 59, 59, 999999, tzinfo=UTC),
        datetime.datetime(9999, 12, 31, 23, 59, 59, 999999, tzinfo=UTC),
    ),
    (
        datetime.datetime,
        DerivedDateTime(2000, 1, 1, tzinfo=UTC),
        datetime.datetime(2000, 1, 1, tzinfo=UTC),
    ),
    (datetime.timedelta, datetime.timedelta(0), datetime.timedelta(0)),
    (
        datetime.timedelta,
        datetime.timedelta(microseconds=-1),
        datetime.timedelta(microseconds=-1),
    ),
    (
        datetime.timedelta,
        datetime.timedelta(days=3_650_000),
        datetime.timedelta(days=3_650_000),
    ),
    (datetime.timedelta, DerivedTimeDelta(1), datetime.timedelta(1)),
    (Object, None, None),
    (Object, BOX, BOX),
    (Object, OTHER_BOX, OTHER_BOX),
]

#: A value each element type refuses, with the exception and its message.
CONVERSION_ERRORS: list[tuple[TypeForm[typing.Any], object, type[Exception], str]] = [
    (bool, NoTruth(), ZeroDivisionError, r"^$"),
    (Int8, 128, OverflowError, r"^128 does not fit in an Int8$"),
    (Int8, -129, OverflowError, r"^-129 does not fit in an Int8$"),
    (UInt8, 256, OverflowError, r"^256 does not fit in a UInt8$"),
    (UInt8, -1, ValueError, r"^-1 does not fit in a UInt8$"),
    (Int16, 2**15, OverflowError, r"^32768 does not fit in an Int16$"),
    (UInt16, 2**16, OverflowError, r"^65536 does not fit in a UInt16$"),
    (UInt16, -1, ValueError, r"^-1 does not fit in a UInt16$"),
    (Int32, 2**31, OverflowError, r"^2147483648 does not fit in an Int32$"),
    (Int32, -(2**31) - 1, OverflowError, r"^-2147483649 does not fit in an Int32$"),
    (UInt32, 2**32, OverflowError, r"^4294967296 does not fit in a UInt32$"),
    (UInt32, -1, ValueError, r"^-1 does not fit in a UInt32$"),
    (
        Int64,
        2**63,
        OverflowError,
        r"^9223372036854775808 does not fit in an Int64$",
    ),
    (
        UInt64,
        2**64,
        OverflowError,
        r"^18446744073709551616 does not fit in a UInt64$",
    ),
    (UInt64, -1, ValueError, r"^-1 does not fit in a UInt64$"),
    (
        Int32,
        1.5,
        TypeError,
        r"^'float' object cannot be interpreted as an integer$",
    ),
    (Int32, "1", TypeError, r"^'str' object cannot be interpreted as an integer$"),
    (
        Int32,
        None,
        TypeError,
        r"^'NoneType' object cannot be interpreted as an integer$",
    ),
    (Single, "1", TypeError, r"^must be real number, not str$"),
    (Double, None, TypeError, r"^must be real number, not NoneType$"),
    (Double, 2**2000, OverflowError, r"^int too large to convert to float$"),
    (
        Char16,
        "ab",
        TypeError,
        r"^expected a character, but string of length 2 found$",
    ),
    (
        Char16,
        "",
        TypeError,
        r"^expected a character, but string of length 0 found$",
    ),
    (Char16, 65, TypeError, r"^expected string of length 1, but int found$"),
    (
        Char16,
        "\U0001f600",
        ValueError,
        r"^character U\+1F600 does not fit in a Char16: "
        r"it is outside the Basic Multilingual Plane$",
    ),
    (str, 1, TypeError, r"^expected str, not int$"),
    (str, None, TypeError, r"^expected str, not NoneType$"),
    (str, b"x", TypeError, r"^expected str, not bytes$"),
    (
        uuid.UUID,
        "00112233-4455-6677-8899-AABBCCDDEEFF",
        TypeError,
        r"^requires uuid\.UUID object$",
    ),
    (uuid.UUID, bytes(16), TypeError, r"^requires uuid\.UUID object$"),
    (uuid.UUID, None, TypeError, r"^requires uuid\.UUID object$"),
    (
        datetime.datetime,
        datetime.date(2000, 1, 1),
        TypeError,
        r"^requires datetime\.datetime object$",
    ),
    (datetime.datetime, 0, TypeError, r"^requires datetime\.datetime object$"),
    (datetime.datetime, None, TypeError, r"^requires datetime\.datetime object$"),
    (datetime.timedelta, 1, TypeError, r"^requires datetime\.timedelta object$"),
    (
        datetime.timedelta,
        datetime.timedelta.max,
        OverflowError,
        r"^datetime\.timedelta\(days=999999999, seconds=86399, "
        r"microseconds=999999\) is out of range for a TimeSpan, which holds "
        r"about 29,000 years either way$",
    ),
    (
        datetime.timedelta,
        datetime.timedelta.min,
        OverflowError,
        r"^datetime\.timedelta\(days=-999999999\) is out of range for a "
        r"TimeSpan, which holds about 29,000 years either way$",
    ),
    # A value WinRT boxes is named with the function that boxes it, as for
    # any parameter typed Object.
    (
        Object,
        1,
        TypeError,
        r"^expected a WinRT object, not 'int': box it with "
        r"winrt\.system\.box_int32\(\) or another box function$",
    ),
    (
        Object,
        1.5,
        TypeError,
        r"^expected a WinRT object, not 'float': box it with "
        r"winrt\.system\.box_double\(\) or another box function$",
    ),
    (
        Object,
        "x",
        TypeError,
        r"^expected a WinRT object, not 'str': box it with "
        r"winrt\.system\.box_string\(\) or another box function$",
    ),
    (Object, object(), TypeError, r"^expected a WinRT object, not 'object'$"),
    (Object, uuid.UUID(int=0), TypeError, r"^expected a WinRT object, not 'UUID'$"),
]

FROM_DATETIME = Array(datetime.datetime, [datetime.datetime(2000, 1, 1, tzinfo=UTC)])

GUIDS = [uuid.UUID(int=1), uuid.UUID("00112233-4455-6677-8899-AABBCCDDEEFF")]

#: A buffer each element type is made from, and the elements it makes.
FROM_BUFFERS: list[tuple[TypeForm[typing.Any], Callable[[], object], list[object]]] = [
    (bool, lambda: memoryview(bytes([1, 0])).cast("?"), [True, False]),
    (Int8, lambda: stdlib_array.array("b", [-1, 2]), [-1, 2]),
    (UInt8, lambda: bytes([1, 2]), [1, 2]),
    (UInt8, lambda: bytearray([1, 2]), [1, 2]),
    (UInt8, lambda: stdlib_array.array("B", [1, 2]), [1, 2]),
    (Int16, lambda: stdlib_array.array("h", [-1, 2]), [-1, 2]),
    (UInt16, lambda: stdlib_array.array("H", [1, 2]), [1, 2]),
    (Int32, lambda: stdlib_array.array("i", [-1, 2]), [-1, 2]),
    (UInt32, lambda: stdlib_array.array("I", [1, 2]), [1, 2]),
    (Int64, lambda: stdlib_array.array("q", [-1, 2]), [-1, 2]),
    (UInt64, lambda: stdlib_array.array("Q", [1, 2]), [1, 2]),
    (Single, lambda: stdlib_array.array("f", [1.5, 2.5]), [1.5, 2.5]),
    (Double, lambda: stdlib_array.array("d", [1.5, 2.5]), [1.5, 2.5]),
    (Char16, lambda: memoryview(Array(Char16, "ab")), ["a", "b"]),
    (uuid.UUID, lambda: memoryview(Array(uuid.UUID, GUIDS)), list(GUIDS)),
    (
        datetime.datetime,
        lambda: memoryview(FROM_DATETIME),
        [datetime.datetime(2000, 1, 1, tzinfo=UTC)],
    ),
    # the 100-nanosecond ticks since the epoch
    (
        datetime.datetime,
        lambda: stdlib_array.array("q", [0, 10]),
        [EPOCH, EPOCH + datetime.timedelta(microseconds=1)],
    ),
    # ticks that are not whole microseconds, and a tick before the epoch
    (
        datetime.datetime,
        lambda: stdlib_array.array("q", [15, 9, -10]),
        [
            EPOCH + datetime.timedelta(microseconds=1),
            EPOCH,
            EPOCH - datetime.timedelta(microseconds=1),
        ],
    ),
    (Int64, lambda: memoryview(FROM_DATETIME), [125911584000000000]),
    (
        datetime.timedelta,
        lambda: memoryview(Array(datetime.timedelta, [datetime.timedelta(1)])),
        [datetime.timedelta(1)],
    ),
    (
        datetime.timedelta,
        lambda: stdlib_array.array("q", [0, 10]),
        [datetime.timedelta(0), datetime.timedelta(microseconds=1)],
    ),
    (
        datetime.timedelta,
        lambda: stdlib_array.array("q", [15, 9, -10]),
        [
            datetime.timedelta(microseconds=1),
            datetime.timedelta(0),
            datetime.timedelta(microseconds=-1),
        ],
    ),
]

#: A buffer each element type refuses, with the exception and its message.
BUFFER_ERRORS: list[
    tuple[TypeForm[typing.Any], Callable[[], object], type[Exception], str]
] = [
    (
        bool,
        lambda: b"\x01",
        BufferError,
        r'^requires buffer with format == "\?", have "B"$',
    ),
    (
        Int8,
        lambda: b"\x01",
        BufferError,
        r'^requires buffer with format == "b", have "B"$',
    ),
    (
        Int32,
        lambda: stdlib_array.array("l", [1]),
        BufferError,
        r'^requires buffer with format == "i", have "l"$',
    ),
    (
        Double,
        lambda: stdlib_array.array("f", [1]),
        BufferError,
        r"^requires buffer with itemsize == 8, have 4$",
    ),
    (
        Char16,
        lambda: stdlib_array.array("H", [65]),
        BufferError,
        r'^requires buffer with format == "u", have "H"$',
    ),
    (
        UInt16,
        lambda: memoryview(Array(Char16, "ab")),
        BufferError,
        r'^requires buffer with format == "H", have "u"$',
    ),
    (
        uuid.UUID,
        lambda: bytes(16),
        BufferError,
        r"^requires buffer with itemsize == 16, have 1$",
    ),
    (
        Object,
        lambda: bytes(pointer_size),
        BufferError,
        rf"^requires buffer with itemsize == {pointer_size}, have 1$",
    ),
    (
        Object,
        lambda: memoryview(Array(Object, 2)),
        TypeError,
        r"^cannot copy elements that hold references from a buffer: pass a "
        r"list or a tuple of them instead$",
    ),
    (
        Object,
        lambda: memoryview(bytes(pointer_size)).cast("P"),
        TypeError,
        r"^cannot copy elements that hold references from a buffer: pass a "
        r"list or a tuple of them instead$",
    ),
]

#: Four elements of each element type, no two neighbors equal.
SLICED: list[tuple[TypeForm[typing.Any], list[typing.Any]]] = [
    (bool, [True, False, True, False]),
    (Char16, ["a", "b", "\u1234", "d"]),
    (uuid.UUID, [uuid.UUID(int=i) for i in range(4)]),
    (datetime.datetime, [EPOCH + datetime.timedelta(days=i) for i in range(4)]),
    (datetime.timedelta, [datetime.timedelta(days=i) for i in range(4)]),
    (Object, [box_int32(i) for i in range(3)] + [None]),
]

#: What the arguments to Array that it refuses raise.
REFUSALS: list[tuple[tuple[object, ...], type[Exception], str]] = [
    ((), TypeError, r"^Array expected at least 1 argument, got 0$"),
    ((Int32, 1, 2), TypeError, r"^Array expected at most 2 arguments, got 3$"),
    ((3,), TypeError, r"^first argument must be str or type$"),
    ((None,), TypeError, r"^first argument must be str or type$"),
    (
        (typing.Annotated[int, "x"],),
        TypeError,
        r"^first argument must be str or type$",
    ),
    (
        (typing.Annotated[int, BufferFormat("x")],),
        ValueError,
        r"^unsupported format string$",
    ),
    (
        (int,),
        TypeError,
        r"^int does not say which WinRT integer type: name one with a "
        r"winrt\.system alias such as winrt\.system\.Int32$",
    ),
    (
        (float,),
        TypeError,
        r"^float does not say which WinRT floating point type: name one with "
        r"winrt\.system\.Single or winrt\.system\.Double$",
    ),
    ((DerivedInt,), TypeError, r"^cannot use DerivedInt as type for WinRT array$"),
    ((DerivedStr,), TypeError, r"^cannot use DerivedStr as type for WinRT array$"),
    (
        (DerivedDateTime,),
        TypeError,
        r"^cannot use DerivedDateTime as type for WinRT array$",
    ),
    (
        (DerivedTimeDelta,),
        TypeError,
        r"^cannot use DerivedTimeDelta as type for WinRT array$",
    ),
    ((object,), TypeError, r"^cannot use object as type for WinRT array$"),
    ((list,), TypeError, r"^cannot use list as type for WinRT array$"),
    ((Int32, -1), ValueError, r"^negative count$"),
    (
        (Int32, 2**64),
        OverflowError,
        r"^cannot fit 'int' into an index-sized integer$",
    ),
    (
        (Int32, 2**32),
        OverflowError,
        r"^count exceeds max size$"
        if pointer_size == 8
        else r"^cannot fit 'int' into an index-sized integer$",
    ),
    ((Int32, None), TypeError, r"^'NoneType' object is not iterable$"),
]


def element_type(spelling: object) -> str:
    return getattr(spelling, "__name__", repr(spelling))


class TestArrayElements(unittest.TestCase):
    def assertElements(self, actual: Array[typing.Any], expected: list[object]) -> None:
        # 0 == 0.0 == False, so the types are what tell an Int32 element from
        # a Double or a Boolean one.
        self.assertEqual(list(actual), expected)
        self.assertEqual([type(e) for e in actual], [type(e) for e in expected])

    def test_empty(self) -> None:
        for spelling, name, _ in ELEMENTS:
            with self.subTest(element=name):
                for a in (Array(spelling), Array(spelling, 0)):
                    self.assertEqual(len(a), 0)
                    self.assertEqual(a._winrt_element_type_name_, name)
                    self.assertEqual(list(a), [])

                    with memoryview(a) as m:
                        self.assertEqual(m.shape, (0,))
                        self.assertEqual(m.nbytes, 0)

    def test_default_elements(self) -> None:
        for spelling, name, zero in ELEMENTS:
            with self.subTest(element=name):
                a: Array[typing.Any] = Array(spelling, 2)

                self.assertEqual(a._winrt_element_type_name_, name)
                self.assertElements(a, [zero, zero])

    def test_default_elements_of_format_strings(self) -> None:
        for spelling, name in FORMAT_STRINGS:
            zero = ZEROS[name]

            with self.subTest(format=spelling):
                with warnings.catch_warnings():
                    warnings.simplefilter("ignore", DeprecationWarning)
                    a: Array[typing.Any] = Array(spelling, 2)  # type: ignore[deprecated]

                self.assertElements(a, [zero, zero])

    def test_round_trip_by_construction(self) -> None:
        for spelling, value, expected in ROUND_TRIPS:
            with self.subTest(element=element_type(spelling), value=value):
                a: Array[typing.Any] = Array(spelling, [value])

                self.assertElements(a, [expected])

    def test_round_trip_by_assignment(self) -> None:
        for spelling, value, expected in ROUND_TRIPS:
            with self.subTest(element=element_type(spelling), value=value):
                a: Array[typing.Any] = Array(spelling, 2)
                a[1] = value

                self.assertElements(a[1:], [expected])

    def test_conversion_error_by_construction(self) -> None:
        for spelling, value, error, message in CONVERSION_ERRORS:
            with self.subTest(element=element_type(spelling), value=value):
                with self.assertRaisesRegex(error, message):
                    Array(spelling, [value])

    def test_conversion_error_by_assignment(self) -> None:
        for spelling, value, error, message in CONVERSION_ERRORS:
            with self.subTest(element=element_type(spelling), value=value):
                a: Array[typing.Any] = Array(spelling, 1)
                zero = a[0]

                with self.assertRaisesRegex(error, message):
                    a[0] = value

                self.assertEqual(a[0], zero)

    def test_index_is_checked_before_the_value(self) -> None:
        for spelling, name, _ in ELEMENTS:
            with self.subTest(element=name):
                a: Array[typing.Any] = Array(spelling, 2)

                with self.assertRaisesRegex(IndexError, r"^index out of range$"):
                    a[2] = NoTruth()

    def test_element_out_of_range_for_python(self) -> None:
        # A DateTime holds about 29,000 years either way, a datetime only the
        # years 1 to 9999, so the error comes when the element is read.
        a = Array(datetime.datetime, stdlib_array.array("q", [2**63 - 1]))

        self.assertEqual(len(a), 1)

        with self.assertRaisesRegex(
            OverflowError,
            r"^a DateTime in the year 30828 is out of range for a datetime, "
            r"which holds the years 1 to 9999$",
        ):
            a[0]

    def test_from_a_buffer(self) -> None:
        for spelling, make, expected in FROM_BUFFERS:
            with self.subTest(element=element_type(spelling)):
                a: Array[typing.Any] = Array(spelling, typing.cast(typing.Any, make()))

                self.assertElements(a, expected)

    def test_from_a_buffer_refused(self) -> None:
        for spelling, make, error, message in BUFFER_ERRORS:
            with self.subTest(element=element_type(spelling)):
                with self.assertRaisesRegex(error, message):
                    Array(spelling, typing.cast(typing.Any, make()))

    def test_object_is_read_only_as_a_buffer(self) -> None:
        with memoryview(Array(Object, [BOX])) as m:
            self.assertTrue(m.readonly)

            with m.cast("B") as b, self.assertRaises(TypeError):
                b[0] = 1

    def test_object_is_not_replaced_while_exported(self) -> None:
        a: Array[typing.Any] = Array(Object, [BOX])

        for value in (OTHER_BOX, None):
            with self.subTest(value=value):
                with memoryview(a):
                    with self.assertRaisesRegex(
                        BufferError,
                        r"^Existing exports of data: an element that holds a "
                        r"reference cannot be replaced$",
                    ):
                        a[0] = value

                self.assertEqual(unbox_int32(a[0]), 1)

        a[0] = None

        self.assertIsNone(a[0])

    def test_slice(self) -> None:
        for spelling, values in SLICED:
            with self.subTest(element=element_type(spelling)):
                a: Array[typing.Any] = Array(spelling, values)

                for key in (
                    slice(1, 3),
                    slice(None, 2),
                    slice(-2, None),
                    slice(None),
                    slice(3, 1),
                    slice(10, 20),
                ):
                    with self.subTest(key=key):
                        b = a[key]

                        self.assertIsInstance(b, Array)
                        self.assertEqual(
                            b._winrt_element_type_name_, a._winrt_element_type_name_
                        )
                        self.assertElements(b, values[key])

    def test_slice_is_a_copy(self) -> None:
        for spelling, values in SLICED:
            with self.subTest(element=element_type(spelling)):
                a: Array[typing.Any] = Array(spelling, values)

                b = a[:2]
                b[0] = values[3]
                a[1] = values[2]

                self.assertElements(a, [values[0], values[2], values[2], values[3]])
                self.assertElements(b, [values[3], values[1]])

    def test_slice_holds_references_of_its_own(self) -> None:
        a = Array(Object, [box_int32(5)])
        b = a[:]
        del a

        self.assertEqual(unbox_int32(b[0]), 5)

    def test_repr(self) -> None:
        for a, expected in (
            (Array(bool, [True, False]), "Array(Boolean, [True, False])"),
            (Array(Char16, ["a", "\x00"]), "Array(Char16, ['a', '\\x00'])"),
            (Array(Single, [1.5]), "Array(Single, [1.5])"),
            (
                Array(uuid.UUID, [uuid.UUID(int=1)]),
                "Array(Guid, [UUID('00000000-0000-0000-0000-000000000001')])",
            ),
            (
                Array(datetime.datetime, [EPOCH]),
                "Array(Windows.Foundation.DateTime, [datetime.datetime(1601, 1, 1, "
                "0, 0, tzinfo=datetime.timezone.utc)])",
            ),
            (
                Array(datetime.timedelta, [datetime.timedelta(1)]),
                "Array(Windows.Foundation.TimeSpan, [datetime.timedelta(days=1)])",
            ),
            (Array(Object, [None]), "Array(Object, [None])"),
        ):
            with self.subTest(expected=expected):
                self.assertEqual(repr(a), expected)

        self.assertRegex(
            repr(Array(Object, [BOX, None])),
            r"^Array\(Object, \[<winrt\.system\.Object object at 0x[0-9A-Fa-f]+>, "
            r"None\]\)$",
        )

    def test_refusals(self) -> None:
        new: typing.Any = Array

        for args, error, message in REFUSALS:
            with self.subTest(args=args):
                with self.assertRaisesRegex(error, message):
                    new(*args)

    def test_unsupported_format_string(self) -> None:
        new: typing.Any = Array

        with self.assertWarns(DeprecationWarning):
            with self.assertRaisesRegex(ValueError, r"^unsupported format string$"):
                new("x")

    def test_subscription(self) -> None:
        alias: typing.Any = Array[Int32]

        self.assertIsInstance(alias, types.GenericAlias)
        self.assertIs(alias.__origin__, Array)
        self.assertEqual(alias.__args__, (Int32,))

        a: Array[int] = alias(Int32, [1])

        self.assertIs(type(a), Array)
        self.assertEqual(a._winrt_element_type_name_, "Int32")
        self.assertElements(a, [1])

        with self.assertRaisesRegex(TypeError, r"^first argument must be str or type$"):
            alias(3)

    @unittest.skipUnless(pointer_size == 4, "only a 32-bit build has too few bytes")
    def test_count_too_big_for_memory_raises_memory_error(self) -> None:
        # Each count is refused before anything is allocated. On a 32-bit
        # build the bytes of the first two wrap around 4 GiB to a few bytes,
        # and those of the last are more than a buffer's length can count.
        with self.assertRaises(MemoryError):
            Array(Int32, 2**30 + 1)

        with self.assertRaises(MemoryError):
            Array(uuid.UUID, 2**28 + 1)

        with self.assertRaises(MemoryError):
            Array(Int32, 2**29)


if __name__ == "__main__":
    unittest.main()
