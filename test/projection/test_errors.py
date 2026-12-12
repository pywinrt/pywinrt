"""
The Python exception a failed HRESULT becomes.

It is an OSError whose ``winerror`` is the HRESULT, or the subclass of OSError
that Python picks for it, and it says what the error info the call left on the
thread says, or the system's message for the HRESULT when there is none.
E_OUTOFMEMORY is a MemoryError instead.
"""

import unittest
import uuid

import test_winrt.testcomponent as tc
import winrt._winrt
import winrt.runtime.interop as interop
import winrt.windows.data.json as wdj
import winrt.windows.foundation as wf
from winrt.system.hresult import (
    E_ACCESSDENIED,
    E_BOUNDS,
    E_FAIL,
    E_ILLEGAL_METHOD_CALL,
    E_NOINTERFACE,
    E_OUTOFMEMORY,
    WIN32_ERROR_FILE_NOT_FOUND,
)

IID_IINSPECTABLE = uuid.UUID("AF86E2E0-B12D-4C6A-9C5A-D7AA65101E90")

# what Windows.Data.Json fails with for text that is not JSON
WEB_E_INVALID_JSON_STRING = -2089484281


class ShortSequence:
    """A sequence that has fewer items than its length says."""

    def __len__(self) -> int:
        return 3

    def __getitem__(self, index: int) -> str:
        return ["1", "2"][index]


class TestFailedCall(unittest.TestCase):
    def test_an_instance_method_says_what_the_error_info_says(self) -> None:
        value = wdj.JsonValue.create_number_value(1.0)

        with self.assertRaises(OSError) as ctx:
            value.get_string()

        self.assertIs(type(ctx.exception), OSError)
        self.assertEqual(ctx.exception.winerror, E_ILLEGAL_METHOD_CALL)
        self.assertEqual(
            ctx.exception.strerror,
            "This is not a string value. Use ValueType property to get the type.",
        )
        self.assertIsNone(ctx.exception.__cause__)

    def test_a_static_method_says_what_the_error_info_says(self) -> None:
        # a failure that is not one of activation, so the metadata is not asked
        with self.assertRaises(OSError) as ctx:
            wdj.JsonValue.parse("{")

        self.assertIs(type(ctx.exception), OSError)
        self.assertEqual(ctx.exception.winerror, WEB_E_INVALID_JSON_STRING)
        self.assertEqual(ctx.exception.strerror, "Invalid JSON string.")
        self.assertIsNone(ctx.exception.__cause__)

    def test_a_method_says_the_system_message(self) -> None:
        tests = tc.TestRunner.make_tests()

        with self.assertRaises(OSError) as ctx:
            tests.collection5(ShortSequence())  # type: ignore[arg-type]

        self.assertIs(type(ctx.exception), OSError)
        self.assertEqual(ctx.exception.winerror, E_BOUNDS)
        self.assertEqual(
            ctx.exception.strerror,
            "The operation attempted to access data outside the valid range",
        )
        self.assertIsNone(ctx.exception.__cause__)

    def test_wrapping_as_a_class_the_object_is_not(self) -> None:
        capsule = interop.as_interface(winrt._winrt.box_int32(1), IID_IINSPECTABLE)

        with self.assertRaises(OSError) as ctx:
            interop.wrap_interface(capsule, wf.Uri)

        self.assertIs(type(ctx.exception), OSError)
        self.assertEqual(ctx.exception.winerror, E_NOINTERFACE)
        self.assertEqual(ctx.exception.strerror, "No such interface supported")
        self.assertIsNone(ctx.exception.__cause__)


class TestFailedOperation(unittest.TestCase):
    def test_an_hresult_with_no_python_exception_of_its_own(self) -> None:
        with self.assertRaises(OSError) as ctx:
            tc.TestRunner.create_async_action_with_error(0, E_FAIL).get()

        self.assertIs(type(ctx.exception), OSError)
        self.assertEqual(ctx.exception.winerror, E_FAIL)
        self.assertEqual(ctx.exception.strerror, "Unspecified error")
        self.assertEqual(str(ctx.exception), f"[WinError {E_FAIL}] Unspecified error")

    def test_access_denied_is_a_permission_error(self) -> None:
        with self.assertRaises(OSError) as ctx:
            tc.TestRunner.create_async_action_with_error(0, E_ACCESSDENIED).get()

        self.assertIs(type(ctx.exception), PermissionError)
        self.assertEqual(ctx.exception.winerror, E_ACCESSDENIED)
        self.assertEqual(ctx.exception.strerror, "Access is denied.")

    def test_file_not_found_is_a_file_not_found_error(self) -> None:
        with self.assertRaises(OSError) as ctx:
            tc.TestRunner.create_async_operation_with_error(
                0, 1, WIN32_ERROR_FILE_NOT_FOUND
            ).get()

        self.assertIs(type(ctx.exception), FileNotFoundError)
        self.assertEqual(ctx.exception.winerror, WIN32_ERROR_FILE_NOT_FOUND)
        self.assertEqual(
            ctx.exception.strerror, "The system cannot find the file specified."
        )

    def test_out_of_memory_is_a_memory_error(self) -> None:
        with self.assertRaises(MemoryError) as ctx:
            tc.TestRunner.create_async_action_with_error(0, E_OUTOFMEMORY).get()

        self.assertIs(type(ctx.exception), MemoryError)
        # what() of the std::bad_alloc that C++/WinRT throws for it, which is
        # worded by the C++ library the runtime is built with
        self.assertIn(str(ctx.exception), ("bad allocation", "std::bad_alloc"))
        self.assertIsNone(ctx.exception.__cause__)


if __name__ == "__main__":
    unittest.main()
