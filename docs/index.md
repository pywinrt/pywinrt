# PyWinRT

PyWinRT gives Python access to the Windows Runtime (WinRT), the APIs that
Windows apps use for Bluetooth, USB and serial devices, cameras, notifications,
screen capture, speech and more.

- **Complete.** The bindings are generated from the WinRT metadata, so every
  namespace of the Windows SDK and the Windows App SDK is there.
- **Pythonic.** Methods and properties are `snake_case`, WinRT collections
  behave like Python sequences and dictionaries, and asynchronous operations
  work with `await`.
- **Typed.** Every package includes type hints, so your editor can complete
  your code and a type checker can flag a wrong argument or an unchecked
  `None`.

PyWinRT needs Windows and CPython 3.11 or later, on x86, x64 or ARM64.

## Quick start

Each Windows SDK namespace is a separate package on PyPI. This program uses
`Windows.Devices.Enumeration` to list the speakers and other audio outputs on
your computer:

```console
pip install winrt-Windows.Devices.Enumeration
```

```python
import asyncio

from winrt.windows.devices.enumeration import DeviceClass, DeviceInformation


async def main() -> None:
    outputs = await DeviceInformation.find_all_async(DeviceClass.AUDIO_RENDER)

    for output in outputs:
        print(output.name)


asyncio.run(main())
```

[Installing](installing.md) explains how to find the packages you need.

Microsoft documents these APIs on Microsoft Learn, for the
[Windows SDK](https://learn.microsoft.com/uwp/api/) and the
[Windows App SDK](https://learn.microsoft.com/windows/windows-app-sdk/api/winrt/),
with examples in C# and C++. [The WinRT type system](types.md) shows how those
names look in Python.

## Where to go next

<div class="grid cards" markdown>

-   **New to PyWinRT**

    ---

    Learn which packages to install, then how WinRT classes, collections,
    events and errors look in Python.

    [Installing](installing.md) ·
    [The WinRT type system](types.md)

-   **Upgrading from 3.x**

    ---

    Version 4.0 moved the Windows App SDK and WebView2 packages under `winrt`
    and gave overloaded methods one name again. A 3.x package does not load
    with the 4.0 runtime, so upgrade every package together.

    [What's new in 4.0](release-notes/4.0.md) ·
    [Migration guide][3to4]

-   **Building a user interface**

    ---

    Threads and apartments explains which thread may use a window and how to
    wait without blocking it. Each sample is a small app that opens a window.

    [Threads and apartments](threads.md) ·
    [WinUI 3][winui3] ·
    [WinUI 2][winui2] ·
    [WebView2][webview2]

-   **Distributing an app**

    ---

    PyInstaller needs no configuration. Other freezers must be told to
    include the projection packages and their data files. Versioning says
    which versions to pin.

    [Freezing an application](freezing.md) ·
    [Versioning](versioning.md)

-   **Your own WinRT components**

    ---

    Generate Python bindings for a component you wrote, with the same tool
    that builds PyWinRT.

    [PyWinRT on NuGet][nuget] ·
    [Packaging your bindings](versioning.md#projections-of-your-own-components)

-   **API reference**

    ---

    The Windows APIs themselves are documented on Microsoft Learn. This
    reference covers the runtime's own modules and the interop modules that
    connect WinRT to window handles, Direct3D and other Win32 APIs.

    [API reference](api/index.md)

</div>

[3to4]: https://github.com/pywinrt/pywinrt/blob/main/scripts/3to4/README.md
[winui3]: https://github.com/pywinrt/pywinrt/blob/main/samples/winui3/hello_app.py
[winui2]: https://github.com/pywinrt/pywinrt/tree/main/samples/winui2
[webview2]: https://github.com/pywinrt/pywinrt/blob/main/samples/webview2/app.py
[nuget]: https://www.nuget.org/packages/PyWinRT

## About the project

Ask questions in [Discussions](https://github.com/pywinrt/pywinrt/discussions)
and report bugs in [Issues](https://github.com/pywinrt/pywinrt/issues).

PyWinRT is [MIT licensed](https://github.com/pywinrt/pywinrt/blob/main/LICENSE).
It has its origins in the experimental code generator in Microsoft's
[xlang](https://github.com/microsoft/xlang/) project. [History](history.md) has
the details.
