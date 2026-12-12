"""
The error a member raises when it cannot be reached.

An instance member is reached by querying the object for the interface that
declares it, and a static member by asking the class's activation factory for
it. When that fails, the runtime asks ApiInformation whether this version of
Windows has the member at all, to choose what to say. It asks about a property
or an event by its own name, not by the name of the accessor the call was
made through, and the error names it the same way.

An object of a class has every interface its class declares, so the instance
tests reach a member that an object lacks with ``as_()``, which takes an object
as a class when the object has that class's default interface.
"""

import unittest

import winrt.windows.devices.pointofservice as wdp
import winrt.windows.foundation.collections as wfc
import winrt.windows.foundation.metadata as wfm
import winrt.windows.globalization.numberformatting as wgn
import winrt.windows.web.http as wwh


def increment_rounder() -> wgn.IncrementNumberRounder:
    """
    A rounder that has INumberRounder, the default interface of both kinds,
    and not IIncrementNumberRounder.
    """
    return wgn.SignificantDigitsNumberRounder().as_(wgn.IncrementNumberRounder)


class TestMemberNotAvailable(unittest.TestCase):
    def test_property_getter_names_the_property(self) -> None:
        rounder = increment_rounder()

        with self.assertRaisesRegex(
            AttributeError,
            r"^property "
            r"'Windows\.Globalization\.NumberFormatting\.IncrementNumberRounder\.Increment' "
            r"requires "
            r"'Windows\.Globalization\.NumberFormatting\.IIncrementNumberRounder', "
            r"which this object does not implement$",
        ):
            rounder.increment

    def test_property_setter_names_the_property(self) -> None:
        rounder = increment_rounder()

        with self.assertRaisesRegex(
            AttributeError,
            r"^property "
            r"'Windows\.Globalization\.NumberFormatting\.IncrementNumberRounder\.Increment' "
            r"requires "
            r"'Windows\.Globalization\.NumberFormatting\.IIncrementNumberRounder', "
            r"which this object does not implement$",
        ):
            rounder.increment = 1.0

    def test_event_names_the_event(self) -> None:
        # The headers have IMap<String, String>, the default interface of a
        # StringMap, and not IObservableMap<String, String>, which declares
        # MapChanged.
        headers = wwh.HttpRequestMessage().headers.as_(wfc.StringMap)

        def handler(
            sender: wfc.IObservableMap[str, str], event: wfc.IMapChangedEventArgs[str]
        ) -> None:
            pass

        with self.assertRaisesRegex(
            AttributeError,
            r"^event 'Windows\.Foundation\.Collections\.StringMap\.MapChanged' "
            r"requires "
            r"'Windows\.Foundation\.Collections\.IObservableMap\b.*', "
            r"which this object does not implement$",
        ):
            headers.add_map_changed(handler)

    def test_static_property_of_a_factory_without_its_interface(self) -> None:
        # Some versions of Windows declare ILineDisplayStatics2 in the metadata
        # and have a LineDisplay activation factory that does not implement it.
        # The property is in the metadata on those, so it is the failure to
        # activate that is raised.
        present = wfm.ApiInformation.is_property_present(
            "Windows.Devices.PointOfService.LineDisplay", "StatisticsCategorySelector"
        )

        try:
            wdp.LineDisplay.statistics_category_selector
        except AttributeError as e:
            self.assertFalse(present, e)
            self.assertRegex(
                str(e),
                r"^property 'Windows\.Devices\.PointOfService\.LineDisplay\."
                r"StatisticsCategorySelector' is not available in this version "
                r"of Windows$",
            )
        except OSError:
            self.assertTrue(present)
        else:
            self.skipTest("this version of Windows has the property")


if __name__ == "__main__":
    unittest.main()
