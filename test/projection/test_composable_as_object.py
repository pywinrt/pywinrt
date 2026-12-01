import unittest
from collections.abc import Callable

import test_winrt.testcomponent as tc
from typing_extensions import override
from winrt.runtime.interop import initialize_with_window
from winrt.system import Array, Object, unbox_int32

NOT_COMPOSED = (
    r"^'C' object holds no WinRT object until its __init__\(\) "
    r"calls super\(\)\.__init__\(\)$"
)


class TestComposableAsObject(unittest.TestCase):
    """
    An instance of a Python class derived from a composable class, passed
    where any WinRT object is taken before it is composed.
    """

    def composed_after(self, use: Callable[[Object], object]) -> Object:
        """
        Calls use with an instance that is not composed yet, which it
        refuses, and returns the instance once it is composed.
        """
        test = self

        class C(tc.Composable):
            @override
            def __init__(self) -> None:
                with test.assertRaisesRegex(RuntimeError, NOT_COMPOSED):
                    use(self)

                super().__init__()

        return C()

    def test_array_of_objects(self) -> None:
        c = self.composed_after(lambda o: Array(Object, [o]))

        self.assertIs(Array(Object, [c])[0], c)

    def test_array_of_objects_item(self) -> None:
        def store(o: Object) -> Array[Object]:
            a = Array(Object, 1)
            a[0] = o
            return a

        c = self.composed_after(store)

        self.assertIs(store(c)[0], c)

    def test_unbox(self) -> None:
        c = self.composed_after(unbox_int32)

        with self.assertRaisesRegex(TypeError, r"^expected a boxed Int32"):
            unbox_int32(c)

    def test_initialize_with_window(self) -> None:
        c = self.composed_after(lambda o: initialize_with_window(o, 0))

        # It is composed, and is no IInitializeWithWindow.
        with self.assertRaises(OSError) as cm:
            initialize_with_window(c, 0)

        self.assertEqual(cm.exception.winerror, -2147467262)  # E_NOINTERFACE
