#pragma once

#include <io.h>
#include <stdio.h>
#ifndef _CRT_RAND_S
#define _CRT_RAND_S
#endif
#include <stdlib.h> // IWYU pragma: export

static inline FILE *aoo_stdout(void) { return stdout; }
static inline FILE *aoo_stderr(void) { return stderr; }

__declspec(dllimport) int __stdcall GetConsoleMode(void* handle, unsigned long* mode);
__declspec(dllimport) int __stdcall WriteConsoleW(
    void* handle,
    const void* bytes,
    unsigned long count,
    unsigned long* written,
    void* reserved
);