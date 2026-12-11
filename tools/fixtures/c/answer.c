#include "answer.h"
#include <stdarg.h>

int counter = 1;
const int offset = 2;

Pair increment(Pair value) {
    ++value.a;
    return value;
}

Triple expand(Pair value) {
    Triple result = {value.a, value.b, counter};
    return result;
}

int sum(Triple value) {
    int total = (int)(value.a + value.b + value.c);
    value.a = 0;
    return total;
}

int extras(int count, ...) {
    va_list args;
    va_start(args, count);
    int base = va_arg(args, int);
    double scale = va_arg(args, double);
    Pair pair = va_arg(args, Pair);
    va_end(args);
    return count == 3 ? base + (int)scale + pair.a : -1;
}

int match(int value) {
    return value + offset;
}