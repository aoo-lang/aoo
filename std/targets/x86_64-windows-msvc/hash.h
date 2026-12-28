#pragma once

#ifndef _CRT_RAND_S
#define _CRT_RAND_S
#endif
#include <stdlib.h> // IWYU pragma: export

/* The compiler's C prelude may already have included stdlib.h. */
_ACRTIMP errno_t __cdecl rand_s(unsigned int *randomValue);