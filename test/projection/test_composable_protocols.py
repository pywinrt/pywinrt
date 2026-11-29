import unittest

import test_winrt.testcomponent as tc


class TestComposableProtocols(unittest.TestCase):
    """
    A Python class derived from a composable class keeps the Python protocols
    of the interfaces the class implements.
    """

    def test_vector(self) -> None:
        class V(tc.ComposableVector):
            pass

        v = V()
        v.append(1)
        v.append(2)
        v[1] = 3

        self.assertEqual(len(v), 2)
        self.assertEqual(v[0], 1)
        self.assertEqual(v[-1], 3)
        self.assertEqual(list(v), [1, 3])

        v.insert(1, 2)

        self.assertEqual(list(v), [1, 2, 3])
        self.assertEqual(list(v[1:]), [2, 3])

    def test_vector_derived_twice(self) -> None:
        class V(tc.ComposableVector):
            pass

        class W(V):
            pass

        w = W()
        w.append(1)
        w.append(2)

        self.assertEqual(len(w), 2)
        self.assertEqual(w[1], 2)
        self.assertEqual(list(w), [1, 2])

    def test_map(self) -> None:
        class M(tc.ComposableMap):
            pass

        m = M()
        m["one"] = 1
        m["two"] = 2

        self.assertEqual(len(m), 2)
        self.assertIn("one", m)
        self.assertNotIn("three", m)
        self.assertEqual(m["two"], 2)
        self.assertEqual(sorted(m), ["one", "two"])

    def test_closable(self) -> None:
        class C(tc.ComposableClosable):
            pass

        c = C()

        with c as entered:
            self.assertIs(entered, c)
            self.assertFalse(c.is_closed)

        self.assertTrue(c.is_closed)
