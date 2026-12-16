#include "callable_allocator.h"
#include <stddef.h>

__declspec(dllimport) void* __stdcall GetProcessHeap(void);
__declspec(dllimport) void* __stdcall HeapAlloc(void*, unsigned long, size_t);
__declspec(dllimport) int __stdcall HeapFree(void*, unsigned long, void*);

static int failNext;
static int counting;
static int allocations;
static int releases;

void* malloc(size_t size) {
    if (failNext) {
        failNext = 0;
        return NULL;
    }
    void* value = HeapAlloc(GetProcessHeap(), 0, size);
    if (counting && value) allocations++;
    return value;
}

void free(void* value) {
    if (value) {
        if (counting) releases++;
        HeapFree(GetProcessHeap(), 0, value);
    }
}

void failCaptureAllocation(void) { failNext = 1; }
void startCountingCaptureAllocations(void) { counting = 1; }
int captureAllocations(void) { return allocations; }
int captureReleases(void) { return releases; }
void observeCaptureAllocation(const void* value) { (void)*(const volatile unsigned char*)value; }

static int increment(int value) { return value + 1; }
CaptureCallback getCaptureCallback(void) { return increment; }