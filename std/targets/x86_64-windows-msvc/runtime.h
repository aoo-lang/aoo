#pragma once

#include <stdio.h>
#include <stdlib.h>

static inline FILE *aoo_stdout(void) { return stdout; }
static inline FILE *aoo_stderr(void) { return stderr; }