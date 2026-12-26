#include <stddef.h>

typedef struct {
    unsigned short samples[3];
    unsigned char marker;
} Sample;

union Status {
    unsigned ready : 4;
    unsigned mode : 3;
    struct { int count; };
};

struct Logger { int (*log)(const char *, ...); };

struct NestedOuter {
    struct NestedInner {
        union NestedValue { int n; unsigned int bits; } value;
    } inner;
    enum { NestedRed, NestedBlue = 4 } color;
    struct NestedLater *next;
};
typedef struct { struct NestedItem { int n; } item; } NestedAlias;
typedef int struct_NestedInner;
#ifdef __clang__
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wvisibility"
#endif
void nested_prototype(struct NestedPrototype *value);
#ifdef __clang__
#pragma clang diagnostic pop
#endif
extern const unsigned int runtime_limit;

void initialize_sample(Sample *sample, union Status *status);
int inspect_sample(Sample sample, union Status status);
int check_layout(size_t sample_size, size_t sample_align, size_t status_size, size_t status_align);
int inspect_varargs(int arguments, ...);
int nested_layout(size_t outer_size, size_t inner_size, size_t alias_size);
int nested_change(struct NestedOuter *outer, NestedAlias *alias);