#pragma once

#include <stdio.h>
#include <stdlib.h> // IWYU pragma: export

static inline FILE *aoo_stdout(void) { return stdout; }
static inline FILE *aoo_stderr(void) { return stderr; }