import msvcrt
from typing import Any


def _report_crt_errors_to_stderr() -> None:
    # A crash is an exit code, not a Windows error dialog. A debug build of
    # Python, which alone has CrtSetReportMode(), shares its debug CRT with the
    # debug extension modules, and its reports go to stderr instead of a dialog
    # that stops the run until someone closes it. A failed _ASSERTE prints and
    # the run goes on. abort(), which a failed assert() calls once it has
    # printed, prints and exits with code 3.
    msvcrt.SetErrorMode(
        msvcrt.SEM_FAILCRITICALERRORS
        | msvcrt.SEM_NOALIGNMENTFAULTEXCEPT
        | msvcrt.SEM_NOGPFAULTERRORBOX
        | msvcrt.SEM_NOOPENFILEERRORBOX
    )
    # The msvcrt stubs leave out the names only a debug build has.
    crt: Any = msvcrt
    if not hasattr(crt, "CrtSetReportMode"):
        return
    for kind in (crt.CRT_WARN, crt.CRT_ERROR, crt.CRT_ASSERT):
        crt.CrtSetReportMode(kind, crt.CRTDBG_MODE_FILE)
        crt.CrtSetReportFile(kind, crt.CRTDBG_FILE_STDERR)


_report_crt_errors_to_stderr()
