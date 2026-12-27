#include "crt_probe.h"
#include <stdio.h>
#include <time.h>

#if defined(CRT_ALLOCATOR)
void *library_alloc(size_t size) { return malloc(size); }
void library_free(void *value) { free(value); }
int library_print(void) { return puts("library"); }
#elif defined(CRT_NOOP)
int PROBE(unsigned seed) { return (int)seed; }
#else
int PROBE(unsigned seed) {
    srand(seed);
    _tzset();
    return rand();
}
#endif