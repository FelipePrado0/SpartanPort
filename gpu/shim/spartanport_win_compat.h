// SPDX-License-Identifier: GPL-2.0-or-later
// spartanport (Windows): small POSIX helpers the renderer uses for diagnostics and thread
// identity. Force-included into the GPU library on Windows only (CMakeLists.txt); kept free
// of <windows.h> so its macros do not reach every translation unit.
#pragma once
#ifdef _WIN32
#ifdef __cplusplus
extern "C" {
#endif
__declspec(dllimport) unsigned long __stdcall GetCurrentThreadId(void);
/* From the thread's own block (TEB.ClientId), what GetCurrentThreadId returns: it is asked for
   several times per draw. */
static inline int gettid(void) {
    int id;
    __asm__("movl %%gs:0x48, %0" : "=r"(id));
    return id;
}
#ifdef __cplusplus
}
#endif
#endif
