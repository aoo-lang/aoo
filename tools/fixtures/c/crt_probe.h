#pragma once

#include <stdlib.h>

void *library_alloc(size_t size);
void library_free(void *value);
int library_print(void);
int probe(unsigned seed);
int probe_other(unsigned seed);