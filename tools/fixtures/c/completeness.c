#include "completeness.h"
#include <stdarg.h>

void initialize_sample(Sample *sample, union Status *status) {
    sample->samples[0] = 3;
    sample->samples[1] = 9;
    sample->samples[2] = 7;
    sample->marker = 1;
    status->count = 5;
}

int inspect_sample(Sample sample, union Status status) {
    return sample.samples[0] + sample.samples[1] + sample.samples[2]
        + sample.marker + status.ready + status.mode;
}

int check_layout(size_t sample_size, size_t sample_align, size_t status_size, size_t status_align) {
    return sample_size == sizeof(Sample) && sample_align == _Alignof(Sample)
        && status_size == sizeof(union Status) && status_align == _Alignof(union Status);
}

int inspect_varargs(int arguments, ...) {
    va_list args;
    va_start(args, arguments);
    Sample sample = va_arg(args, Sample);
    union Status status = va_arg(args, union Status);
    va_end(args);
    return arguments == 2 ? inspect_sample(sample, status) : 0;
}

int nested_layout(size_t outer_size, size_t inner_size, size_t alias_size) {
    return outer_size == sizeof(struct NestedOuter) && inner_size == sizeof(struct NestedInner) && alias_size == sizeof(NestedAlias);
}

int nested_change(struct NestedOuter *outer, NestedAlias *alias) {
    int total = outer->inner.value.n + alias->item.n;
    outer->color = NestedBlue;
    outer->inner.value.n = alias->item.n;
    alias->item.n = total;
    return total;
}