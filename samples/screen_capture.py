# /// script
# dependencies = [
#   "winrt-runtime>=4",
#   "winrt-Windows.Foundation",
#   "winrt-Windows.Graphics",
#   "winrt-Windows.Graphics.Capture",
#   "winrt-Windows.Graphics.DirectX",
#   "winrt-Windows.Graphics.DirectX.Direct3D11",
#   "winrt-Windows.Graphics.DirectX.Direct3D11.Interop>=4",
#   "winrt-Windows.Graphics.Imaging",
#   "winrt-Windows.Storage",
#   "winrt-Windows.Storage.Streams",
#   "winrt-Windows.UI",
#   "winrt-Windows.UI.WindowManagement",
# ]
# ///

# SPDX-License-Identifier: MIT
# Copyright 2024 David Lechner <david@pybricks.com>

"""
This is an example of how to use PyWinRT to capture a screen image from a
command line program. It needs Windows 11.

Run this example from the web with:
uv run --script https://raw.githubusercontent.com/pywinrt/pywinrt/main/samples/screen_capture.py

Select a window to capture. If the window is minimized, activate it, otherwise
the capture will time out. The captured image will be saved as
``pywinrt example screen capture.png`` in the current directory.
"""

import contextlib
import os
from threading import Event
from collections.abc import Callable

from winrt.windows.graphics.capture import (
    GraphicsCaptureItem,
    Direct3D11CaptureFramePool,
)
from winrt.windows.graphics.directx import DirectXPixelFormat
from winrt.windows.graphics.directx.direct3d11.interop import (
    create_direct3d11_device,
)
from winrt.windows.graphics.imaging import BitmapEncoder, SoftwareBitmap
from winrt.windows.storage import CreationCollisionOption, FileAccessMode, StorageFolder
from winrt.windows.ui.windowmanagement import WindowServices

if os.environ.get("MSYSTEM", ""):
    _getfullpathname: Callable[[str], str]
    from nt import _getfullpathname  # type: ignore

    # HACK: MSYS hacks ntpath module to use unix directory separators when the
    # MSYSTEM environment variable is present, so we have to work around that.
    def abspath(path: str) -> str:
        return _getfullpathname(os.path.normpath(path))
else:
    abspath = os.path.abspath


capture_items: list[GraphicsCaptureItem] = []

for win_id in WindowServices.find_all_top_level_window_ids():
    item = GraphicsCaptureItem.try_create_from_window_id(win_id)

    if item is None:
        continue

    capture_items.append(item)
    print(len(capture_items), item.display_name, sep=". ")

print()
selection = input("Select a window to capture: ")
selected_item = capture_items[int(selection) - 1]

with contextlib.ExitStack() as stack:
    device = stack.enter_context(create_direct3d11_device())

    frame_pool = stack.enter_context(
        Direct3D11CaptureFramePool.create_free_threaded(
            device,
            DirectXPixelFormat.R8_G8_B8_A8_UINT_NORMALIZED,
            1,
            selected_item.size,
        )
    )

    session = stack.enter_context(frame_pool.create_capture_session(selected_item))

    event = Event()
    token = frame_pool.add_frame_arrived(lambda _, __: event.set())
    stack.callback(frame_pool.remove_frame_arrived, token)

    session.start_capture()

    # FIXME: this times out if the window is minimized
    if not event.wait(10):
        print("Timed out waiting for frame - is window minimized?")
        exit(1)

    frame = frame_pool.try_get_next_frame()
    assert frame is not None, "This shouldn't happen since we waited for the event."

    stack.enter_context(frame)
    bitmap = stack.push(
        SoftwareBitmap.create_copy_from_surface_async(frame.surface).get()
    )
    folder = StorageFolder.get_folder_from_path_async(abspath(".")).get()
    file = folder.create_file_async(
        "pywinrt example screen capture.png",
        CreationCollisionOption.REPLACE_EXISTING,
    ).get()
    stream = stack.push(file.open_async(FileAccessMode.READ_WRITE).get())
    encoder = BitmapEncoder.create_async(BitmapEncoder.png_encoder_id, stream).get()
    encoder.set_software_bitmap(bitmap)
    encoder.flush_async().get()
