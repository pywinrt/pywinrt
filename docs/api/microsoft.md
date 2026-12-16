# `winrt.microsoft` namespace

The `winrt.microsoft` namespace package contains the automatically
generated bindings for the Windows App SDK — also known as WinUI 3 — and for
the WebView2 control. Each is published on PyPI as one distribution per NuGet
package it comes from: `winrt-Microsoft.WindowsAppSDK.WinUI` carries every
namespace the App SDK's WinUI component defines, including
`Microsoft.UI.Xaml`, which is imported in Python as
`winrt.microsoft.ui.xaml`.

These modules are generated, so their reference is Microsoft's documentation,
<https://learn.microsoft.com/en-us/windows/windows-app-sdk/api/winrt/>, read
with the Python naming conventions and other rules in
[The WinRT type system](../types.md).

!!! tip

    The packages include type hints so you can use those if
    you are unsure of a return type or a parameter type.

!!! version-changed "Changed in version 3.0"

    The top-level package name has been changed from `winrt` to `winui3`,
    and to `webview2` for WebView2.

!!! version-changed "Changed in version 4.0"

    The top-level package name has been changed back from `winui3` and
    `webview2` to `winrt`, and the Windows App SDK packages are published one
    per NuGet component instead of one per WinRT namespace.

## Windows App SDK

!!! danger

    None of the Windows App SDK packages can be used if the Windows
    App Runtime is not installed! You must manually install this from
    [here](https://learn.microsoft.com/en-us/windows/apps/windows-app-sdk/downloads).
    Also read the [Bootstrapping](#bootstrapping) section below for how to initialize the runtime.

## Bootstrapping

An application that is not packaged gets the bootstrapper from the
`winrt-Microsoft.WindowsAppRuntime.Bootstrap` package, whose module is
[`winrt.microsoft.windows.applicationmodel.dynamicdependency.bootstrap`](microsoft/windows/applicationmodel/dynamicdependency/bootstrap.md).
No other package requires it, since a packaged application declares the
runtime in its manifest instead, so name it among your own requirements.

To use the Windows App SDK, you need to start the runtime at the beginning of
your program:

```python
from winrt.microsoft.windows.applicationmodel.dynamicdependency import bootstrap

# initialize Windows App runtime and prompt user if it is not installed
with bootstrap.initialize(options=bootstrap.InitializeOptions.ON_NO_MATCH_SHOW_UI):
    # your main entry point code here
    ...
```

!!! warning

    In a Python process that has a package identity, `initialize()` fails with
    `OSError(winerror=-2147024846)` (`0x80070032`, `ERROR_NOT_SUPPORTED`),
    because a packaged app is expected to declare the dependency in its package
    manifest. That covers the older per-version Python apps from the Microsoft
    Store (`PythonSoftwareFoundation.Python.3.x`) and Python run inside another
    package, such as a sparse package. Runtimes installed by the Python install
    manager have no package identity, whether the manager came from the
    Microsoft Store or from python.org, so they are not affected.

    If the package that Python runs in declares the Windows App Runtime in its
    manifest, pass `InitializeOptions.ON_PACKAGE_IDENTITY_NOOP`. Then
    `initialize()` does nothing there and still starts the runtime when Python
    has no package identity. It does not help in the per-version Store apps,
    whose manifests do not declare the runtime.

    Windows 11's own dynamic dependency functions,
    `TryCreatePackageDependency()` and `AddPackageDependency()`, may work
    around this, but that has not been tested. See
    [Microsoft's docs](https://learn.microsoft.com/en-us/windows/apps/desktop/modernize/framework-packages/use-the-dynamic-dependency-api).

## WebView2

An application that is not packaged gets `Microsoft.Web.WebView2.Core.dll`
from the `winrt-Microsoft.Web.WebView2.Dll` package, whose module is
[`winrt.microsoft.web.webview2.dll`](microsoft/web/webview2/dll.md). On Windows App SDK 2.x, a
WebView2 control that uses its default environment needs that `.dll` loaded
before it is created:

```python
from winrt.microsoft.web.webview2 import dll

dll.load()
```

The control uses its default environment when `source` is set or
`ensure_core_webview2_async()` is called with no environment. Without the
call, it never initializes in the first case and fails with
`ERROR_MOD_NOT_FOUND` in the second. An application that passes its own
`CoreWebView2Environment` to `ensure_core_webview2_async()` before setting
`source` does not need it. This is a WinUI bug,
[microsoft/microsoft-ui-xaml#12158](https://github.com/microsoft/microsoft-ui-xaml/issues/12158),
and the call may not be needed once it is fixed.

The default environment keeps its user data, the browser profile and caches,
in a folder next to `python.exe`, which may not be writable and is not where
an application's data belongs. Setting the `WEBVIEW2_USER_DATA_FOLDER`
environment variable before the control is created moves it:

```python
import os

os.environ["WEBVIEW2_USER_DATA_FOLDER"] = r"C:\path\to\user\data"
```

## Interop modules

There are also special modules that provide extra functionality
to bridge between WinRT and other interfaces.

- [`winrt.microsoft.ui.interop` module](microsoft/ui/interop.md)
- [`winrt.microsoft.ui.xaml.media.dxinterop` module](microsoft/ui/xaml/media/dxinterop.md)
- [`winrt.microsoft.web.webview2.interop` module](microsoft/web/webview2/interop.md)
- [`winrt.microsoft.windows.applicationmodel.dynamicdependency.bootstrap` module](microsoft/windows/applicationmodel/dynamicdependency/bootstrap.md)
