# WARNING: Please don't edit this file. It was automatically generated.
# setuptools does not annotate the build_ext methods this file overrides.
# pyright: reportUnknownMemberType=false

import os
import pathlib

from setuptools import Extension, setup
from setuptools.command.build_ext import build_ext

INCLUDE_PATH = pathlib.Path(__file__).parent / "src" / "include"

INCLUDE_DIRS = [
    os.fspath(INCLUDE_PATH),
    os.fspath(INCLUDE_PATH / "cppwinrt"),
]


class build_ext_ex(build_ext):
    def build_extension(self, ext: Extension) -> None:
        # nothing built here uses dynamic_cast or typeid, so disabling RTTI
        # costs nothing and makes the module smaller
        if self.compiler.compiler_type == "msvc":
            ext.extra_compile_args = ["/std:c++20", "/permissive-", "/GR-"]
        elif self.compiler.compiler_type == "mingw32":
            ext.extra_compile_args = [
                "-std=c++20",
                "-fno-rtti",
                "-D_WIN32_WINNT=_WIN32_WINNT_WIN10",
            ]
            # GCC 15 complains about type-punned pointers and doesn't like
            # winrt::deferrable_event_args
            ext.extra_compile_args += ["-Wno-strict-aliasing", "-Wno-template-body"]
            ext.extra_link_args = ["-loleaut32"]
        else:
            raise ValueError(f"Unsupported compiler: {self.compiler.compiler_type}")

        build_ext.build_extension(self, ext)


setup(
    cmdclass={"build_ext": build_ext_ex},
    ext_modules=[
        Extension(
            "winrt._winrt",
            sources=[
                "src/_winrt.cpp",
                "src/array-arguments.cpp",
                "src/array-elements.cpp",
                "src/array-make.cpp",
                "src/array-new.cpp",
                "src/array-storage.cpp",
                "src/array-type.cpp",
                "src/async.cpp",
                "src/boxing.cpp",
                "src/callbacks.cpp",
                "src/collections.cpp",
                "src/compose.cpp",
                "src/convert.cpp",
                "src/delegates.cpp",
                "src/dispatch-convert.cpp",
                "src/dispatch.cpp",
                "src/enums.cpp",
                "src/errors.cpp",
                "src/generics.cpp",
                "src/handles.cpp",
                "src/implements.cpp",
                "src/interop.cpp",
                "src/members.cpp",
                "src/numerics-buffer.cpp",
                "src/numerics-statics.cpp",
                "src/numerics.cpp",
                "src/objects.cpp",
                "src/protocols.cpp",
                "src/pybuffer.cpp",
                "src/pycollections.cpp",
                "src/pymapping.cpp",
                "src/pysequence.cpp",
                "src/resolve.cpp",
                "src/runtime.cpp",
                "src/shapes.cpp",
                "src/structs.cpp",
                "src/table.cpp",
                "src/type-codes.cpp",
                "src/types.cpp",
            ],
            include_dirs=INCLUDE_DIRS,
            libraries=["windowsapp"],
        )
    ],
)
