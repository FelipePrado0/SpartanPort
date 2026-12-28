// Linked into every Windows test program: a failure ends the program with its text in stderr.
// SDL3's pkg-config flags (-mwindows) make some of them GUI programs, where the C runtime shows a
// failed assert in a message box that stops the run until someone closes it.
#include <stdlib.h>
#include <windows.h>

// 101, the first priority open to programs: static initializers can assert too.
__attribute__((constructor(101))) static void no_dialogs(void) {
    _set_error_mode(_OUT_TO_STDERR);
    _set_abort_behavior(0, _WRITE_ABORT_MSG | _CALL_REPORTFAULT);
    SetErrorMode(GetErrorMode() | SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX | SEM_NOOPENFILEERRORBOX);
}
