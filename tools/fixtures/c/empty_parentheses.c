#include "empty_parentheses.h"

int ready(void) {
    return 7;
}

int connect_before(int port) {
    return port + 1;
}

int connect_after(int port) {
    return port + 2;
}

static int callback(int value) {
    return value + 3;
}

static double callback_once(double value) {
    return value + 0.5;
}

int invoke_empty(EmptyCallback probe) {
    return probe();
}

void* find_address(int present) {
    return present ? (void*) callback : 0;
}

void* only_address(void) {
    return (void*) callback_once;
}

long long (*find_placeholder(int present))() {
    return present ? (long long (*)()) callback : 0;
}

int invoke_address(void* address, int value) {
    return ((int (*)(int)) address)(value);
}